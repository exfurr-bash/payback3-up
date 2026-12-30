// threads.cpp — contextos por hilo, TLS estilo bionic, llamadas anfitrión -> invitado y los
// shims que las necesitan (pthread_create/join, pthread_once, pthread_key_*, __cxa_atexit, qsort).
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "guest_watch.hpp"
#include "rt_host.hpp"
#include "trace.hpp"

namespace rt {

extern uint64_t g_stack_guard;   // shims.cpp (__stack_chk_guard)
extern const FnEntry g_fn_table[];
extern const size_t g_fn_count;

namespace {

constexpr size_t kStack = 8 << 20;

// Bloque TLS que ve el invitado. En bionic arm64 tpidr_el0 apunta a tls_slot[0] y hay un slot
// en -1 (TLS_SLOT_BIONIC_TLS). Slots (bionic/libc/platform/bionic/tls_defines.h):
//   -1 BIONIC_TLS, 0 DTV, 1 THREAD_ID (pthread_internal_t*), 2 APP, 3-4 OPENGL, 5 STACK_GUARD,
//    6 SANITIZER, 7 ART_THREAD_SELF, 8 NATIVE_BRIDGE_GUEST_STATE.
// El juego solo lee el canario (+0x28) de forma directa; su TLS de verdad es emutls
// (__emutls_get_address, local), que va por pthread_key_create/getspecific.
struct BionicTls {
    uint64_t slot_bionic_tls;     // slot -1
    uint64_t slot[16];            // tpidr_el0 apunta a slot[0]
    alignas(16) uint8_t fake_pthread_internal[1024];   // a lo que apunta slot 1 (a cero)
    alignas(16) uint8_t fake_bionic_tls[4096];         // a lo que apunta slot -1 (a cero)
};

// ---------------------------------------------------------------- claves pthread (para emutls)
constexpr int kMaxKeys = 128;   // PTHREAD_KEYS_MAX de bionic
std::mutex g_key_mu;
uint64_t g_key_dtor[kMaxKeys];  // destructor (dirección invitada) de cada clave
bool g_key_used[kMaxKeys];

struct ThreadState {
    Ctx* ctx = nullptr;
    void* stack = nullptr;
    BionicTls* tls = nullptr;
    uint64_t key_val[kMaxKeys] = {};
    std::vector<std::pair<uint64_t, uint64_t>> tl_dtors;   // __cxa_thread_atexit_impl (fn, obj)
    ~ThreadState();
};
thread_local ThreadState t_state;

Ctx* make_ctx(void** stack_out, BionicTls** tls_out) {
#ifdef _WIN32
    Ctx* c = static_cast<Ctx*>(win_aligned_alloc(64, sizeof(Ctx)));
#else
    Ctx* c = static_cast<Ctx*>(std::aligned_alloc(64, sizeof(Ctx)));
#endif
    std::memset(c, 0, sizeof *c);
    // Modo oráculo: la primera pila va donde la del oráculo (por si algo guarda su dirección).
    static std::atomic<bool> first{true};
    bool fixed = g_oracle_layout && first.exchange(false);
    void* want = fixed ? reinterpret_cast<void*>(kOracleStack) : nullptr;
    void* st = mmap(want, kStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | (fixed ? MAP_FIXED_NOREPLACE : 0), -1, 0);
    if (st == MAP_FAILED || (fixed && st != want)) { std::perror("rt: pila"); std::abort(); }
    c->stack_lo = reinterpret_cast<uint64_t>(st);
    c->stack_hi = c->stack_lo + kStack;
    c->sp = c->stack_hi - 64;
#ifdef _WIN32
    auto* tls = static_cast<BionicTls*>(win_aligned_alloc(64, sizeof(BionicTls)));
#else
    auto* tls = static_cast<BionicTls*>(std::aligned_alloc(64, sizeof(BionicTls)));
#endif
    std::memset(tls, 0, sizeof *tls);
    tls->slot_bionic_tls = reinterpret_cast<uint64_t>(tls->fake_bionic_tls);
    tls->slot[1] = reinterpret_cast<uint64_t>(tls->fake_pthread_internal);
    tls->slot[5] = g_stack_guard;
    c->tpidr_el0 = reinterpret_cast<uint64_t>(&tls->slot[0]);
    *stack_out = st;
    *tls_out = tls;
    return c;
}

ThreadState::~ThreadState() {
    struct End { ~End() { watch_thread_end(); } } last;   // después de los destructores del juego, que también usan mutex
    if (!ctx) return;
    // Primero los destructores de thread_local (como __cxa_thread_finalize en bionic), al revés.
    while (!tl_dtors.empty()) {
        auto d = tl_dtors.back();
        tl_dtors.pop_back();
        call(ctx, d.first, d.second);
    }
    // Como bionic: hasta PTHREAD_DESTRUCTOR_ITERATIONS (4) pasadas sobre las claves con valor.
    for (int it = 0; it < 4; it++) {
        bool any = false;
        for (int k = 0; k < kMaxKeys; k++) {
            uint64_t v = key_val[k], d;
            {
                std::lock_guard<std::mutex> l(g_key_mu);
                d = g_key_used[k] ? g_key_dtor[k] : 0;
            }
            if (!v || !d) continue;
            key_val[k] = 0;
            any = true;
            call(ctx, d, v);
        }
        if (!any) break;
    }
    munmap(stack, kStack);
#ifdef _WIN32
    win_free(tls);
    win_free(ctx);
#else
    std::free(tls);
    std::free(ctx);
#endif
}

// ---------------------------------------------------------------- argumentos (ABI AArch64)
uint64_t X(Ctx* c, int i) { return c->x[i]; }
void ret(Ctx* c, uint64_t v) { c->x[0] = v; }

// ---------------------------------------------------------------- shims
// pthread_create(pthread_t* out, const pthread_attr_t* attr, void* (*start)(void*), void* arg)
// pthread_attr_t de bionic arm64 (56 bytes): u32 flags (bit 0 = DETACHED) @0, stack_base @8,
// stack_size @16, guard_size @24, i32 sched_policy @32, i32 sched_priority @36.
// La pila del invitado es siempre de 8 MB (stack_size se ignora: solo pide más o menos sitio).
// Un hilo detached se crea detached en el anfitrión; en los dos casos el Ctx, la pila y el TLS
// se liberan al terminar el hilo (destructor thread_local de ThreadState).
struct Start { uint64_t fn, arg; std::string name; };
void* thread_main(void* p) {
    Start s = std::move(*static_cast<Start*>(p));
    delete static_cast<Start*>(p);
    Ctx* c = thread_ctx();
    trace_set_thread(s.name, c->stack_lo, c->stack_hi);
    watch_thread_start(s.fn);
    uint64_t r = call(c, s.fn, s.arg);
    return reinterpret_cast<void*>(r);
}
void sh_pthread_create(Ctx* c) {
    auto* s = new Start{X(c, 2), X(c, 3), trace_child()};
    bool detached = X(c, 1) && (ld<uint32_t>(X(c, 1)) & 1);
    pthread_attr_t a;
    pthread_attr_init(&a);
    if (detached) pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_t th;
    int e = pthread_create(&th, &a, thread_main, s);
    pthread_attr_destroy(&a);
    if (e) { delete s; ret(c, (uint32_t)e); return; }
    std::memcpy(reinterpret_cast<void*>(X(c, 0)), &th, 8);   // pthread_t de bionic: long (8 bytes)
    ret(c, 0);
}
// Atributos: mismos bytes que bionic (pthread_attr_init pone stack_size = 1 MB - guarda... ver
// bionic/libc/bionic/pthread_attr.cpp: PTHREAD_STACK_SIZE_DEFAULT y guard = PAGE_SIZE).
void sh_pthread_attr_init(Ctx* c) {
    uint64_t a = X(c, 0);
    for (int i = 0; i < 56; i += 8) st<uint64_t>(a + i, 0);
    st<uint64_t>(a + 16, (1 << 20) - 2 * 4096);   // PTHREAD_STACK_SIZE_DEFAULT
    st<uint64_t>(a + 24, 4096);                   // PTHREAD_GUARD_SIZE
    ret(c, 0);
}
void sh_pthread_attr_destroy(Ctx* c) {
    for (int i = 0; i < 56; i += 8) st<uint64_t>(X(c, 0) + i, 0x4242424242424242ull);   // como bionic: memset 0x42
    ret(c, 0);
}
void sh_pthread_attr_setdetachstate(Ctx* c) {
    uint64_t a = X(c, 0);
    int v = (int)X(c, 1);
    if (v != 0 && v != 1) { ret(c, 22); return; }
    st<uint32_t>(a, (ld<uint32_t>(a) & ~1u) | (uint32_t)v);
    ret(c, 0);
}
void sh_pthread_attr_setstacksize(Ctx* c) {
    if (X(c, 1) < 16384) { ret(c, 22); return; }   // PTHREAD_STACK_MIN de bionic arm64
    st<uint64_t>(X(c, 0) + 16, X(c, 1));
    ret(c, 0);
}
pthread_t to_host(uint64_t v) { pthread_t t; std::memcpy(&t, &v, 8); return t; }
void sh_pthread_detach(Ctx* c) { ret(c, (uint32_t)pthread_detach(to_host(X(c, 0)))); }
void sh_pthread_self(Ctx* c) { pthread_t t = pthread_self(); uint64_t v; std::memcpy(&v, &t, 8); ret(c, v); }
void sh_pthread_equal(Ctx* c) { ret(c, X(c, 0) == X(c, 1)); }
void sh_pthread_setname_np(Ctx* c) {
    char n[16];
    std::snprintf(n, sizeof n, "%s", reinterpret_cast<const char*>(X(c, 1)));   // bionic: ERANGE si >15; aquí se recorta
    ret(c, (uint32_t)pthread_setname_np(to_host(X(c, 0)), n));
}
// __cxa_thread_atexit_impl(dtor, obj, dso): destructores de variables thread_local.
// Los destructores de claves y thread_local corren al terminar el hilo si tiene ThreadState.
// (Auditoría de la tarea 6: con un marco del invitado activo nada usa el Ctx de thread_ctx();
// esto solo asegura el estado del hilo, sin devolver ni tocar ningún Ctx.)
void ensure_state() {
    if (!t_state.ctx) t_state.ctx = make_ctx(&t_state.stack, &t_state.tls);
}
void sh___cxa_thread_atexit_impl(Ctx* c) {
    ensure_state();
    t_state.tl_dtors.push_back({X(c, 0), X(c, 1)});
    ret(c, 0);
}
void sh_pthread_join(Ctx* c) {
    pthread_t th;
    uint64_t v = X(c, 0);
    std::memcpy(&th, &v, 8);
    void* r = nullptr;
    int e = pthread_join(th, &r);
    if (!e && X(c, 1)) std::memcpy(reinterpret_cast<void*>(X(c, 1)), &r, 8);
    ret(c, (uint32_t)e);
}
// pthread_once(pthread_once_t* once, void (*init)(void)): pthread_once_t de bionic es un int con
// los mismos estados que usa bionic: 0 sin empezar, 1 en curso, 2 hecho.
void sh_pthread_once(Ctx* c) {
    int* p = reinterpret_cast<int*>(X(c, 0));
    uint64_t init = X(c, 1);
    int z = 0;
    if (__atomic_load_n(p, __ATOMIC_ACQUIRE) != 2) {
        if (__atomic_compare_exchange_n(p, &z, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            call(c, init);   // reentrante, mismo Ctx
            __atomic_store_n(p, 2, __ATOMIC_RELEASE);
        } else {
            while (__atomic_load_n(p, __ATOMIC_ACQUIRE) != 2) sched_yield();
        }
    }
    ret(c, 0);
}
// pthread_key_create(pthread_key_t* key, void (*dtor)(void*)): pthread_key_t de bionic es un int.
void sh_pthread_key_create(Ctx* c) {
    std::lock_guard<std::mutex> l(g_key_mu);
    for (int k = 0; k < kMaxKeys; k++)
        if (!g_key_used[k]) {
            g_key_used[k] = true;
            g_key_dtor[k] = X(c, 1);
            int32_t kk = k;
            std::memcpy(reinterpret_cast<void*>(X(c, 0)), &kk, 4);
            ret(c, 0);
            return;
        }
    ret(c, 11);   // EAGAIN
}
void sh_pthread_key_delete(Ctx* c) {
    std::lock_guard<std::mutex> l(g_key_mu);
    uint32_t k = (uint32_t)X(c, 0);
    if (k < kMaxKeys) g_key_used[k] = false;
    ret(c, k < kMaxKeys ? 0 : 22);
}
void sh_pthread_getspecific(Ctx* c) {
    uint32_t k = (uint32_t)X(c, 0);
    ret(c, k < kMaxKeys ? t_state.key_val[k] : 0);
}
void sh_pthread_setspecific(Ctx* c) {
    uint32_t k = (uint32_t)X(c, 0);
    ensure_state();   // el hilo necesita ThreadState vivo para que corran los destructores
    if (k < kMaxKeys) t_state.key_val[k] = X(c, 1);
    ret(c, k < kMaxKeys ? 0 : 22);
}
// __cxa_atexit(void (*fn)(void*), void* arg, void* dso): se guarda y se ejecuta en run_atexit().
std::mutex g_atexit_mu;
std::vector<AtexitEntry> g_atexit;
void sh___cxa_atexit(Ctx* c) {
    std::lock_guard<std::mutex> l(g_atexit_mu);
    g_atexit.push_back({X(c, 0), X(c, 1), X(c, 2)});
    ret(c, 0);
}
// qsort(base, n, size, cmp): el comparador es código del invitado.
// shortcut: usa el qsort de glibc, no el de bionic (OpenBSD). Con elementos que comparan igual el
// orden final puede diferir del de Android; si importa (orden de dibujado...), portar el de bionic.
void sh_qsort(Ctx* c) {
    struct Cmp { Ctx* c; uint64_t fn; };
    Cmp cmp{c, X(c, 3)};
#ifdef _WIN32
    // mingw no tiene qsort_r (GNU): el contexto viaja en un thread_local.
    static thread_local Cmp* t_cmp;
    t_cmp = &cmp;
    std::qsort(reinterpret_cast<void*>(X(c, 0)), X(c, 1), X(c, 2), [](const void* a, const void* b) {
        Cmp* k = t_cmp;
        return (int)(int32_t)call(k->c, k->fn, (uint64_t)a, (uint64_t)b);
    });
    t_cmp = nullptr;
#else
    qsort_r(reinterpret_cast<void*>(X(c, 0)), X(c, 1), X(c, 2),
            [](const void* a, const void* b, void* u) {
                auto* k = static_cast<Cmp*>(u);
                return (int)(int32_t)call(k->c, k->fn, (uint64_t)a, (uint64_t)b);
            },
            &cmp);
#endif
}

// __cxa_throw(objeto, type_info*, destructor): las excepciones C++ del invitado no se soportan
// (haría falta desenrollar la pila invitada con .eh_frame). Se aborta con el tipo y el backtrace.
void sh___cxa_throw(Ctx* c) {
    std::string type = "?";
    uint64_t ti = X(c, 1);
    // std::type_info: {vtable*, const char* nombre_mangled}
    if (ti >= g_base && ti < g_base + (1ull << 32)) type = reinterpret_cast<const char*>(ld<uint64_t>(ti + 8));
    std::fprintf(stderr, "rt: el invitado lanzó una excepción C++ (__cxa_throw, tipo %s); no soportado.\nbacktrace del invitado:\n%s",
                 type.c_str(), guest_backtrace(c).c_str());
    std::abort();
}

}  // namespace

// ---------------------------------------------------------------- API
Ctx* thread_ctx() {
    if (!t_state.ctx) t_state.ctx = make_ctx(&t_state.stack, &t_state.tls);
    return t_state.ctx;
}

Ctx* new_ctx() {
    void* st;
    BionicTls* tls;
    return make_ctx(&st, &tls);   // shortcut: no se libera nunca (solo lo usan los tests)
}

uint64_t call_addr(Ctx* c, uint64_t guest_addr) {
    // Una llamada anidada no debe perder estado que el invitado que la rodea todavía necesita y
    // que no es parte del ABI: el destino de dispatch (pc), la entrada elegida y el monitor
    // exclusivo. Los registros callee-saved los conserva la propia función llamada.
    uint64_t pc = c->pc, x30 = c->x[30];
    uint32_t entry = c->entry;
    c->pc = guest_addr;
    c->x[30] = 0;   // un "ret" de la función llamada simplemente vuelve a este C++
    dispatch(c);
    c->pc = pc;
    c->entry = entry;
    c->x[30] = x30;
    return c->x[0];
}

void run_atexit(Ctx* c) {
    std::vector<AtexitEntry> v;
    {
        std::lock_guard<std::mutex> l(g_atexit_mu);
        v = g_atexit;
    }
    for (auto it = v.rbegin(); it != v.rend(); ++it) call(c, it->fn, it->arg);
}
const std::vector<AtexitEntry>& atexit_list() { return g_atexit; }

std::string guest_symbol(uint64_t addr) {
    // Entrada más cercana por debajo (la tabla generada no está ordenada: búsqueda lineal; solo
    // se usa en mensajes de error).
    const FnEntry* best = nullptr;
    uint64_t off = addr - g_base;
    for (size_t i = 0; i < g_fn_count; i++)
        if (g_fn_table[i].off <= off && (!best || g_fn_table[i].off > best->off)) best = &g_fn_table[i];
    char b[256];
    if (!best || off > (1ull << 32)) std::snprintf(b, sizeof b, "0x%llx (fuera del .so)", (unsigned long long)addr);
    else std::snprintf(b, sizeof b, "0x%llx %s+0x%llx", (unsigned long long)off, best->name ? best->name : "?",
                       (unsigned long long)(off - best->off));
    return b;
}

std::string guest_backtrace(const Ctx* c) {
    std::string s = "  #0 " + guest_symbol(c->x[30]) + "\n";
    uint64_t fp = c->x[29];
    for (int i = 1; i < 64 && fp && !(fp & 15) && fp >= c->stack_lo && fp + 16 <= c->stack_hi; i++) {
        uint64_t lr = ld<uint64_t>(fp + 8), next = ld<uint64_t>(fp);
        if (!lr) break;
        s += "  #" + std::to_string(i) + " " + guest_symbol(lr) + "\n";
        if (next <= fp) break;   // la cadena siempre sube por la pila
        fp = next;
    }
    return s;
}

Shim find_thread_shim(const std::string& name) {
#define E(n) if (name == #n) return sh_##n
    E(pthread_create); E(pthread_join); E(pthread_once); E(pthread_key_create); E(pthread_key_delete);
    E(pthread_getspecific); E(pthread_setspecific); E(__cxa_atexit); E(qsort); E(__cxa_throw);
    E(pthread_attr_init); E(pthread_attr_destroy); E(pthread_attr_setdetachstate); E(pthread_attr_setstacksize);
    E(pthread_detach); E(pthread_self); E(pthread_equal); E(pthread_setname_np); E(__cxa_thread_atexit_impl);
#undef E
    return nullptr;
}

}  // namespace rt

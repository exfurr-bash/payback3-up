// sync.cpp — mutex, condvar, rwlock y semáforos del invitado (tarea 3 de M3).
//
// pthread_mutex_t / pthread_cond_t / pthread_rwlock_t de bionic arm64 miden lo mismo que los de
// glibc x86-64 (40 / 48 / 56 bytes, comprobado con static_assert), así que se usa LA MEMORIA DEL
// INVITADO directamente como objeto de glibc. Ventajas frente a la tabla de M2:
//   * un mutex en memoria liberada y reutilizada empieza limpio (en la tabla seguía bloqueado);
//   * se respeta el tipo (normal / recursivo / errorcheck), con su trylock y sus errores;
//   * pthread_cond_wait funciona con el propio mutex del invitado.
//
// Inicializadores estáticos de bionic (bionic/libc/include/pthread.h):
//   PTHREAD_MUTEX_INITIALIZER              { 0 }           -> en glibc, todo a cero = normal: válido tal cual
//   PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP { 1 << 14 }     -> hay que convertirlo
//   PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP{ 2 << 14 }     -> hay que convertirlo
//   PTHREAD_COND_INITIALIZER / PTHREAD_RWLOCK_INITIALIZER  todo a cero, igual que en glibc.
// Un mutex de glibc de tipo normal/recursivo/errorcheck solo tiene 0, 1 o 2 en su primera palabra
// (__lock), así que 0x4000 / 0x8000 con el resto a cero solo puede ser el inicializador de bionic:
// se convierte en el primer uso (fijando __kind ANTES de poner __lock a 0, bajo un cerrojo global
// que solo se toma en ese caso).
//
// pthread_mutexattr_t y pthread_condattr_t de bionic son un long; se interpretan con su formato
// (tipo en los bits 0-3; reloj en el bit 1) y se traducen a atributos de glibc en el init.
// sem_t de bionic mide 16 bytes y el de glibc 32: los semáforos van en una tabla aparte, que
// sem_init recrea (así una dirección reutilizada empieza de nuevo).
//
// En las comparaciones con el oráculo (test_init) esos bytes cambian de formato: sync_objects()
// da la lista de objetos tocados para enmascararlos.
#include <pthread.h>
#include <semaphore.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

#include "rt_host.hpp"

#ifndef _WIN32
static_assert(sizeof(pthread_mutex_t) == 40 && sizeof(pthread_cond_t) == 48 && sizeof(pthread_rwlock_t) == 56,
              "glibc x86-64: los tamaños de bionic arm64");

namespace rt {

namespace {

std::mutex g_conv_mu;   // solo para convertir inicializadores estáticos
std::mutex g_objs_mu;
std::map<uint64_t, uint32_t> g_objs;   // dirección -> tamaño (para enmascarar en el oráculo)

void note(uint64_t a, uint32_t size) {
    std::lock_guard<std::mutex> l(g_objs_mu);
    g_objs[a] = size;
}

pthread_mutex_t* guest_mutex(uint64_t a) {
    auto* w = reinterpret_cast<uint32_t*>(a);
    uint32_t w0 = __atomic_load_n(w, __ATOMIC_ACQUIRE);
    if ((w0 == 0x4000 || w0 == 0x8000)) {
        std::lock_guard<std::mutex> l(g_conv_mu);
        w0 = __atomic_load_n(w, __ATOMIC_ACQUIRE);
        bool rest_zero = true;
        for (int i = 1; i < 10; i++) rest_zero &= w[i] == 0;
        if ((w0 == 0x4000 || w0 == 0x8000) && rest_zero) {
            // glibc x86-64: int __lock (+0), unsigned __count, int __owner, unsigned __nusers, int __kind (+16)
            __atomic_store_n(&w[4], w0 == 0x4000 ? (uint32_t)PTHREAD_MUTEX_RECURSIVE : (uint32_t)PTHREAD_MUTEX_ERRORCHECK, __ATOMIC_RELAXED);
            __atomic_store_n(&w[0], 0u, __ATOMIC_RELEASE);
        }
    }
    note(a, 40);
    return reinterpret_cast<pthread_mutex_t*>(a);
}

uint64_t X(Ctx* c, int i) { return c->x[i]; }
void ret(Ctx* c, uint64_t v) { c->x[0] = v; }

// ---------------------------------------------------------------- mutex
void sh_pthread_mutexattr_init(Ctx* c) { st<int64_t>(X(c, 0), 0); ret(c, 0); }   // PTHREAD_MUTEX_DEFAULT, privado
void sh_pthread_mutexattr_destroy(Ctx* c) { st<int64_t>(X(c, 0), -1); ret(c, 0); }
void sh_pthread_mutexattr_settype(Ctx* c) {
    int64_t t = (int32_t)X(c, 1);
    if (t < 0 || t > 2) { ret(c, EINVAL); return; }
    st<int64_t>(X(c, 0), (ld<int64_t>(X(c, 0)) & ~0xfll) | t);
    ret(c, 0);
}
void sh_pthread_mutexattr_gettype(Ctx* c) { st<int32_t>(X(c, 1), (int32_t)(ld<int64_t>(X(c, 0)) & 0xf)); ret(c, 0); }
void sh_pthread_mutex_init(Ctx* c) {
    int type = X(c, 1) ? (int)(ld<int64_t>(X(c, 1)) & 0xf) : PTHREAD_MUTEX_NORMAL;
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, type);   // bionic y glibc: NORMAL 0, RECURSIVE 1, ERRORCHECK 2
    note(X(c, 0), 40);
    ret(c, (uint32_t)pthread_mutex_init(reinterpret_cast<pthread_mutex_t*>(X(c, 0)), &a));
    pthread_mutexattr_destroy(&a);
}
void sh_pthread_mutex_destroy(Ctx* c) { ret(c, (uint32_t)pthread_mutex_destroy(guest_mutex(X(c, 0)))); }
void sh_pthread_mutex_lock(Ctx* c) { ret(c, (uint32_t)pthread_mutex_lock(guest_mutex(X(c, 0)))); }
void sh_pthread_mutex_unlock(Ctx* c) { ret(c, (uint32_t)pthread_mutex_unlock(guest_mutex(X(c, 0)))); }
void sh_pthread_mutex_trylock(Ctx* c) { ret(c, (uint32_t)pthread_mutex_trylock(guest_mutex(X(c, 0)))); }

// ---------------------------------------------------------------- condvar
// bionic: condattr = long; bit 0 compartido, bit 1 reloj (0 REALTIME, 1 MONOTONIC).
void sh_pthread_condattr_init(Ctx* c) { st<int64_t>(X(c, 0), 0); ret(c, 0); }
void sh_pthread_condattr_destroy(Ctx* c) { st<int64_t>(X(c, 0), 0xdead); ret(c, 0); }
void sh_pthread_condattr_setclock(Ctx* c) {
    int64_t clk = (int32_t)X(c, 1);
    if (clk != CLOCK_REALTIME && clk != CLOCK_MONOTONIC) { ret(c, EINVAL); return; }
    st<int64_t>(X(c, 0), (ld<int64_t>(X(c, 0)) & ~2ll) | (clk << 1));
    ret(c, 0);
}
void sh_pthread_cond_init(Ctx* c) {
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    if (X(c, 1)) pthread_condattr_setclock(&a, (ld<int64_t>(X(c, 1)) >> 1) & 1 ? CLOCK_MONOTONIC : CLOCK_REALTIME);
    note(X(c, 0), 48);
    ret(c, (uint32_t)pthread_cond_init(reinterpret_cast<pthread_cond_t*>(X(c, 0)), &a));
    pthread_condattr_destroy(&a);
}
pthread_cond_t* guest_cond(uint64_t a) { note(a, 48); return reinterpret_cast<pthread_cond_t*>(a); }
void sh_pthread_cond_destroy(Ctx* c) { ret(c, (uint32_t)pthread_cond_destroy(guest_cond(X(c, 0)))); }
void sh_pthread_cond_signal(Ctx* c) { ret(c, (uint32_t)pthread_cond_signal(guest_cond(X(c, 0)))); }
void sh_pthread_cond_broadcast(Ctx* c) { ret(c, (uint32_t)pthread_cond_broadcast(guest_cond(X(c, 0)))); }
void sh_pthread_cond_wait(Ctx* c) { ret(c, (uint32_t)pthread_cond_wait(guest_cond(X(c, 0)), guest_mutex(X(c, 1)))); }
// struct timespec: { long tv_sec; long tv_nsec; } igual en las dos.
void sh_pthread_cond_timedwait(Ctx* c) {
    ret(c, (uint32_t)pthread_cond_timedwait(guest_cond(X(c, 0)), guest_mutex(X(c, 1)), reinterpret_cast<const timespec*>(X(c, 2))));
}

// ---------------------------------------------------------------- rwlock (el juego solo usa el inicializador estático)
pthread_rwlock_t* guest_rw(uint64_t a) { note(a, 56); return reinterpret_cast<pthread_rwlock_t*>(a); }
void sh_pthread_rwlock_rdlock(Ctx* c) { ret(c, (uint32_t)pthread_rwlock_rdlock(guest_rw(X(c, 0)))); }
void sh_pthread_rwlock_wrlock(Ctx* c) { ret(c, (uint32_t)pthread_rwlock_wrlock(guest_rw(X(c, 0)))); }
void sh_pthread_rwlock_unlock(Ctx* c) { ret(c, (uint32_t)pthread_rwlock_unlock(guest_rw(X(c, 0)))); }

// ---------------------------------------------------------------- semáforos (tabla aparte)
std::mutex g_sem_mu;
std::map<uint64_t, sem_t*> g_sems;
sem_t* guest_sem(uint64_t a) {
    std::lock_guard<std::mutex> l(g_sem_mu);
    sem_t*& s = g_sems[a];
    if (!s) { s = new sem_t; sem_init(s, 0, 0); }
    return s;
}
void sh_sem_init(Ctx* c) {
    std::lock_guard<std::mutex> l(g_sem_mu);
    sem_t*& s = g_sems[X(c, 0)];
    if (!s) s = new sem_t;
    else sem_destroy(s);
    ret(c, (uint32_t)sem_init(s, 0, (unsigned)X(c, 2)));
}
void sh_sem_post(Ctx* c) { ret(c, (uint32_t)sem_post(guest_sem(X(c, 0)))); }
void sh_sem_wait(Ctx* c) {
    int r;
    while ((r = sem_wait(guest_sem(X(c, 0)))) != 0 && errno == EINTR) {}
    ret(c, (uint32_t)r);
}

}  // namespace

std::vector<std::pair<uint64_t, uint32_t>> sync_objects() {
    std::lock_guard<std::mutex> l(g_objs_mu);
    return {g_objs.begin(), g_objs.end()};
}

Shim find_sync_shim(const std::string& name) {
#define E(n) if (name == #n) return sh_##n
    E(pthread_mutexattr_init); E(pthread_mutexattr_destroy); E(pthread_mutexattr_settype); E(pthread_mutexattr_gettype);
    E(pthread_mutex_init); E(pthread_mutex_destroy); E(pthread_mutex_lock); E(pthread_mutex_unlock); E(pthread_mutex_trylock);
    E(pthread_condattr_init); E(pthread_condattr_destroy); E(pthread_condattr_setclock); E(pthread_cond_init);
    E(pthread_cond_destroy); E(pthread_cond_signal); E(pthread_cond_broadcast); E(pthread_cond_wait); E(pthread_cond_timedwait);
    E(pthread_rwlock_rdlock); E(pthread_rwlock_wrlock); E(pthread_rwlock_unlock); E(sem_init); E(sem_post); E(sem_wait);
#undef E
    return nullptr;
}

}  // namespace rt

#else   // _WIN32
// ---------------------------------------------------------------- Windows
// winpthreads no usa el mismo formato que bionic y sus tipos no caben en la memoria del invitado
// (40/48/56 bytes). Se mantienen tablas propias dirección -> objeto del anfitrión; los
// inicializadores estáticos de bionic (0, 1<<14, 2<<14) se reconocen al primer uso.
//
// Cada objeto deja además una marca en la memoria del invitado. Si al buscarlo no coincide, el juego liberó esa memoria y la
// reutilizó con un inicializador estático: el de la tabla (quizá bloqueado) vuelve a su estado inicial. Se reinicia el mismo objeto,
// sin cambiarlo por otro, y se despierta a quien esperara en él: en bionic el estado está en esa memoria y tampoco se queda sin aviso.
#include <atomic>
#include <condition_variable>
#include <chrono>
#include <ctime>
#include <memory>
#include <vector>
#if __has_include(<pthread_time.h>)   // no está en Linux, donde tests/test_sync.cpp compila esta rama
#include <pthread_time.h>
#endif

namespace rt {

namespace {

constexpr int kKindNormal = 0, kKindRecursive = 1, kKindErrorcheck = 2;
constexpr int kEBusy = 16, kEDeadlk = 35, kEPerm = 1, kEInval = 22, kETimedout = 110;

std::mutex g_objs_mu;
std::map<uint64_t, uint32_t> g_objs;
void note(uint64_t a, uint32_t size) {
    std::lock_guard<std::mutex> l(g_objs_mu);
    g_objs[a] = size;
}

uint64_t cur_tid() { static thread_local char here; return (uint64_t)&here; }

struct GMutex {
    uint32_t tag = 0;
    std::mutex mu;
    std::condition_variable cv;
    int kind = kKindNormal;
    int count = 0;
    uint64_t owner = 0;
    bool locked = false;
    void reset() {
        std::lock_guard<std::mutex> l(mu);
        kind = kKindNormal, count = 0, owner = 0, locked = false;
        cv.notify_all();
    }
};

std::mutex g_tab_mu;
uint32_t g_last_tag = 0;
constexpr uint64_t kTag = 24;   // dentro de los 40, 48 y 56 bytes de mutex, condvar y rwlock
template <class T> using Table = std::map<uint64_t, std::shared_ptr<T>>;
// Con g_tab_mu tomado. init: el juego lo inicializa ahora.
template <class T> std::shared_ptr<T> get_obj(Table<T>& tab, uint64_t a, bool init = false) {
    auto& o = tab[a];
    if (!o) o = std::make_shared<T>();
    else if (!init && ld<uint32_t>(a + kTag) == o->tag) return o;
    else o->reset();
    st<uint32_t>(a + kTag, o->tag = ++g_last_tag);
    return o;
}
Table<GMutex> g_mutexes;

std::shared_ptr<GMutex> mutex_obj(uint64_t a) {
    note(a, 40);
    std::lock_guard<std::mutex> l(g_tab_mu);
    const uint32_t last = g_last_tag;
    auto m = get_obj(g_mutexes, a);
    if (g_last_tag == last) return m;
    // Inicializador estático de bionic: primera palabra 0 / 1<<14 / 2<<14.
    uint32_t w0 = ld<uint32_t>(a);
    if (w0 == 0x4000) { m->kind = kKindRecursive; st<uint32_t>(a, 0); }
    else if (w0 == 0x8000) { m->kind = kKindErrorcheck; st<uint32_t>(a, 0); }
    // Como glibc: __kind en +16 para que las comparaciones con el oráculo cuadren.
    st<int32_t>(a + 16, m->kind);
    return m;
}

int mutex_lock(uint64_t a) {
    auto m = mutex_obj(a);
    uint64_t tid = cur_tid();
    std::unique_lock<std::mutex> l(m->mu);
    if (m->locked && m->owner == tid) {
        if (m->kind == kKindRecursive) { m->count++; return 0; }
        if (m->kind == kKindErrorcheck) return kEDeadlk;
    }
    m->cv.wait(l, [&] { return !m->locked; });
    m->locked = true;
    m->owner = tid;
    m->count = 1;
    return 0;
}

int mutex_trylock(uint64_t a) {
    auto m = mutex_obj(a);
    uint64_t tid = cur_tid();
    std::lock_guard<std::mutex> l(m->mu);
    if (!m->locked) { m->locked = true; m->owner = tid; m->count = 1; return 0; }
    if (m->owner == tid) {
        if (m->kind == kKindRecursive) { m->count++; return 0; }
        if (m->kind == kKindErrorcheck) return kEDeadlk;
    }
    return kEBusy;
}

int mutex_unlock(uint64_t a) {
    auto m = mutex_obj(a);
    uint64_t tid = cur_tid();
    std::lock_guard<std::mutex> l(m->mu);
    if (!m->locked) return kEPerm;
    if (m->kind != kKindNormal && m->owner != tid) return kEPerm;
    if (m->kind == kKindRecursive && m->count > 1) { m->count--; return 0; }
    if (m->kind == kKindErrorcheck) m->count = 0;
    m->locked = false;
    m->owner = 0;
    m->cv.notify_one();
    return 0;
}

int mutex_destroy(uint64_t a) {
    note(a, 40);
    std::lock_guard<std::mutex> l(g_tab_mu);
    if (auto it = g_mutexes.find(a); it != g_mutexes.end() && it->second->tag == ld<uint32_t>(a + kTag)) {
        std::lock_guard<std::mutex> ml(it->second->mu);
        if (it->second->locked) return kEBusy;
    }
    g_mutexes.erase(a);
    return 0;
}

struct GCond {
    uint32_t tag = 0;
    std::mutex mu;
    std::condition_variable cv;
    unsigned seq = 0;
    int clock = 0;   // 0 REALTIME, 1 MONOTONIC
    void reset() {
        std::lock_guard<std::mutex> l(mu);
        clock = 0, seq++;
        cv.notify_all();
    }
};

Table<GCond> g_conds;
std::shared_ptr<GCond> cond_obj(uint64_t a) {
    note(a, 48);
    std::lock_guard<std::mutex> l(g_tab_mu);
    return get_obj(g_conds, a);
}

uint64_t X(Ctx* c, int i) { return c->x[i]; }
void ret(Ctx* c, uint64_t v) { c->x[0] = v; }

// ---------------------------------------------------------------- mutex shims
void sh_pthread_mutexattr_init(Ctx* c) { st<int64_t>(X(c, 0), 0); ret(c, 0); }
void sh_pthread_mutexattr_destroy(Ctx* c) { st<int64_t>(X(c, 0), -1); ret(c, 0); }
void sh_pthread_mutexattr_settype(Ctx* c) {
    int64_t t = (int32_t)X(c, 1);
    if (t < 0 || t > 2) { ret(c, kEInval); return; }
    st<int64_t>(X(c, 0), (ld<int64_t>(X(c, 0)) & ~0xfll) | t);
    ret(c, 0);
}
void sh_pthread_mutexattr_gettype(Ctx* c) { st<int32_t>(X(c, 1), (int32_t)(ld<int64_t>(X(c, 0)) & 0xf)); ret(c, 0); }
void sh_pthread_mutex_init(Ctx* c) {
    uint64_t a = X(c, 0);
    int kind = X(c, 1) ? (int)(ld<int64_t>(X(c, 1)) & 0xf) : kKindNormal;
    if (kind < 0 || kind > 2) kind = kKindNormal;
    {
        std::lock_guard<std::mutex> l(g_tab_mu);
        for (int i = 0; i < 40; i += 4) st<uint32_t>(a + i, 0);
        st<int32_t>(a + 16, kind);
        get_obj(g_mutexes, a, true)->kind = kind;
    }
    note(a, 40);
    ret(c, 0);
}
void sh_pthread_mutex_destroy(Ctx* c) { ret(c, (uint32_t)mutex_destroy(X(c, 0))); }
void sh_pthread_mutex_lock(Ctx* c) { ret(c, (uint32_t)mutex_lock(X(c, 0))); }
void sh_pthread_mutex_unlock(Ctx* c) { ret(c, (uint32_t)mutex_unlock(X(c, 0))); }
void sh_pthread_mutex_trylock(Ctx* c) { ret(c, (uint32_t)mutex_trylock(X(c, 0))); }

// ---------------------------------------------------------------- condvar shims
void sh_pthread_condattr_init(Ctx* c) { st<int64_t>(X(c, 0), 0); ret(c, 0); }
void sh_pthread_condattr_destroy(Ctx* c) { st<int64_t>(X(c, 0), 0xdead); ret(c, 0); }
void sh_pthread_condattr_setclock(Ctx* c) {
    int64_t clk = (int32_t)X(c, 1);
    if (clk != CLOCK_REALTIME && clk != CLOCK_MONOTONIC) { ret(c, kEInval); return; }
    st<int64_t>(X(c, 0), (ld<int64_t>(X(c, 0)) & ~2ll) | (clk << 1));
    ret(c, 0);
}
void sh_pthread_cond_init(Ctx* c) {
    {
        std::lock_guard<std::mutex> l(g_tab_mu);
        get_obj(g_conds, X(c, 0), true)->clock = X(c, 1) ? (int)((ld<int64_t>(X(c, 1)) >> 1) & 1) : 0;
    }
    note(X(c, 0), 48);
    ret(c, 0);
}
void sh_pthread_cond_destroy(Ctx* c) {
    note(X(c, 0), 48);
    std::lock_guard<std::mutex> l(g_tab_mu);
    if (auto it = g_conds.find(X(c, 0)); it != g_conds.end()) it->second->reset(), g_conds.erase(it);
    ret(c, 0);
}
void sh_pthread_cond_signal(Ctx* c) {
    auto cond = cond_obj(X(c, 0));
    // Avisar con cond->mu tomado: si no, un hilo que empezara a esperar justo ahora podría llevarse el aviso de otro.
    std::lock_guard<std::mutex> l(cond->mu);
    cond->seq++;
    cond->cv.notify_one();
    ret(c, 0);
}
void sh_pthread_cond_broadcast(Ctx* c) {
    auto cond = cond_obj(X(c, 0));
    { std::lock_guard<std::mutex> l(cond->mu); cond->seq++; }
    cond->cv.notify_all();
    ret(c, 0);
}
void sh_pthread_cond_wait(Ctx* c) {
    auto cond = cond_obj(X(c, 0));
    auto m = mutex_obj(X(c, 1));
    uint64_t tid = cur_tid();
    unsigned s;
    { std::lock_guard<std::mutex> l(cond->mu); s = cond->seq; }
    // Suelta el mutex del invitado entero (aunque sea recursivo), como pthread_cond_wait.
    {
        std::lock_guard<std::mutex> l(m->mu);
        if (m->locked) { m->locked = false; m->owner = 0; m->count = 0; m->cv.notify_one(); }
    }
    std::unique_lock<std::mutex> lk(cond->mu);
    cond->cv.wait(lk, [&] { return cond->seq != s; });
    lk.unlock();
    // Readquiere.
    std::unique_lock<std::mutex> ml(m->mu);
    m->cv.wait(ml, [&] { return !m->locked; });
    m->locked = true;
    m->owner = tid;
    m->count = 1;
    ret(c, 0);
}
void sh_pthread_cond_timedwait(Ctx* c) {
    auto cond = cond_obj(X(c, 0));
    auto m = mutex_obj(X(c, 1));
    // El invitado es arm64 (timespec con dos enteros de 64 bits); en Windows el long de mingw
    // es de 32, as�� que se lee a mano en vez de reinterpretar como el timespec del anfitri��n.
    uint64_t tsp = X(c, 2);
    const int64_t gsec = ld<int64_t>(tsp), gnsec = ld<int64_t>(tsp + 8);
    uint64_t tid = cur_tid();
    unsigned s;
    { std::lock_guard<std::mutex> l(cond->mu); s = cond->seq; }
    {
        std::lock_guard<std::mutex> l(m->mu);
        if (m->locked) { m->locked = false; m->owner = 0; m->count = 0; m->cv.notify_one(); }
    }
    int r = 0;
    {
        std::unique_lock<std::mutex> lk(cond->mu);
        // Espera relativa a partir del reloj que use la condvar (el invitado da tiempo absoluto).
        timespec now{};
        if (cond->clock == 0) {
            auto tp = std::chrono::system_clock::now();
            auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(tp.time_since_epoch()).count();
            now.tv_sec = (time_t)(ns / 1000000000LL);
            now.tv_nsec = (long)(ns % 1000000000LL);
        } else {
            auto tp = std::chrono::steady_clock::now();
            auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(tp.time_since_epoch()).count();
            now.tv_sec = (time_t)(ns / 1000000000LL);
            now.tv_nsec = (long)(ns % 1000000000LL);
        }
        // Con CLOCK_MONOTONIC el invitado usa clock_gettime(CLOCK_MONOTONIC) de winpthreads, que
        // no tiene por qué coincidir con steady_clock: se calcula el plazo con el mismo reloj.
        long long sec = (long long)gsec, nsec = (long long)gnsec;
        if (cond->clock != 0) {
            timespec wp{};
            ::clock_gettime(CLOCK_MONOTONIC, &wp);
            sec -= wp.tv_sec;
            nsec -= wp.tv_nsec;
        } else {
            sec -= (long long)now.tv_sec;
            nsec -= (long long)now.tv_nsec;
        }
        long long total = sec * 1000000000LL + nsec;
        if (total <= 0) {
            r = cond->seq != s ? 0 : kETimedout;
        } else {
            auto dl = std::chrono::steady_clock::now() + std::chrono::nanoseconds(total);
            if (cond->cv.wait_until(lk, dl, [&] { return cond->seq != s; })) r = 0;
            else r = kETimedout;
        }
    }
    std::unique_lock<std::mutex> ml(m->mu);
    m->cv.wait(ml, [&] { return !m->locked; });
    m->locked = true;
    m->owner = tid;
    m->count = 1;
    ret(c, (uint32_t)r);
}

// ---------------------------------------------------------------- rwlock shims
// Con std::shared_mutex no se sabe si quien suelta lo tenía para leer o para escribir, y soltarlo mal deja el de libc++ cerrado
// para siempre. Como en glibc y bionic, un escritor en espera no frena a los lectores.
struct GRwlock {
    uint32_t tag = 0;
    std::mutex mu;
    std::condition_variable cv;
    int readers = 0;
    bool writer = false;
    void reset() {
        std::lock_guard<std::mutex> l(mu);
        readers = 0, writer = false;
        cv.notify_all();
    }
};
Table<GRwlock> g_rwlocks;
std::shared_ptr<GRwlock> rw_obj(uint64_t a) {
    note(a, 56);
    std::lock_guard<std::mutex> l(g_tab_mu);
    return get_obj(g_rwlocks, a);
}
void sh_pthread_rwlock_rdlock(Ctx* c) {
    auto rw = rw_obj(X(c, 0));
    std::unique_lock<std::mutex> l(rw->mu);
    rw->cv.wait(l, [&] { return !rw->writer; });
    rw->readers++;
    ret(c, 0);
}
void sh_pthread_rwlock_wrlock(Ctx* c) {
    auto rw = rw_obj(X(c, 0));
    std::unique_lock<std::mutex> l(rw->mu);
    rw->cv.wait(l, [&] { return !rw->writer && !rw->readers; });
    rw->writer = true;
    ret(c, 0);
}
void sh_pthread_rwlock_unlock(Ctx* c) {
    auto rw = rw_obj(X(c, 0));
    std::lock_guard<std::mutex> l(rw->mu);
    if (rw->writer) rw->writer = false;
    else if (rw->readers) rw->readers--;
    if (!rw->readers) rw->cv.notify_all();
    ret(c, 0);
}

// ---------------------------------------------------------------- semáforos
struct GSem {
    std::mutex mu;
    std::condition_variable cv;
    unsigned count = 0;
};
Table<GSem> g_sems;
// Como en Linux, el que aún no está en la tabla se crea a 0: un sem_post anterior a la espera no se pierde.
std::shared_ptr<GSem> sem_obj(uint64_t a) {
    std::lock_guard<std::mutex> l(g_tab_mu);
    auto& s = g_sems[a];
    if (!s) s = std::make_shared<GSem>();
    return s;
}
void sh_sem_init(Ctx* c) {   // en el mismo objeto: quien esperara en él sigue recibiendo los avisos
    auto s = sem_obj(X(c, 0));
    std::lock_guard<std::mutex> l(s->mu);
    s->count = (unsigned)X(c, 2);
    s->cv.notify_all();
    ret(c, 0);
}
void sh_sem_post(Ctx* c) {
    auto s = sem_obj(X(c, 0));
    std::lock_guard<std::mutex> l(s->mu);
    s->count++;
    s->cv.notify_one();
    ret(c, 0);
}
void sh_sem_wait(Ctx* c) {
    auto s = sem_obj(X(c, 0));
    std::unique_lock<std::mutex> l(s->mu);
    s->cv.wait(l, [&] { return s->count > 0; });
    s->count--;
    ret(c, 0);
}

}  // namespace

std::vector<std::pair<uint64_t, uint32_t>> sync_objects() {
    std::lock_guard<std::mutex> l(g_objs_mu);
    return {g_objs.begin(), g_objs.end()};
}

Shim find_sync_shim(const std::string& name) {
#define E(n) if (name == #n) return sh_##n
    E(pthread_mutexattr_init); E(pthread_mutexattr_destroy); E(pthread_mutexattr_settype); E(pthread_mutexattr_gettype);
    E(pthread_mutex_init); E(pthread_mutex_destroy); E(pthread_mutex_lock); E(pthread_mutex_unlock); E(pthread_mutex_trylock);
    E(pthread_condattr_init); E(pthread_condattr_destroy); E(pthread_condattr_setclock); E(pthread_cond_init);
    E(pthread_cond_destroy); E(pthread_cond_signal); E(pthread_cond_broadcast); E(pthread_cond_wait); E(pthread_cond_timedwait);
    E(pthread_rwlock_rdlock); E(pthread_rwlock_wrlock); E(pthread_rwlock_unlock); E(sem_init); E(sem_post); E(sem_wait);
#undef E
    return nullptr;
}

}  // namespace rt
#endif

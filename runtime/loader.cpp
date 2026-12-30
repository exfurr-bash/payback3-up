// loader.cpp — carga de libpayback3.so (y de libbionic.so, M3) en memoria, reubicación, imports
// y dispatch.
#include <sys/mman.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "rt_count.hpp"
#include "elf_image.hpp"
#include "guest_watch.hpp"
#include "rt_host.hpp"
#include "target.hpp"
#include "trace.hpp"

// Tablas de la segunda imagen (código generado con --ns=bionic). Débiles: un ejecutable sin
// libbionic recompilada enlaza igual, y load_bionic() lo dice.
namespace bionic::rt {
struct FnEntry { uint64_t off; ::rt::GuestFn fn; const char* name; };
extern const FnEntry g_fn_table[] __attribute__((weak));
extern const size_t g_fn_count __attribute__((weak));
extern const char* const g_import_names[] __attribute__((weak));
extern const size_t g_import_count __attribute__((weak));
uint64_t g_base = 0;
void call_import(::rt::Ctx* c, uint32_t idx);
}  // namespace bionic::rt

namespace rt {

uint64_t g_base = 0;
bool g_oracle_layout = false;

namespace {

constexpr uint64_t kPage = 16384;           // el .so está alineado a 16 KB
constexpr uint64_t kHandleStride = 16;

elfimg::Image* g_img = nullptr;

// Imports de función: cada nombre recibe una dirección "handle" dentro de una zona sin
// permisos. Si el código invitado salta ahí (blr a un puntero leído del GOT o de datos),
// dispatch() reconoce la zona y llama al shim correspondiente.
uint64_t g_handles = 0, g_handles_end = 0;
std::vector<std::string> g_handle_names;
std::vector<Shim> g_handle_shims;
std::map<std::string, uint64_t> g_handle_by_name;

std::vector<Shim> g_import_shims;           // por índice de g_import_names (orden de .rela.plt)
std::vector<Watch> g_import_watch, g_handle_watch;
std::vector<uint64_t> g_import_target;      // != 0: ese import es una función recompilada de libbionic
std::unordered_map<uint64_t, GuestFn> g_fn_by_addr;   // funciones de TODAS las imágenes (dirección absoluta)

// ---------------------------------------------------------------- libbionic (tarea 1 de M3)
// Segunda imagen recompilada (tools/libc/build_bionic_aosp.sh + scripts/bionic.sh): la libm de bionic
// y rand/qsort/strto* de libc.a. Un import del juego que libbionic define va a su función
// recompilada, así que da bit a bit lo mismo que en Android:
//   * llamada directa (bl al PLT): call_import salta a la función;
//   * por puntero (GOT): el handle del import tiene el shim fwd_bionic, que salta a ella.
// Los imports de la propia libbionic (__errno, malloc, memcpy...) usan los shims normales.
elfimg::Image* g_bionic_img = nullptr;
std::vector<Shim> g_bionic_shims;
std::unordered_map<std::string, uint64_t> g_bionic_syms;   // nombre -> dirección absoluta

uint64_t bionic_target(const std::string& n) {
    // Lo que está en libbionic solo para poder enlazarla (tools/libc/bionic_glue.c) no se ofrece.
    if (n == "ungetc" || n == "__srefill") return 0;
    auto it = g_bionic_syms.find(n);
    return it == g_bionic_syms.end() ? 0 : it->second;
}

void fwd_bionic(Ctx* c) {
    c->pc = bionic_target(*handle_name(c->pc));
    dispatch(c);
}

std::recursive_mutex g_handle_mu;   // dlsym/vkGetInstanceProcAddr crean handles desde cualquier hilo
uint64_t handle_for(const std::string& name) {
    std::lock_guard<std::recursive_mutex> l(g_handle_mu);
    auto it = g_handle_by_name.find(name);
    if (it != g_handle_by_name.end()) return it->second;
    uint64_t h = g_handles + kHandleStride * g_handle_names.size();
    if (h >= g_handles_end) { std::fprintf(stderr, "rt: demasiados imports\n"); std::abort(); }
    g_handle_names.push_back(name);
    g_handle_watch.push_back(watch_kind(name));
    g_handle_shims.push_back(bionic_target(name) ? fwd_bionic : find_shim(name));
    g_handle_by_name[name] = h;
    return h;
}

void map_handles() {
    if (g_handles) return;
    // En modo oráculo, en la misma dirección y con el mismo tamaño que en oracle.py.
    size_t hsize = g_oracle_layout ? 0x10000 : 1 << 20;
    void* hwant = g_oracle_layout ? reinterpret_cast<void*>(kOracleHandles) : nullptr;
    void* hz = mmap(hwant, hsize, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | (g_oracle_layout ? MAP_FIXED_NOREPLACE : 0), -1, 0);
    if (hz == MAP_FAILED || (hwant && hz != hwant)) { std::perror("rt: mmap handles"); std::abort(); }
    g_handles = reinterpret_cast<uint64_t>(hz);
    g_handles_end = g_handles + hsize - 0x20;   // las 2 últimas ranuras son EXIT/RET del oráculo
    // Sin realojar nunca: dispatch() lee estos vectores sin cerrojo desde otros hilos.
    size_t cap = (g_handles_end - g_handles) / kHandleStride + 1;
    g_handle_names.reserve(cap);
    g_handle_shims.reserve(cap);
    g_handle_watch.reserve(cap);
}

[[noreturn]] void missing_import(const std::string& name, const Ctx* c = nullptr) {
    std::fprintf(stderr, "rt: import sin implementar: %s\n", name.c_str());
    if (c) std::fprintf(stderr, "backtrace del invitado:\n%s", guest_backtrace(c).c_str());
    trace_note("FATAL import sin implementar: " + name);
    trace_flush_all("missing_import");
    std::abort();
}

// Reserva la imagen, copia los PT_LOAD y aplica RELR + RELA + JMPREL. Devuelve la base.
uint64_t map_and_relocate(elfimg::Image& img, uint64_t fixed_base, int& unresolved) {
    uint64_t span = (img.memory_span() + kPage - 1) & ~(kPage - 1);
    // Anónima = ya a cero, que es lo que necesita .bss. Todo RW: el código ARM nunca se ejecuta,
    // solo se leen sus datos.
    int flags = MAP_PRIVATE | MAP_ANONYMOUS | (fixed_base ? MAP_FIXED_NOREPLACE : 0);
    void* want = reinterpret_cast<void*>(fixed_base);
    void* p = mmap(want, span + kPage, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (p == MAP_FAILED || (fixed_base && p != want)) { std::perror("rt: mmap imagen"); std::abort(); }
    uint64_t base = fixed_base ? fixed_base : ((reinterpret_cast<uint64_t>(p) + kPage - 1) & ~(kPage - 1));
    for (auto& ph : img.phdrs)
        if (ph.p_type == PT_LOAD) std::memcpy(reinterpret_cast<void*>(base + ph.p_vaddr), img.file.data() + ph.p_offset, ph.p_filesz);
    for (auto& r : img.relocs) {
        uint64_t* where = reinterpret_cast<uint64_t*>(base + r.offset);
        switch (r.type) {
        case R_AARCH64_RELATIVE:
            *where = base + (uint64_t)r.addend;
            break;
        case R_AARCH64_ABS64:
        case R_AARCH64_GLOB_DAT:
        case R_AARCH64_JUMP_SLOT: {
            const elfimg::Symbol& s = img.dynsyms.at(r.sym);
            uint64_t v;
            if (s.defined()) v = base + s.value;   // símbolo propio (el .so se resuelve a sí mismo)
            else if (s.type == STT_OBJECT) {
                void* d = find_data_import(s.name);
                if (!d) { std::fprintf(stderr, "rt: dato importado sin implementar: %s\n", s.name.c_str()); unresolved++; }
                v = reinterpret_cast<uint64_t>(d);
            } else v = handle_for(s.name);
            *where = v + (r.type == R_AARCH64_JUMP_SLOT ? 0 : (uint64_t)r.addend);
            break;
        }
        default:
            std::fprintf(stderr, "rt: relocación no soportada tipo %u en 0x%llx\n", r.type, (unsigned long long)r.offset);
            std::abort();
        }
    }
    return base;
}

}  // namespace

// Handle con un shim explícito (JNI y objetos Android falsos). Mismo espacio que los imports,
// así que en modo oráculo las direcciones coinciden si se crean en el mismo orden.
uint64_t register_handle(const std::string& name, Shim s) {
    map_handles();
    std::lock_guard<std::recursive_mutex> l(g_handle_mu);
    uint64_t h = handle_for(name);
    g_handle_shims[(h - g_handles) / kHandleStride] = s;
    return h;
}
const std::string* handle_name(uint64_t addr) {
    if (addr < g_handles || addr >= g_handles + kHandleStride * g_handle_names.size()) return nullptr;
    return &g_handle_names[(addr - g_handles) / kHandleStride];
}

void load_bionic(const std::string& so_path) {
    if (!&bionic::rt::g_fn_count) {
        std::fprintf(stderr, "rt: este ejecutable no lleva libbionic recompilada (scripts/bionic.sh)\n");
        std::abort();
    }
    map_handles();
    g_bionic_img = new elfimg::Image(so_path);
    int unresolved = 0;
    uint64_t base = map_and_relocate(*g_bionic_img, 0, unresolved);
    bionic::rt::g_base = base;
    for (auto& s : g_bionic_img->dynsyms)
        if (s.defined() && s.type == STT_FUNC) g_bionic_syms[s.name] = base + s.value;
    g_bionic_shims.resize(bionic::rt::g_import_count);
    for (size_t i = 0; i < bionic::rt::g_import_count; i++) g_bionic_shims[i] = find_shim(bionic::rt::g_import_names[i]);
    for (size_t i = 0; i < bionic::rt::g_fn_count; i++) g_fn_by_addr[base + bionic::rt::g_fn_table[i].off] = bionic::rt::g_fn_table[i].fn;
    if (std::getenv("RT_VERBOSE"))
        std::fprintf(stderr, "rt: libbionic en 0x%llx, %zu funciones, %zu símbolos\n", (unsigned long long)base, bionic::rt::g_fn_count,
                     g_bionic_syms.size());
}

uint64_t bionic_addr(const std::string& name) { return bionic_target(name); }

void load_image(const std::string& so_path, uint64_t fixed_base) {
    g_img = new elfimg::Image(so_path);
    map_handles();
    int unresolved = 0;
    g_base = map_and_relocate(*g_img, fixed_base, unresolved);

    // Tablas del código generado.
    g_import_shims.resize(g_import_count);
    g_import_target.assign(g_import_count, 0);
    for (size_t i = 0; i < g_import_count; i++) {
        g_import_target[i] = bionic_target(g_import_names[i]);
        g_import_shims[i] = find_shim(g_import_names[i]);
        g_import_watch.push_back(watch_kind(g_import_names[i]));
    }
    for (size_t i = 0; i < g_fn_count; i++) g_fn_by_addr[g_base + g_fn_table[i].off] = g_fn_table[i].fn;

    if (std::getenv("RT_VERBOSE")) {
        size_t missing = 0, routed = 0;
        for (size_t i = 0; i < g_import_count; i++) missing += !g_import_shims[i] && !g_import_target[i], routed += g_import_target[i] != 0;
        std::fprintf(stderr, "rt: imagen en 0x%llx (%llu MB), %zu funciones recompiladas, %zu/%zu imports PLT sin shim, %zu a libbionic, %d datos sin resolver\n",
                     (unsigned long long)g_base, (unsigned long long)(g_img->memory_span() >> 20), g_fn_count, missing, g_import_count, routed,
                     unresolved);
    }
}

// ---------------------------------------------------------------- target
std::string sha256(std::istream& in) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
        0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
        0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
        0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
        0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::string d((std::istreambuf_iterator<char>(in)), {});
    const uint64_t bits = d.size() * 8;
    d += '\x80';
    d.resize((d.size() + 8 + 63) / 64 * 64);
    for (int i = 0; i < 8; i++) d[d.size() - 1 - (size_t)i] = (char)(bits >> 8 * i);
    for (size_t p = 0; p < d.size(); p += 64) {
        uint32_t w[64], v[8];
        for (int i = 0; i < 16; i++) std::memcpy(&w[i], &d[p + 4 * (size_t)i], 4), w[i] = __builtin_bswap32(w[i]);
        auto r = [](uint32_t x, int n) { return x >> n | x << (32 - n); };
        for (int i = 16; i < 64; i++)
            w[i] = w[i - 16] + (r(w[i - 15], 7) ^ r(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] + (r(w[i - 2], 17) ^ r(w[i - 2], 19) ^ w[i - 2] >> 10);
        std::memcpy(v, h, 32);
        for (int i = 0; i < 64; i++) {
            const uint32_t t1 = v[7] + (r(v[4], 6) ^ r(v[4], 11) ^ r(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
            const uint32_t t2 = (r(v[0], 2) ^ r(v[0], 13) ^ r(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
            std::memmove(v + 1, v, 28), v[4] += t1, v[0] = t1 + t2;
        }
        for (int i = 0; i < 8; i++) h[i] += v[i];
    }
    char out[65];
    for (int i = 0; i < 8; i++) std::snprintf(out + 8 * i, 9, "%08x", h[i]);
    return out;
}
// Las direcciones de g:: y el código recompilado solo valen para un .so exacto.
void check_target(const std::string& so) {
    std::ifstream f(so, std::ios::binary);
    if (!f) { std::fprintf(stderr, "rt: no se puede leer %s\n", so.c_str()); std::exit(2); }
    const std::string got = sha256(f);
    if (got == g::kSha256) return;
    std::fprintf(stderr, "rt: este programa es el de Payback 3 %s y %s es de otra versión.\n    sha256 del .so: %s\n    sha256 de la %s: %s\n"
                 "    scripts/jugar.sh elige el programa de cada versión; para añadir una nueva, docs/MIGRACION.md.\n",
                 g::kVersion, so.c_str(), got.c_str(), g::kVersion, g::kSha256);
    std::exit(2);
}

// ---------------------------------------------------------------- recomp --count
std::atomic<FnCounter*> g_counters{nullptr};
FnCounter::FnCounter(uint64_t a) : addr(a), next(g_counters.load(std::memory_order_relaxed)) {
    while (!g_counters.compare_exchange_weak(next, this, std::memory_order_release, std::memory_order_relaxed)) {}
}
void write_counts(const char* path) {
    FILE* f = std::fopen(path, "w");
    if (!f) return;
    size_t n = 0;
    for (FnCounter* k = g_counters.load(std::memory_order_acquire); k; k = k->next, n++)
        std::fprintf(f, "0x%llx\t%llu\n", (unsigned long long)k->addr, (unsigned long long)k->n.load());
    std::fclose(f);
    std::fprintf(stderr, "rt: %zu funciones ejecutadas -> %s\n", n, path);
}

uint64_t export_addr(const std::string& name) {
    for (auto& s : g_img->dynsyms) if (s.defined() && s.name == name) return s.value;
    return 0;
}
uint64_t image_span() { return g_img ? g_img->memory_span() : 0; }

// ---------------------------------------------------------------- llamadas
void call_import(Ctx* c, uint32_t idx) {
    const char* name = idx < g_import_count ? g_import_names[idx] : "?";
    TraceScope ts(c, name);
    WatchScope ws(c, name, idx < g_import_watch.size() ? g_import_watch[idx] : Watch::NO);
    if (idx < g_import_target.size() && g_import_target[idx]) {   // función recompilada de libbionic
        c->pc = g_import_target[idx];
        dispatch(c);
        return;
    }
    Shim s = idx < g_import_shims.size() ? g_import_shims[idx] : nullptr;
    if (!s) missing_import(name, c);
    s(c);
}

void dispatch(Ctx* c) {
    uint64_t pc = c->pc;
    if (pc >= g_handles && pc < g_handles_end) {
        size_t k = (pc - g_handles) / kHandleStride;
        if (!g_handle_shims[k]) missing_import(g_handle_names[k], c);
        TraceScope ts(c, g_handle_names[k].c_str());
        WatchScope ws(c, g_handle_names[k].c_str(), g_handle_watch[k]);
        return g_handle_shims[k](c);
    }
    auto it = g_fn_by_addr.find(pc);
    if (it == g_fn_by_addr.end()) {
        std::fprintf(stderr, "rt: salto a 0x%llx (offset 0x%llx en el .so): función no recompilada\nbacktrace del invitado:\n%s",
                     (unsigned long long)pc, (unsigned long long)(pc - g_base), guest_backtrace(c).c_str());
        std::abort();
    }
    it->second(c);
}

void trap(Ctx* c, uint64_t guest_addr, const char* what) {
    std::fprintf(stderr, "rt: trap en offset 0x%llx: %s (sp=0x%llx)\nbacktrace del invitado:\n%s", (unsigned long long)(guest_addr - g_base), what,
                 (unsigned long long)c->sp, guest_backtrace(c).c_str());
    trace_flush_all("trap");
    std::abort();
}

}  // namespace rt

// Imports de libbionic: shims normales, sin traza (son llamadas internas de libc, no del juego).
void bionic::rt::call_import(::rt::Ctx* c, uint32_t idx) {
    ::rt::Shim s = idx < ::rt::g_bionic_shims.size() ? ::rt::g_bionic_shims[idx] : nullptr;
    if (!s) ::rt::missing_import(std::string("(libbionic) ") + (idx < bionic::rt::g_import_count ? bionic::rt::g_import_names[idx] : "?"));
    s(c);
}

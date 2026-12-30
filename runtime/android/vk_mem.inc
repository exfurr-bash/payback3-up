// vk_mem.inc — memoria Vulkan visible desde la CPU (M5, tarea 1). Se incluye en vulkan.cpp.
//
// OUT/memoria_vk.tsv: una línea por vkAllocateMemory (instante, tipo, flags, tamaño, si se mapeó y los
// usos de los buffers que contiene). Con PB3_VK_MEMWATCH=segundo[,duración] (solo x86-64, diagnóstico)
// además averigua quién LEE memoria mapeada: en cada frame se quitan los permisos de las páginas
// mapeadas; el primer acceso a cada una da SIGSEGV, se anota (lectura o escritura, buffer y pila del
// anfitrión) y la página se abre hasta el frame siguiente. OUT/lecturas_cpu.tsv se resuelve con
// tools/py/lecturas_cpu.py. Solo ve el primer acceso de cada página y frame: una lectura posterior a
// una escritura en la misma página no aparece.
//
// PB3_VK_CACHED=read|all: las asignaciones HOST_VISIBLE sin HOST_CACHED (memoria write-combined: leerla
// desde la CPU es decenas de veces más lento) se hacen con el tipo equivalente HOST_CACHED (mismas
// propiedades y caché). El juego no se entera: sigue creyendo que usa el suyo. "read": solo las que
// el juego lee (ver memory_is_read). Los dos tipos son HOST_COHERENT: no hacen falta más flush ni
// invalidate.
// Esconder los tipos sin caché en memoryTypeBits no sirve: el juego coge el primero que encaja, y tras
// el 2 (GTT sin caché) viene el 3 (VRAM visible, también sin caché).

struct MemRow {
    double ms; uint32_t type; uint64_t size; VkDeviceMemory mem;
    uint8_t* map = nullptr;
    std::set<VkBufferUsageFlags> usages;
};
std::vector<MemRow> g_mem_rows;
std::map<VkDeviceMemory, size_t> g_mem_log;   // asignación viva -> fila
struct BufInfo { VkDeviceSize size; VkBufferUsageFlags usage; VkDeviceMemory mem; VkDeviceSize off; };
std::map<VkBuffer, BufInfo> g_bufs;

uint64_t sp_vkCreateBuffer(uint64_t* a, void* f) {
    auto* ci = reinterpret_cast<const VkBufferCreateInfo*>(a[1]);
    VkResult r = FWD(f, PFN_vkCreateBuffer)(reinterpret_cast<VkDevice>(a[0]), ci, nullptr, reinterpret_cast<VkBuffer*>(a[3]));
    if (r == VK_SUCCESS) {
        std::lock_guard l(g_mu);
        g_bufs[(VkBuffer)ld<uint64_t>(a[3])] = {ci->size, ci->usage, VK_NULL_HANDLE, 0};
    }
    return RES(r);
}
uint64_t sp_vkDestroyBuffer(uint64_t* a, void* f) {
    { std::lock_guard l(g_mu); g_bufs.erase((VkBuffer)a[1]); }
    FWD(f, PFN_vkDestroyBuffer)(reinterpret_cast<VkDevice>(a[0]), (VkBuffer)a[1], nullptr);
    return 0;
}

// El tipo HOST_CACHED con todo lo de `type`, dentro de `bits`; `type` si no hace falta o no lo hay.
uint32_t cached_type(const VkPhysicalDeviceMemoryProperties& p, uint32_t bits, uint32_t type) {
    const VkMemoryPropertyFlags V = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, C = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    const VkMemoryPropertyFlags f = p.memoryTypes[type].propertyFlags;
    if ((f & (V | C)) != V) return type;
    for (uint32_t j = 0; j < p.memoryTypeCount; j++)
        if ((bits >> j & 1) && p.memoryTypes[j].propertyFlags == (f | C)) return j;
    return type;
}
// Requisitos del último buffer consultado en este hilo: el juego asigna justo después (_BufferMemAlloc).
thread_local uint32_t t_req_bits = 0;
thread_local VkBufferUsageFlags t_req_usage = 0;
uint64_t sp_vkGetBufferMemoryRequirements(uint64_t* a, void* f) {
    auto* mr = reinterpret_cast<VkMemoryRequirements*>(a[2]);
    FWD(f, PFN_vkGetBufferMemoryRequirements)(reinterpret_cast<VkDevice>(a[0]), (VkBuffer)a[1], mr);
    std::lock_guard l(g_mu);
    t_req_bits = mr->memoryTypeBits;
    t_req_usage = g_bufs[(VkBuffer)a[1]].usage;
    return 0;
}
// Lo que la CPU lee según PB3_VK_MEMWATCH (menú y partida): los buffers de readback (TRANSFER_DST), STORAGE y
// UNIFORM|STORAGE, y los bloques compartidos de 8 MB, donde van mezclados. Lo que nunca lee: los buffers de
// subida de texturas con asignación propia (TRANSFER_SRC).
bool memory_is_read(uint64_t size) { return size == g::kVkBlock || t_req_usage != VK_BUFFER_USAGE_TRANSFER_SRC_BIT; }
// Con g_mu. Tipo con el que se hace de verdad la asignación.
uint32_t remap_type(uint32_t type, uint64_t size) {
    static const std::string mode = std::getenv("PB3_VK_CACHED") ? std::getenv("PB3_VK_CACHED") : "0";
    if (mode != "all" && !(mode == "read" && memory_is_read(size))) return type;
    uint32_t t = cached_type(g_memprops, t_req_bits, type);
    if (t != type && first_time(fmt("cached %u %u", type, t))) vlog(fmt("PB3_VK_CACHED=%s: las asignaciones de tipo %u van al tipo %u", mode.c_str(), type, t));
    return t;
}
uint64_t sp_vkBindBufferMemory(uint64_t* a, void* f) {   // (device, buffer, memory, offset)
    {
        std::lock_guard l(g_mu);
        auto& b = g_bufs[(VkBuffer)a[1]];
        b.mem = (VkDeviceMemory)a[2], b.off = a[3];
        if (auto it = g_mem_log.find(b.mem); it != g_mem_log.end()) g_mem_rows[it->second].usages.insert(b.usage);
    }
    return RES(FWD(f, PFN_vkBindBufferMemory)(reinterpret_cast<VkDevice>(a[0]), (VkBuffer)a[1], (VkDeviceMemory)a[2], a[3]));
}
// La capa lee el staging del juego después de que este lo desmapee (texturas ASTC, vk_tex.inc): cada asignación se
// mapea entera la primera vez y así se queda hasta vkFreeMemory. vkUnmapMemory del juego no hace nada.
uint64_t sp_vkMapMemory(uint64_t* a, void* f) {   // (device, memory, offset, size, flags, void** pp)
    std::lock_guard l(g_mu);
    auto it = g_mem_log.find((VkDeviceMemory)a[1]);
    if (it == g_mem_log.end()) return RES(VK_ERROR_MEMORY_MAP_FAILED);
    uint8_t*& map = g_mem_rows[it->second].map;
    if (!map) {
        VkResult r = FWD(f, PFN_vkMapMemory)(reinterpret_cast<VkDevice>(a[0]), (VkDeviceMemory)a[1], 0, VK_WHOLE_SIZE, (VkMemoryMapFlags)a[4], reinterpret_cast<void**>(&map));
        if (r != VK_SUCCESS) { map = nullptr; return RES(r); }
    }
    st<uint64_t>(a[5], reinterpret_cast<uint64_t>(map + a[2]));
    return VK_SUCCESS;
}

#if defined(__x86_64__) && defined(__linux__)
}  // namespace
}  // namespace rt::android
#include <execinfo.h>
#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>
namespace rt::android {
namespace {
struct Watch { uint64_t lo, hi; size_t row; };
constexpr int kWatchMax = 512, kHitMax = 200000, kFrames = 10;
Watch g_watch[kWatchMax];
std::atomic<int> g_watch_n{0};
struct Hit { uint64_t addr; bool write; int n; void* pc[kFrames]; };
Hit* g_hits = nullptr;
std::atomic<int> g_hit_n{0};
struct sigaction g_old_segv;

void on_segv(int sig, siginfo_t* si, void* uc) {
    uint64_t ad = reinterpret_cast<uint64_t>(si->si_addr);
    for (int i = 0, n = g_watch_n; i < n; i++) {
        if (ad < g_watch[i].lo || ad >= g_watch[i].hi) continue;
        mprotect(reinterpret_cast<void*>(ad & ~4095ull), 4096, PROT_READ | PROT_WRITE);
        int k = g_hit_n.fetch_add(1);
        if (k >= kHitMax) return;
        Hit& h = g_hits[k];
        h.addr = ad;
        h.write = static_cast<ucontext_t*>(uc)->uc_mcontext.gregs[REG_ERR] & 2;
        void* bt[kFrames + 2];
        int m = backtrace(bt, kFrames + 2) - 2;   // sin on_segv ni el retorno de la señal
        h.n = m < 0 ? 0 : m;
        for (int j = 0; j < h.n; j++) h.pc[j] = bt[j + 2];
        return;
    }
    if (g_old_segv.sa_flags & SA_SIGINFO) g_old_segv.sa_sigaction(sig, si, uc);
    else { signal(sig, SIG_DFL); raise(sig); }
}
void mem_watch_present(double t) {
    static const char* e = std::getenv("PB3_VK_MEMWATCH");
    static double from = e ? std::atof(e) * 1000 : 0;
    static double dur = e && std::strchr(e, ',') ? std::atof(std::strchr(e, ',') + 1) * 1000 : 5000;
    static bool armed = false, done = false;
    if (!e || done || t < from) return;
    std::lock_guard l(g_mu);
    if (t > from + dur) {
        for (int i = 0; i < g_watch_n; i++) mprotect(reinterpret_cast<void*>(g_watch[i].lo), g_watch[i].hi - g_watch[i].lo, PROT_READ | PROT_WRITE);
        done = true;
        return;
    }
    if (!armed) {
        armed = true;
        void* warm[4];
        backtrace(warm, 4);   // carga libgcc fuera de la señal
        g_hits = static_cast<Hit*>(mmap(nullptr, sizeof(Hit) * kHitMax, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        struct sigaction sa{};
        sa.sa_sigaction = on_segv;
        sa.sa_flags = SA_SIGINFO | SA_NODEFER;
        sigaction(SIGSEGV, &sa, &g_old_segv);
        int n = 0;
        for (auto& [mem, row] : g_mem_log) {   // las mapeadas al empezar
            auto& r = g_mem_rows[row];
            if (r.map && n < kWatchMax) g_watch[n++] = {reinterpret_cast<uint64_t>(r.map), reinterpret_cast<uint64_t>(r.map) + ((r.size + 4095) & ~4095ull), row};
        }
        g_watch_n = n;
    }
    for (int i = 0; i < g_watch_n; i++)   // lo liberado mientras tanto ya no se vigila
        if (g_mem_log.count(g_mem_rows[g_watch[i].row].mem)) mprotect(reinterpret_cast<void*>(g_watch[i].lo), g_watch[i].hi - g_watch[i].lo, PROT_NONE);
        else g_watch[i].lo = g_watch[i].hi = 0;
}
// Antes de desmapear: los permisos, como estaban.
void mem_watch_forget(uint8_t* p) {
    for (int i = 0; i < g_watch_n; i++)
        if (p && g_watch[i].lo == reinterpret_cast<uint64_t>(p)) {
            mprotect(p, g_watch[i].hi - g_watch[i].lo, PROT_READ | PROT_WRITE);
            g_watch[i].lo = g_watch[i].hi = 0;
        }
}
#else
void mem_watch_present(double) {}
void mem_watch_forget(uint8_t*) {}
#endif

uint64_t sp_vkUnmapMemory(uint64_t*, void*) { return 0; }

void mem_report() {   // con g_mu
    std::ofstream o(g_out + "/memoria_vk.tsv");
    o << "# ms\ttipo\tflags\tKB\tmapeada\tviva\tusos de sus buffers\n";
    for (size_t i = 0; i < g_mem_rows.size(); i++) {
        auto& r = g_mem_rows[i];
        std::string u;
        for (auto x : r.usages) u += (u.empty() ? "" : " ; ") + string_VkBufferUsageFlags(x);
        auto it = g_mem_log.find(r.mem);
        o << fmt("%.0f\t%u\t%s\t%llu\t%s\t%s\t", r.ms, r.type, string_VkMemoryPropertyFlags(g_memprops.memoryTypes[r.type].propertyFlags).c_str(),
                 (unsigned long long)(r.size >> 10), r.map ? "sí" : "no", it != g_mem_log.end() && it->second == i ? "sí" : "no") << u << "\n";
    }
#if defined(__x86_64__) && defined(__linux__)
    if (!g_hits) return;
    std::ofstream h(g_out + "/lecturas_cpu.tsv");
    std::ifstream maps("/proc/self/maps");
    for (std::string s; std::getline(maps, s);) if (s.find("r-xp") != std::string::npos) h << "# " << s << "\n";
    h << "# R|W\ttipo\tuso del buffer\ttamaño del buffer\tpila (dirección del anfitrión)\n";
    for (int k = 0, n = std::min<int>(g_hit_n, kHitMax); k < n; k++) {
        const Hit& x = g_hits[k];
        size_t row = ~size_t{0};
        for (size_t i = 0; i < g_mem_rows.size(); i++)
            if (g_mem_rows[i].map && x.addr >= (uint64_t)g_mem_rows[i].map && x.addr < (uint64_t)g_mem_rows[i].map + g_mem_rows[i].size) row = i;
        std::string use = "?\t0";
        if (row != ~size_t{0})
            for (auto& [b, bi] : g_bufs) {
                uint64_t lo = (uint64_t)g_mem_rows[row].map + bi.off;
                if (bi.mem == g_mem_rows[row].mem && x.addr >= lo && x.addr < lo + bi.size) use = string_VkBufferUsageFlags(bi.usage) + "\t" + std::to_string(bi.size);
            }
        h << (x.write ? "W" : "R") << "\t" << (row == ~size_t{0} ? -1 : (int)g_mem_rows[row].type) << "\t" << use << "\t";
        for (int j = 0; j < x.n; j++) h << (j ? " " : "") << x.pc[j];
        h << "\n";
    }
#endif
}

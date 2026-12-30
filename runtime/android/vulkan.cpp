// vulkan.cpp — capa Vulkan (M4, tarea 2). Compartida PC/teléfono.
//
// El juego importa 93 funciones vk* y pide algunas más con dlsym/vkGet*ProcAddr. Cada una es un
// shim "void(Ctx*)" de una tabla (VK_LIST): lee los argumentos del ABI AArch64 (x0..x7 y 4
// palabras de la pila, para vkCmdPipelineBarrier, que tiene 10) y llama a la función REAL de
// libvulkan (la del PC o la del teléfono) con esos mismos valores. Se puede pasar todo tal cual:
//   * las estructuras Vulkan tienen el mismo diseño en arm64 y x86-64 (LP64);
//   * los handles dispatchables son punteros del anfitrión y el juego solo los guarda;
//   * vkMapMemory devuelve un puntero del anfitrión, que el juego usa directamente (memoria
//     del invitado = memoria del anfitrión).
// Ninguna función de la tabla recibe float/double por valor; si el juego pidiera una que no está
// en la tabla, vkGet*ProcAddr devuelve NULL y queda registrado.
//
// Algunas funciones tienen un tratamiento especial (sp_*): cambiar la superficie de Android por
// la de SDL, reescribir lo que el PC no admite (extensión, transformación, compositeAlpha,
// presentMode), registrar las consultas del juego y sus decisiones, capas de validación, tiempos
// de frame y capturas en vkQueuePresentKHR.
//
// Modo M3 (PB3_VK_HOST=fichero): vkEnumerateInstance* responde con los datos del fichero (más
// VK_KHR_android_surface) sin cargar libvulkan, como en M3.
// PB3_STOP=nombre: se para en esa función (vkCreateInstance por defecto, como en M3; el oráculo de
// M4 usa vkCreateDevice; pb3_m4 la deja vacía).
#include <dlfcn.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>   // también en el PC: el juego usa sus estructuras
#include <vulkan/vk_enum_string_helper.h>
#include <vulkan/utility/vk_format_utils.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "android.hpp"
#include "frame_limit.hpp"
#include "gpu_limit.hpp"
#include "guest_watch.hpp"
#include "target.hpp"
#include "vk_fields.inc"

namespace rt::android {

namespace {

// ---------------------------------------------------------------- estado
void (*g_stop)(const std::string&, const std::string&) = nullptr;
const VkPlatform* g_plat = nullptr;
bool g_scale_surface_maintenance = false;
bool g_scale_present_fences = false;
bool g_query_device_uuid = false;
void* g_lib = nullptr;
PFN_vkGetInstanceProcAddr g_gipa = nullptr;
PFN_vkGetDeviceProcAddr g_gdpa = nullptr;
VkInstance g_inst = VK_NULL_HANDLE;
VkSurfaceKHR g_selection_surface = VK_NULL_HANDLE;
VkPhysicalDevice g_phys = VK_NULL_HANDLE;
VkDevice g_dev = VK_NULL_HANDLE;
std::string g_out;

bool fake_mode() { static bool f = std::getenv("PB3_VK_HOST") != nullptr; return f; }
const std::string& stop_name() {
    static std::string s = [] { const char* e = std::getenv("PB3_STOP"); return std::string(e ? (*e ? e : "-") : "vkCreateInstance"); }();
    return s;
}
bool env_on(const char* k) { const char* v = std::getenv(k); return v && *v && std::strcmp(v, "0") != 0; }
bool rewrite() { return g_plat && g_plat->rewrite_surface; }
#ifdef _WIN32
bool window_minimized() { return g_plat && g_plat->window_minimized && g_plat->window_minimized(); }
#endif
bool may_scale_swapchain() { return g_plat && g_plat->may_scale_swapchain && g_plat->window_size && g_plat->render_target; }
std::atomic<int> g_render_request{-1};   // del menú al hilo de render; ocupada hasta completar el cambio
std::atomic<bool> g_use_configured_render{true};
bool g_render_recreating = false;
VkSwapchainKHR g_render_ready = VK_NULL_HANDLE;
const char* g_render_failure = nullptr;
bool select_physical_device() { return g_plat && !g_plat->device_selector.empty(); }

// ---------------------------------------------------------------- texturas ASTC (M6; el resto, en vk_tex.inc)
// PB3_TEXTURAS: "bc7" o "rgba8" (las convierte la capa; el driver no sabe nada de ASTC) o "astc_emulado" (RADV con
// vk_require_astc, M2-M5). Sin la variable, ASTC va al driver tal cual: el teléfono lo tiene en hardware.
enum TexMode { TEX_DRIVER, TEX_BC7, TEX_RGBA8 };
constexpr const char* kTextureExtensions[]{
    VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, VK_KHR_STORAGE_BUFFER_STORAGE_CLASS_EXTENSION_NAME,
};
TexMode tex_mode() {
    static TexMode m = [] {
        const char* e = std::getenv("PB3_TEXTURAS");
        return !e ? TEX_DRIVER : !std::strcmp(e, "bc7") ? TEX_BC7 : !std::strcmp(e, "rgba8") ? TEX_RGBA8 : TEX_DRIVER;
    }();
    return m;
}
struct AstcFmt { int bw = 0, bh = 0; bool srgb = false; };   // bw 0: no es ASTC LDR
AstcFmt astc_fmt(VkFormat f) {
    static const uint8_t k[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6}, {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};
    int i = (int)f - VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    if (i < 0 || i >= 28) return {};
    return {k[i / 2][0], k[i / 2][1], (i & 1) != 0};
}
// El formato con el que se crea de verdad una imagen que el juego pide en f.
VkFormat tex_real(VkFormat f) {
    AstcFmt a = astc_fmt(f);
    if (tex_mode() == TEX_DRIVER || !a.bw) return f;
    return tex_mode() == TEX_BC7 ? (a.srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK) : (a.srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM);
}

// ---------------------------------------------------------------- registro (OUT/vulkan.txt)
std::mutex g_log_mu;
FILE* g_log = nullptr;
void vlog(const std::string& s) {
    std::lock_guard<std::mutex> l(g_log_mu);
    if (!g_log) return;
    std::fputs(s.c_str(), g_log);
    if (s.empty() || s.back() != '\n') std::fputc('\n', g_log);
    std::fflush(g_log);
}
std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}
// true solo la primera vez que aparece la clave (para registrar cada consulta una vez).
std::set<std::string> g_once;
bool first_time(const std::string& key) {
    std::lock_guard<std::mutex> l(g_log_mu);
    return g_once.insert(key).second;
}
#include "vk_watch.inc"

// ---------------------------------------------------------------- datos de M3 (PB3_VK_HOST)
struct HostVk { uint32_t version = (1u << 22) | (3u << 12); std::vector<std::pair<std::string, uint32_t>> ext, layers; };
const HostVk& host_vk() {
    static HostVk h;
    static std::once_flag once;
    std::call_once(once, [] {
        // Formato: "version M.m.p" / "ext NOMBRE REV" / "layer NOMBRE SPECVERSION"
        std::ifstream in(std::getenv("PB3_VK_HOST"));
        std::string kind, name;
        while (in >> kind) {
            if (kind == "version") {
                unsigned M, m, p;
                char d;
                in >> M >> d >> m >> d >> p;
                h.version = (M << 22) | (m << 12) | p;
            } else {
                uint32_t v;
                in >> name >> v;
                (kind == "ext" ? h.ext : h.layers).push_back({name, v});
            }
        }
        h.ext.push_back({"VK_KHR_android_surface", 6});
        log("Vulkan falso: " + std::to_string(h.ext.size()) + " extensiones de instancia (con VK_KHR_android_surface falso), " +
            std::to_string(h.layers.size()) + " capas");
    });
    return h;
}

// Patrón count/array de Vulkan: VK_INCOMPLETE si no caben.
template <class T> VkResult give(uint64_t pcount, uint64_t parr, const std::vector<T>& v) {
    if (!parr) { st<uint32_t>(pcount, (uint32_t)v.size()); return VK_SUCCESS; }
    uint32_t k = (uint32_t)std::min<size_t>(ld<uint32_t>(pcount), v.size());
    std::memcpy(reinterpret_cast<void*>(parr), v.data(), k * sizeof(T));
    st<uint32_t>(pcount, k);
    return k < v.size() ? VK_INCOMPLETE : VK_SUCCESS;
}
VkExtensionProperties ext_prop(const std::string& n, uint32_t v) {
    VkExtensionProperties p{};
    std::strncpy(p.extensionName, n.c_str(), sizeof p.extensionName - 1);
    p.specVersion = v;
    return p;
}

// ---------------------------------------------------------------- volcados
std::string ver(uint32_t v) { return fmt("%u:%u.%u.%u (0x%x)", v >> 29, (v >> 22) & 0x7f, (v >> 12) & 0x3ff, v & 0xfff, v); }
std::string strs(uint32_t n, const char* const* arr) {
    std::string s;
    for (uint32_t i = 0; i < n; i++) s += "\n    - " + std::string(arr[i]);
    return s;
}
std::string hexbytes(const void* p, int n) {
    std::string s;
    for (int i = 0; i < n; i++) { s += fmt("%02x", static_cast<const uint8_t*>(p)[i]); if (i % 8 == 7 && i + 1 < n) s += ' '; }
    return s;
}
std::string pnext_chain(const void* p) {
    std::string s;
    int k = 0;
    for (auto* b = static_cast<const VkBaseInStructure*>(p); b && k < 16; b = b->pNext, k++)
        s += fmt("\n    - sType %u %s: ", (unsigned)b->sType, string_VkStructureType(b->sType)) + hexbytes(b, 48);
    return k ? s : " NULL";
}
// Estructuras de Android en una cadena pNext (VK_ANDROID_*, ANDROID_native_buffer): RADV no las
// conoce. Se registran y se quitan (desenganchándolas de la cadena del juego).
bool android_stype(VkStructureType t) { return (t >= 1000129000 && t < 1000130000) || (t >= 1000010000 && t < 1000011000); }
void strip_android(const char* fn, const void* head) {
    auto* prev = static_cast<VkBaseOutStructure*>(const_cast<void*>(head));
    for (VkBaseOutStructure* p = prev->pNext; p; p = p->pNext) {
        bool first = first_time(std::string("pnext ") + fn + " " + std::to_string(p->sType));
        if (first) vlog(fmt("pNext en %s: %s%s", fn, string_VkStructureType(p->sType), android_stype(p->sType) ? " (Android: se quita)" : ""));
        if (android_stype(p->sType)) prev->pNext = p->pNext;
        else prev = p;
    }
}

thread_local uint64_t t_alloc_orig = 0;   // pAllocator que pasó el juego (el shim lo pone a NULL)

// ---------------------------------------------------------------- tabla de funciones
using Special = uint64_t (*)(uint64_t* a, void* real);
using F12 = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                         uint64_t, uint64_t);
struct Entry {
    const char* name;
    int alloc;      // índice del argumento pAllocator (-1: no tiene)
    bool result;    // devuelve VkResult (se registran los errores)
    Special sp;
    std::atomic<void*> real{nullptr};
    std::atomic<uint64_t> calls{0};
};
extern Entry g_e[];
int find_entry(const std::string& n);

// Resuelve la función real: con dispositivo, vkGetDeviceProcAddr (sin el trampolín del cargador);
// si no (o si es de instancia), vkGetInstanceProcAddr (las globales con instancia NULL).
void* resolve(const char* n) {
    if (!g_gipa) return nullptr;
    void* f = nullptr;
    if (g_dev && g_gdpa) f = reinterpret_cast<void*>(g_gdpa(g_dev, n));
    if (!f) f = reinterpret_cast<void*>(g_gipa(g_inst, n));
    return f;
}
void* real_of(Entry& e) {
    void* f = e.real.load(std::memory_order_relaxed);
    if (!f && (f = resolve(e.name))) e.real.store(f, std::memory_order_relaxed);
    return f;
}
template <class PFN> PFN R(const char* n) { return reinterpret_cast<PFN>(real_of(g_e[find_entry(n)])); }
// Funciones que usa solo la capa (capturas, presupuesto de memoria), fuera de la tabla del juego.
template <class PFN> PFN D(const char* n) { return reinterpret_cast<PFN>(resolve(n)); }
template <class PFN> PFN instance_proc(const char* n) { return reinterpret_cast<PFN>(g_gipa(g_inst, n)); }

std::atomic<int> g_errors{0};
#ifdef _WIN32
std::atomic<bool> g_rest{false};   // el último present descartó su cuadro: descansar antes del siguiente
void limit_frame();
#endif
template <int I> void sh(Ctx* c) {
    Entry& e = g_e[I];
#ifdef _WIN32
    static const bool uses_queue = [](std::string_view name) {
        return name.starts_with("vkQueue") || name == "vkDeviceWaitIdle" || name == "vkAcquireNextImageKHR" ||
               name == "vkCreateSwapchainKHR" || name == "vkDestroySwapchainKHR";
    }(e.name);
    static const bool acquires = std::string_view(e.name) == "vkAcquireNextImageKHR";
    // Las dos esperas, antes de g_sw_mu: si no, los vkQueueSubmit de otros hilos esperarían también.
    if (acquires) {
        if (g_rest.exchange(false)) {   // sin presentar nada frena: no girar a miles de cuadros por segundo
            WatchHost watch("descanso tras descartar un cuadro (g_rest)");
            sleep_ns(16'000'000);
        }
        limit_frame();
    }
    CallScope scope(e.name);
    std::unique_lock queue_lock(g_sw_mu, std::defer_lock);
    if (uses_queue) queue_lock.lock();
#else
    CallScope scope(e.name);
#endif
    e.calls.fetch_add(1, std::memory_order_relaxed);
    uint64_t a[12];
    for (int i = 0; i < 8; i++) a[i] = c->x[i];
    for (int i = 0; i < 4; i++) a[8 + i] = ld<uint64_t>(c->sp + 8 * i);
    t_alloc_orig = e.alloc >= 0 ? a[e.alloc] : 0;
    if (t_alloc_orig) {
        // shortcut: los allocators del juego se ignoran (habría que llamarlos con rt::call); hoy no pasa ninguno
        if (first_time(std::string("alloc ") + e.name)) vlog(fmt("AVISO: %s con pAllocator≠NULL: se ignora", e.name));
        a[e.alloc] = 0;
    }
    void* f = real_of(e);
    uint64_t r;
    if (e.sp) r = e.sp(a, f);
    else if (!f) {
        if (first_time(std::string("sin real ") + e.name)) { log(std::string("Vulkan: ") + e.name + " no existe en el driver"); vlog(fmt("ERROR: %s no existe en el driver", e.name)); }
        r = (uint64_t)(int64_t)VK_ERROR_EXTENSION_NOT_PRESENT;
    } else r = reinterpret_cast<F12>(f)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
    if (e.result) note_result(e.name, (VkResult)(int32_t)r);
    if (e.result && (int32_t)r < 0 && g_errors.fetch_add(1) < 50) {
        log(fmt("Vulkan: %s = %s", e.name, string_VkResult((VkResult)(int32_t)r)));
        vlog(fmt("ERROR: %s = %s", e.name, string_VkResult((VkResult)(int32_t)r)));
    }
    ret(c, r);
}
#define FWD(f, T) reinterpret_cast<T>(f)
#define RES(x) ((uint64_t)(int64_t)(x))

// ---------------------------------------------------------------- consultas del dispositivo
std::string limits_str(const VkPhysicalDeviceLimits& l) {
    std::string s;
    auto put = [&](const std::string& n, auto v) {
        using V = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<V, float>) s += fmt("    %s = %g\n", n.c_str(), (double)v);
        else if constexpr (std::is_signed_v<V>) s += fmt("    %s = %lld\n", n.c_str(), (long long)v);
        else s += fmt("    %s = %llu\n", n.c_str(), (unsigned long long)v);
    };
#define L(t, n, k)                                                                                  \
    for (int i = 0; i < k; i++) put(k == 1 ? std::string(#n) : std::string(#n) + "[" + std::to_string(i) + "]", \
                                    reinterpret_cast<const t*>(&l.n)[i]);
    VK_LIMITS(L)
#undef L
    return s;
}
std::string features_str(const VkPhysicalDeviceFeatures& f) {
    std::string on, off;
#define F(n) (f.n ? on : off) += std::string(" ") + #n;
    VK_FEATURES(F)
#undef F
    return "  sí:" + on + "\n  no:" + off + "\n";
}

uint64_t sp_vkEnumerateInstanceVersion(uint64_t* a, void* f) {
    if (fake_mode() || !f) { st<uint32_t>(a[0], fake_mode() ? host_vk().version : VK_API_VERSION_1_0); return VK_SUCCESS; }
    VkResult r = FWD(f, PFN_vkEnumerateInstanceVersion)(reinterpret_cast<uint32_t*>(a[0]));
    vlog("vkEnumerateInstanceVersion = " + ver(ld<uint32_t>(a[0])));
    return RES(r);
}
std::vector<VkExtensionProperties> real_instance_exts() {
    std::vector<VkExtensionProperties> v;
    auto f = R<PFN_vkEnumerateInstanceExtensionProperties>("vkEnumerateInstanceExtensionProperties");
    uint32_t n = 0;
    if (!f || f(nullptr, &n, nullptr) != VK_SUCCESS) return v;
    v.resize(n);
    f(nullptr, &n, v.data());
    v.resize(n);
    return v;
}
bool has_ext(const std::vector<VkExtensionProperties>& v, const char* n) {
    return std::any_of(v.begin(), v.end(), [&](auto& e) { return std::strcmp(e.extensionName, n) == 0; });
}

#include "vk_gpu.inc"
uint64_t sp_vkEnumerateInstanceExtensionProperties(uint64_t* a, void* f) {
    std::vector<VkExtensionProperties> v;
    if (fake_mode()) {
        if (a[0]) { st<uint32_t>(a[1], 0); return VK_SUCCESS; }   // extensiones de una capa: ninguna
        for (auto& [n, r] : host_vk().ext) v.push_back(ext_prop(n, r));
        return RES(give(a[1], a[2], v));
    }
    if (a[0])
        return RES(FWD(f, PFN_vkEnumerateInstanceExtensionProperties)(reinterpret_cast<const char*>(a[0]), reinterpret_cast<uint32_t*>(a[1]),
                                                                       reinterpret_cast<VkExtensionProperties*>(a[2])));
    v = real_instance_exts();
    // En el PC no hay VK_KHR_android_surface: se anuncia (vkCreateInstance la cambia por las de SDL).
    if (rewrite() && !has_ext(v, "VK_KHR_android_surface")) v.push_back(ext_prop("VK_KHR_android_surface", 6));
    if (a[2] && first_time("instexts")) {
        std::string s = fmt("vkEnumerateInstanceExtensionProperties: %zu", v.size());
        for (auto& e : v) s += std::string("\n  ") + e.extensionName;
        vlog(s);
    }
    return RES(give(a[1], a[2], v));
}
uint64_t sp_vkEnumerateInstanceLayerProperties(uint64_t* a, void* f) {
    std::vector<VkLayerProperties> v;
    if (fake_mode() || !f) {
        if (fake_mode())
            for (auto& [n, sv] : host_vk().layers) {
                VkLayerProperties p{};
                std::strncpy(p.layerName, n.c_str(), sizeof p.layerName - 1);
                p.specVersion = sv;
                p.implementationVersion = 1;
                v.push_back(p);
            }
        return RES(give(a[0], a[1], v));
    }
    return RES(FWD(f, PFN_vkEnumerateInstanceLayerProperties)(reinterpret_cast<uint32_t*>(a[0]), reinterpret_cast<VkLayerProperties*>(a[1])));
}

// ---------------------------------------------------------------- validación (PB3_VK_VALIDATION, PB3_VK_SYNC)
std::mutex g_val_mu;
std::map<std::string, int> g_val_count;   // "severidad id" -> veces
FILE* g_val = nullptr;
VKAPI_ATTR VkBool32 VKAPI_CALL val_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT,
                                      const VkDebugUtilsMessengerCallbackDataEXT* d, void*) {
    const char* s = sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "ERROR" : sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT ? "AVISO" : "info";
    std::string id = d->pMessageIdName ? d->pMessageIdName : "?";
    double t = since_oncreate_ms();
    // Los de sincronización, por comandos: todos comparten id y uno de vk_tex.inc se confundiría con los del juego.
    if (id.rfind("SYNC-", 0) == 0 && d->pMessage) {
        std::string_view m = d->pMessage;
        for (size_t i = 0; (i = m.find("vkCmd", i)) != m.npos;) {
            size_t e = i;
            while (e < m.size() && std::isalnum((unsigned char)m[e])) e++;
            id += " " + std::string(m.substr(i, e - i));
            i = e;
        }
    }
    std::lock_guard<std::mutex> l(g_val_mu);
    int n = ++g_val_count[std::string(s) + " " + id];
    if (n <= 10 && g_val) { std::fprintf(g_val, "[%s] %s (t=%.0f ms, vez %d)\n%s\n\n", s, id.c_str(), t, n, d->pMessage ? d->pMessage : ""); std::fflush(g_val); }
    if (n == 1) std::fprintf(stderr, "[validación] %s %s\n", s, id.c_str());
    return VK_FALSE;
}
VkDebugUtilsMessengerCreateInfoEXT messenger_info() {
    VkDebugUtilsMessengerCreateInfoEXT m{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    m.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    m.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                    VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    m.pfnUserCallback = val_cb;
    return m;
}

// ---------------------------------------------------------------- instancia
uint64_t sp_vkCreateInstance(uint64_t* a, void* f) {
    auto* gci = reinterpret_cast<const VkInstanceCreateInfo*>(a[0]);
    std::ostringstream o;
    o << "VkInstanceCreateInfo:\n";
    o << "  sType: " << gci->sType << " " << string_VkStructureType(gci->sType) << "\n";
    o << "  flags: 0x" << std::hex << gci->flags << std::dec << "\n";
    if (auto* ai = gci->pApplicationInfo) {
        o << "  pApplicationInfo:\n";
        o << "    sType: " << ai->sType << " " << string_VkStructureType(ai->sType) << ", pNext: " << (ai->pNext ? "≠NULL" : "NULL") << "\n";
        o << "    pApplicationName: \"" << (ai->pApplicationName ? ai->pApplicationName : "") << "\"\n";
        o << "    applicationVersion: " << ai->applicationVersion << "\n";
        o << "    pEngineName: \"" << (ai->pEngineName ? ai->pEngineName : "") << "\"\n";
        o << "    engineVersion: " << ai->engineVersion << "\n";
        o << "    apiVersion: " << ver(ai->apiVersion) << "\n";
    } else {
        o << "  pApplicationInfo: NULL\n";
    }
    o << "  enabledLayerCount: " << gci->enabledLayerCount << strs(gci->enabledLayerCount, gci->ppEnabledLayerNames) << "\n";
    o << "  enabledExtensionCount: " << gci->enabledExtensionCount << strs(gci->enabledExtensionCount, gci->ppEnabledExtensionNames) << "\n";
    o << "  pNext:" << pnext_chain(gci->pNext) << "\n";
    o << "  pAllocator: " << (t_alloc_orig ? "≠NULL" : "NULL") << "\n";
    std::string dump = o.str();
    vlog(dump);
    if (stop_name() == "vkCreateInstance") {
        std::fprintf(stderr, "%s", dump.c_str());
        trace_note("vkCreateInstance: parada (volcado en vkCreateInstance.txt)");
        log("llegó a vkCreateInstance");
        if (g_stop) g_stop("vkCreateInstance", dump);
        return RES(VK_ERROR_INITIALIZATION_FAILED);
    }
    if (!f) return RES(VK_ERROR_INITIALIZATION_FAILED);

    // Lo que recibe el driver: las extensiones de superficie de la plataforma (SDL) en lugar de
    // VK_KHR_android_surface, get_physical_device_properties2 para leer el presupuesto de memoria,
    // y las capas de validación si se piden.
    VkInstanceCreateInfo ci = *gci;
    auto avail = real_instance_exts();
    std::vector<std::string> ext(gci->ppEnabledExtensionNames, gci->ppEnabledExtensionNames + gci->enabledExtensionCount);
    std::vector<std::string> lay(gci->ppEnabledLayerNames, gci->ppEnabledLayerNames + gci->enabledLayerCount);
    auto add = [&](const std::string& n) { if (std::find(ext.begin(), ext.end(), n) == ext.end()) ext.push_back(n); };
    if (g_plat && !g_plat->instance_extensions.empty()) {
        ext.erase(std::remove(ext.begin(), ext.end(), "VK_KHR_android_surface"), ext.end());
        for (auto& e : g_plat->instance_extensions) add(e);
    }
    if (has_ext(avail, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME)) {
        add(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
        if (select_physical_device() && has_ext(avail, VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME)) {
            add(VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME);
            g_query_device_uuid = true;
        }
    }
#ifndef _WIN32
    if (may_scale_swapchain() && has_ext(avail, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME) &&
        has_ext(avail, VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME)) {
        add(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
        add(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
        g_scale_surface_maintenance = true;
    }
#endif
    bool val = env_on("PB3_VK_VALIDATION"), sync = val && env_on("PB3_VK_SYNC");
    VkDebugUtilsMessengerCreateInfoEXT mi = messenger_info();
    VkValidationFeatureEnableEXT feat[] = {VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};
    VkValidationFeaturesEXT vf{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
    if (val) {
        lay.push_back("VK_LAYER_KHRONOS_validation");
        setenv("VK_LAYER_DUPLICATE_MESSAGE_LIMIT", "1000000", 0);   // la capa calla a los 10 de cada id: aquí se cuentan todos
        add("VK_EXT_debug_utils");
        if (sync) { vf.enabledValidationFeatureCount = 1; vf.pEnabledValidationFeatures = feat; vf.pNext = ci.pNext; mi.pNext = &vf; }
        else mi.pNext = ci.pNext;
        ci.pNext = &mi;
        g_val = std::fopen((g_out + "/validacion.txt").c_str(), "w");
    }
    strip_android("vkCreateInstance", &ci);
    std::vector<const char*> pe, pl;
    for (auto& e : ext) pe.push_back(e.c_str());
    for (auto& l : lay) pl.push_back(l.c_str());
    ci.enabledExtensionCount = (uint32_t)pe.size();
    ci.ppEnabledExtensionNames = pe.data();
    ci.enabledLayerCount = (uint32_t)pl.size();
    ci.ppEnabledLayerNames = pl.data();
    VkResult r = FWD(f, PFN_vkCreateInstance)(&ci, nullptr, reinterpret_cast<VkInstance*>(a[2]));
    std::string s = "vkCreateInstance real: capas [";
    for (auto& l : lay) s += " " + l;
    s += " ], extensiones [";
    for (auto& e : ext) s += " " + e;
    s += std::string(" ] = ") + string_VkResult(r) + (sync ? " (con validación de sincronización)" : "");
    vlog(s);
    if (r == VK_SUCCESS) {
        g_inst = *reinterpret_cast<VkInstance*>(a[2]);
        g_gpu_selection.reset();
        g_selection_surface = VK_NULL_HANDLE;
        g_gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(g_gipa(g_inst, "vkGetDeviceProcAddr"));
        if (val) {
            auto cm = D<PFN_vkCreateDebugUtilsMessengerEXT>("vkCreateDebugUtilsMessengerEXT");
            VkDebugUtilsMessengerEXT m;
            VkDebugUtilsMessengerCreateInfoEXT mi2 = messenger_info();
            if (cm) cm(g_inst, &mi2, nullptr, &m);
        }
    }
    return RES(r);
}

// vkGetInstanceProcAddr / vkGetDeviceProcAddr: una ranura de shim de la tabla si el driver tiene la
// función; NULL si no la tiene (VK_GOOGLE_display_timing en RADV) o si no está en la tabla.
uint64_t proc_addr(const char* who, uint64_t handle_arg, const std::string& n, bool device);
uint64_t sp_vkGetInstanceProcAddr(uint64_t* a, void*) { return proc_addr("vkGetInstanceProcAddr", a[0], cstr(a[1]), false); }
uint64_t sp_vkGetDeviceProcAddr(uint64_t* a, void*) { return proc_addr("vkGetDeviceProcAddr", a[0], cstr(a[1]), true); }

[[noreturn]] void fail_gpu_start(const char* operation, VkResult result) {
    // La actividad espera al dispositivo indefinidamente si el arranque de Vulkan falla.
    log(fmt("Vulkan: %s = %s", operation, string_VkResult(result)));
    std::fflush(nullptr);
    std::_Exit(EXIT_FAILURE);
}

uint64_t sp_vkEnumeratePhysicalDevices(uint64_t* a, void* f) {
    if (select_physical_device()) {
        if (!g_gpu_selection)
            g_gpu_selection = choose_gpu(reinterpret_cast<VkInstance>(a[0]), FWD(f, PFN_vkEnumeratePhysicalDevices));
        const auto& gpu = *g_gpu_selection;
        if (gpu.result != VK_SUCCESS) fail_gpu_start("vkEnumeratePhysicalDevices", gpu.result);
        return RES(give(a[1], a[2], gpu.devices));
    }
    VkResult r = FWD(f, PFN_vkEnumeratePhysicalDevices)(reinterpret_cast<VkInstance>(a[0]), reinterpret_cast<uint32_t*>(a[1]),
                                                       reinterpret_cast<VkPhysicalDevice*>(a[2]));
    if (a[2] && r >= 0) {
        std::string s = fmt("vkEnumeratePhysicalDevices: %u", ld<uint32_t>(a[1]));
        auto gp = D<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties");
        for (uint32_t i = 0; i < ld<uint32_t>(a[1]) && gp; i++) {
            VkPhysicalDeviceProperties p;
            gp(reinterpret_cast<VkPhysicalDevice*>(a[2])[i], &p);
            s += fmt("\n  [%u] %s (%s)", i, p.deviceName, string_VkPhysicalDeviceType(p.deviceType));
        }
        vlog(s);
    }
    return RES(r);
}
uint64_t sp_vkGetPhysicalDeviceProperties(uint64_t* a, void* f) {
    FWD(f, PFN_vkGetPhysicalDeviceProperties)(reinterpret_cast<VkPhysicalDevice>(a[0]), reinterpret_cast<VkPhysicalDeviceProperties*>(a[1]));
    if (first_time(fmt("props %llx", (unsigned long long)a[0]))) {
        auto* p = reinterpret_cast<const VkPhysicalDeviceProperties*>(a[1]);
        vlog(fmt("vkGetPhysicalDeviceProperties:\n  deviceName = %s\n  apiVersion = %s\n  driverVersion = 0x%x\n  vendorID = 0x%x\n  deviceID = 0x%x\n  deviceType = %s\n  limits:\n",
                 p->deviceName, ver(p->apiVersion).c_str(), p->driverVersion, p->vendorID, p->deviceID, string_VkPhysicalDeviceType(p->deviceType)) +
             limits_str(p->limits));
    }
    return 0;
}
uint64_t sp_vkGetPhysicalDeviceFeatures(uint64_t* a, void* f) {
    FWD(f, PFN_vkGetPhysicalDeviceFeatures)(reinterpret_cast<VkPhysicalDevice>(a[0]), reinterpret_cast<VkPhysicalDeviceFeatures*>(a[1]));
    if (tex_mode() != TEX_DRIVER) reinterpret_cast<VkPhysicalDeviceFeatures*>(a[1])->textureCompressionASTC_LDR = VK_TRUE;   // la pone la capa
    if (first_time(fmt("feat %llx", (unsigned long long)a[0])))
        vlog("vkGetPhysicalDeviceFeatures:\n" + features_str(*reinterpret_cast<const VkPhysicalDeviceFeatures*>(a[1])));
    return 0;
}
std::string mem_props_str(const VkPhysicalDeviceMemoryProperties& m) {
    std::string s;
    for (uint32_t i = 0; i < m.memoryHeapCount; i++)
        s += fmt("  heap %u: %llu MB %s\n", i, (unsigned long long)(m.memoryHeaps[i].size >> 20), string_VkMemoryHeapFlags(m.memoryHeaps[i].flags).c_str());
    for (uint32_t i = 0; i < m.memoryTypeCount; i++)
        s += fmt("  tipo %u: heap %u %s\n", i, m.memoryTypes[i].heapIndex, string_VkMemoryPropertyFlags(m.memoryTypes[i].propertyFlags).c_str());
    return s;
}
VkPhysicalDeviceMemoryProperties g_memprops{};
uint64_t sp_vkGetPhysicalDeviceMemoryProperties(uint64_t* a, void* f) {
    FWD(f, PFN_vkGetPhysicalDeviceMemoryProperties)(reinterpret_cast<VkPhysicalDevice>(a[0]), reinterpret_cast<VkPhysicalDeviceMemoryProperties*>(a[1]));
    g_memprops = *reinterpret_cast<const VkPhysicalDeviceMemoryProperties*>(a[1]);
    if (first_time(fmt("mem %llx", (unsigned long long)a[0]))) vlog("vkGetPhysicalDeviceMemoryProperties:\n" + mem_props_str(g_memprops));
    return 0;
}
uint64_t sp_vkGetPhysicalDeviceQueueFamilyProperties(uint64_t* a, void* f) {
    FWD(f, PFN_vkGetPhysicalDeviceQueueFamilyProperties)(reinterpret_cast<VkPhysicalDevice>(a[0]), reinterpret_cast<uint32_t*>(a[1]),
                                                        reinterpret_cast<VkQueueFamilyProperties*>(a[2]));
    if (a[2] && first_time(fmt("qf %llx", (unsigned long long)a[0]))) {
        std::string s = fmt("vkGetPhysicalDeviceQueueFamilyProperties: %u", ld<uint32_t>(a[1]));
        for (uint32_t i = 0; i < ld<uint32_t>(a[1]); i++) {
            auto& q = reinterpret_cast<const VkQueueFamilyProperties*>(a[2])[i];
            s += fmt("\n  familia %u: %u colas, %s, timestampValidBits %u, granularidad %ux%ux%u", i, q.queueCount,
                     string_VkQueueFlags(q.queueFlags).c_str(), q.timestampValidBits, q.minImageTransferGranularity.width,
                     q.minImageTransferGranularity.height, q.minImageTransferGranularity.depth);
        }
        vlog(s);
    }
    return 0;
}
uint64_t sp_vkGetPhysicalDeviceFormatProperties(uint64_t* a, void* f) {
    // ASTC convertido: lo que el driver dice de BC7 (también con RGBA8, para que el juego haga lo mismo en los dos modos).
    VkFormat q = (VkFormat)a[1];
    if (AstcFmt af = astc_fmt(q); af.bw && tex_mode() != TEX_DRIVER) q = af.srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK;
    FWD(f, PFN_vkGetPhysicalDeviceFormatProperties)(reinterpret_cast<VkPhysicalDevice>(a[0]), q, reinterpret_cast<VkFormatProperties*>(a[2]));
    auto* p = reinterpret_cast<const VkFormatProperties*>(a[2]);
    if (first_time(fmt("fmt %u", (unsigned)a[1])))
        vlog(fmt("vkGetPhysicalDeviceFormatProperties(%s): linear 0x%x, optimal 0x%x, buffer 0x%x", string_VkFormat((VkFormat)a[1]),
                 p->linearTilingFeatures, p->optimalTilingFeatures, p->bufferFeatures));
    return 0;
}
uint64_t sp_vkEnumerateDeviceExtensionProperties(uint64_t* a, void* f) {
    VkResult r = FWD(f, PFN_vkEnumerateDeviceExtensionProperties)(reinterpret_cast<VkPhysicalDevice>(a[0]), reinterpret_cast<const char*>(a[1]),
                                                                 reinterpret_cast<uint32_t*>(a[2]), reinterpret_cast<VkExtensionProperties*>(a[3]));
    if (a[3] && r >= 0 && first_time(fmt("devext %llx", (unsigned long long)a[0]))) {
        std::string s = fmt("vkEnumerateDeviceExtensionProperties: %u", ld<uint32_t>(a[2]));
        for (uint32_t i = 0; i < ld<uint32_t>(a[2]); i++) s += std::string("\n  ") + reinterpret_cast<const VkExtensionProperties*>(a[3])[i].extensionName;
        vlog(s);
    }
    return RES(r);
}

// ---------------------------------------------------------------- superficie
std::vector<VkSurfaceFormatKHR> g_formats;
std::vector<VkPresentModeKHR> g_modes;
VkSurfaceCapabilitiesKHR g_caps{};
VkSurfaceCapabilitiesKHR g_real_caps{};
VkExtent2D window_extent();
std::atomic<bool> g_vsync{true};   // la swapchain espera al monitor
uint64_t sp_vkCreateAndroidSurfaceKHR(uint64_t* a, void* f) {
    auto* ci = reinterpret_cast<const VkAndroidSurfaceCreateInfoKHR*>(a[1]);
    vlog(fmt("vkCreateAndroidSurfaceKHR: window %s, flags 0x%x, pNext %s", ci->window ? "ANativeWindow" : "NULL", ci->flags, ci->pNext ? "≠NULL" : "NULL"));
    if (g_plat && g_plat->create_surface) {
        uint64_t s = g_plat->create_surface(a[0]);
        vlog(std::string("  -> superficie de la plataforma: ") + (s ? "creada" : "ERROR"));
        if (!s) return RES(VK_ERROR_INITIALIZATION_FAILED);
        st<uint64_t>(a[3], s);
        if (select_physical_device()) {
            g_selection_surface = (VkSurfaceKHR)s;
            g_gpu_selection.reset();
        }
        return VK_SUCCESS;
    }
    return RES(FWD(f, PFN_vkCreateAndroidSurfaceKHR)(reinterpret_cast<VkInstance>(a[0]), ci, nullptr, reinterpret_cast<VkSurfaceKHR*>(a[3])));
}
uint64_t sp_vkGetPhysicalDeviceSurfaceSupportKHR(uint64_t* a, void* f) {
    VkResult r = FWD(f, PFN_vkGetPhysicalDeviceSurfaceSupportKHR)(reinterpret_cast<VkPhysicalDevice>(a[0]), (uint32_t)a[1], (VkSurfaceKHR)a[2],
                                                                 reinterpret_cast<VkBool32*>(a[3]));
    if (first_time(fmt("support %u", (unsigned)a[1]))) vlog(fmt("vkGetPhysicalDeviceSurfaceSupportKHR(familia %u) = %u", (unsigned)a[1], ld<uint32_t>(a[3])));
    return RES(r);
}
std::string caps_str(const VkSurfaceCapabilitiesKHR& c) {
    return fmt("minImageCount %u, maxImageCount %u, currentExtent %ux%u, min %ux%u, max %ux%u, maxImageArrayLayers %u,\n    supportedTransforms %s, currentTransform %s,\n    supportedCompositeAlpha %s, supportedUsageFlags %s",
               c.minImageCount, c.maxImageCount, c.currentExtent.width, c.currentExtent.height, c.minImageExtent.width, c.minImageExtent.height,
               c.maxImageExtent.width, c.maxImageExtent.height, c.maxImageArrayLayers, string_VkSurfaceTransformFlagsKHR(c.supportedTransforms).c_str(),
               string_VkSurfaceTransformFlagBitsKHR(c.currentTransform), string_VkCompositeAlphaFlagsKHR(c.supportedCompositeAlpha).c_str(),
               string_VkImageUsageFlags(c.supportedUsageFlags).c_str());
}
bool same_extent(VkExtent2D a, VkExtent2D b);
VkExtent2D window_extent();

// Un extent fijo viene del driver. Con el sentinel WSI se usan píxeles de SDL dentro del rango de la superficie.
VkExtent2D surface_extent(const VkSurfaceCapabilitiesKHR& caps, VkExtent2D pixels) {
    if (caps.currentExtent.width != UINT32_MAX) return caps.currentExtent;
    if (!pixels.width || !pixels.height || !caps.maxImageExtent.width || !caps.maxImageExtent.height) return {};
    return {std::clamp(pixels.width, caps.minImageExtent.width, caps.maxImageExtent.width),
            std::clamp(pixels.height, caps.minImageExtent.height, caps.maxImageExtent.height)};
}
uint64_t sp_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(uint64_t* a, void* f) {
    auto* c = reinterpret_cast<VkSurfaceCapabilitiesKHR*>(a[2]);
    VkResult r = FWD(f, PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)(reinterpret_cast<VkPhysicalDevice>(a[0]), (VkSurfaceKHR)a[1], c);
    if (r != VK_SUCCESS) return RES(r);
    std::string before = caps_str(*c);
    if (rewrite()) {
        g_real_caps = *c;
        if (g_plat->window_size) {
            const auto pixels = window_extent();
            const auto real = surface_extent(*c, pixels);
            auto guest = real;
#ifdef _WIN32
            // Windows puede anunciar 160x28 al minimizar. Solo el juego conserva el tamaño anterior.
            if (window_minimized()) guest = pixels;
#endif
            if (may_scale_swapchain() && guest.width && guest.height)
                g_plat->render_target(guest.width, guest.height, &guest.width, &guest.height, g_use_configured_render);
            if (may_scale_swapchain() || c->currentExtent.width == UINT32_MAX || !same_extent(guest, real))
                c->minImageExtent = c->maxImageExtent = c->currentExtent = guest;
        }
        c->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        c->supportedTransforms |= VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    }
    g_caps = *c;
    std::string after = caps_str(*c);
    if (first_time("caps " + after)) vlog("vkGetPhysicalDeviceSurfaceCapabilitiesKHR:\n  driver:   " + before + (after != before ? "\n  al juego: " + after : ""));
    return VK_SUCCESS;
}
uint64_t sp_vkGetPhysicalDeviceSurfaceFormatsKHR(uint64_t* a, void* f) {
    uint32_t n = 0;
    auto fn = FWD(f, PFN_vkGetPhysicalDeviceSurfaceFormatsKHR);
    VkResult r = fn(reinterpret_cast<VkPhysicalDevice>(a[0]), (VkSurfaceKHR)a[1], &n, nullptr);
    if (r != VK_SUCCESS) return RES(r);
    std::vector<VkSurfaceFormatKHR> v(n);
    fn(reinterpret_cast<VkPhysicalDevice>(a[0]), (VkSurfaceKHR)a[1], &n, v.data());
    v.resize(n);
    // Experimento (tarea 2): PB3_VK_FMT_REVERSE=1 da la lista al revés, para ver si el juego elige
    // de la lista o tiene el formato fijo.
    if (env_on("PB3_VK_FMT_REVERSE")) std::reverse(v.begin(), v.end());
    g_formats = v;
    if (a[3] && first_time("formats")) {
        std::string s = fmt("vkGetPhysicalDeviceSurfaceFormatsKHR: %zu%s", v.size(), env_on("PB3_VK_FMT_REVERSE") ? " (orden invertido)" : "");
        for (auto& x : v) s += fmt("\n  %s / %s", string_VkFormat(x.format), string_VkColorSpaceKHR(x.colorSpace));
        vlog(s);
    }
    return RES(give(a[2], a[3], v));
}
uint64_t sp_vkGetPhysicalDeviceSurfacePresentModesKHR(uint64_t* a, void* f) {
    VkResult r = FWD(f, PFN_vkGetPhysicalDeviceSurfacePresentModesKHR)(reinterpret_cast<VkPhysicalDevice>(a[0]), (VkSurfaceKHR)a[1],
                                                                       reinterpret_cast<uint32_t*>(a[2]), reinterpret_cast<VkPresentModeKHR*>(a[3]));
    if (a[3] && r >= 0) {
        g_modes.assign(reinterpret_cast<VkPresentModeKHR*>(a[3]), reinterpret_cast<VkPresentModeKHR*>(a[3]) + ld<uint32_t>(a[2]));
        if (first_time("modes")) {
            std::string s = "vkGetPhysicalDeviceSurfacePresentModesKHR:";
            for (auto m : g_modes) s += std::string(" ") + string_VkPresentModeKHR(m);
            vlog(s);
        }
    }
    return RES(r);
}

// ---------------------------------------------------------------- dispositivo
std::map<VkQueue, uint32_t> g_queue_family;
VkQueue g_first_queue = VK_NULL_HANDLE;   // la primera que pide el juego (familia 0: gráficos/present)
void tex_gpu_warm();   // vk_tex.inc
bool g_tex_preparing = false;   // pb3_m4 --conversor (vk_prepare.inc)
uint64_t sp_vkCreateDevice(uint64_t* a, void* f) {
    auto* gci = reinterpret_cast<const VkDeviceCreateInfo*>(a[1]);
    std::ostringstream o;
    o << "VkDeviceCreateInfo:\n  flags: 0x" << std::hex << gci->flags << std::dec << "\n  queueCreateInfoCount: " << gci->queueCreateInfoCount << "\n";
    for (uint32_t i = 0; i < gci->queueCreateInfoCount; i++) {
        auto& q = gci->pQueueCreateInfos[i];
        o << "    - familia " << q.queueFamilyIndex << ", " << q.queueCount << " colas, prioridades";
        for (uint32_t k = 0; k < q.queueCount; k++) o << " " << q.pQueuePriorities[k];
        o << ", flags 0x" << std::hex << q.flags << std::dec << ", pNext " << (q.pNext ? "≠NULL" : "NULL") << "\n";
    }
    o << "  enabledLayerCount: " << gci->enabledLayerCount << strs(gci->enabledLayerCount, gci->ppEnabledLayerNames) << "\n";
    o << "  enabledExtensionCount: " << gci->enabledExtensionCount << strs(gci->enabledExtensionCount, gci->ppEnabledExtensionNames) << "\n";
    o << "  pEnabledFeatures:" << (gci->pEnabledFeatures ? "\n" + features_str(*gci->pEnabledFeatures) : std::string(" NULL\n"));
    o << "  pNext:" << pnext_chain(gci->pNext) << "\n";
    o << "  pAllocator: " << (t_alloc_orig ? "≠NULL" : "NULL") << "\n";
    std::string dump = o.str();
    vlog(dump);
    if (stop_name() == "vkCreateDevice") {
        trace_note("vkCreateDevice: parada (volcado en vkCreateDevice.txt)");
        log("llegó a vkCreateDevice");
        if (g_stop) g_stop("vkCreateDevice", dump);
    }
    VkDeviceCreateInfo ci = *gci;
    strip_android("vkCreateDevice", &ci);
    VkPhysicalDeviceFeatures feat{};
    std::vector<const char*> exts(ci.ppEnabledExtensionNames, ci.ppEnabledExtensionNames + ci.enabledExtensionCount);
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
    if (g_scale_surface_maintenance) {
        const auto physical = reinterpret_cast<VkPhysicalDevice>(a[0]);
        const auto features = instance_proc<PFN_vkGetPhysicalDeviceFeatures2KHR>("vkGetPhysicalDeviceFeatures2KHR");
        const auto extensions = instance_proc<PFN_vkEnumerateDeviceExtensionProperties>("vkEnumerateDeviceExtensionProperties");
        uint32_t count = 0;
        extensions(physical, nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> supported(count);
        if (features && extensions(physical, nullptr, &count, supported.data()) == VK_SUCCESS &&
            has_ext(supported, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME)) {
            VkPhysicalDeviceFeatures2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &maintenance};
            features(physical, &properties);
            if (maintenance.swapchainMaintenance1) {
                maintenance.pNext = const_cast<void*>(ci.pNext);
                ci.pNext = &maintenance;
                exts.push_back(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
            }
        }
    }
    if (tex_mode() != TEX_DRIVER) {
        if (ci.pEnabledFeatures) feat = *ci.pEnabledFeatures;
        feat.textureCompressionASTC_LDR = VK_FALSE, feat.textureCompressionBC = VK_TRUE;
        ci.pEnabledFeatures = &feat;   // el juego no encadena VkPhysicalDeviceFeatures2 (pNext NULL)
        for (const char* name : kTextureExtensions)
            if (std::find(exts.begin(), exts.end(), std::string_view(name)) == exts.end()) exts.push_back(name);
    }
    ci.ppEnabledExtensionNames = exts.data(), ci.enabledExtensionCount = (uint32_t)exts.size();
    VkResult r = FWD(f, PFN_vkCreateDevice)(reinterpret_cast<VkPhysicalDevice>(a[0]), &ci, nullptr, reinterpret_cast<VkDevice*>(a[3]));
    vlog(std::string("vkCreateDevice = ") + string_VkResult(r));
    if (select_physical_device() && r != VK_SUCCESS && !g_tex_preparing) fail_gpu_start("vkCreateDevice", r);
    if (r == VK_SUCCESS) {
        g_phys = reinterpret_cast<VkPhysicalDevice>(a[0]);
        g_dev = *reinterpret_cast<VkDevice*>(a[3]);
        g_scale_present_fences = maintenance.swapchainMaintenance1;
        if (tex_mode() != TEX_DRIVER) tex_gpu_warm();
    }
    return RES(r);
}
uint64_t sp_vkGetDeviceQueue(uint64_t* a, void* f) {
    FWD(f, PFN_vkGetDeviceQueue)(reinterpret_cast<VkDevice>(a[0]), (uint32_t)a[1], (uint32_t)a[2], reinterpret_cast<VkQueue*>(a[3]));
    std::lock_guard l(g_mu);
    VkQueue q = *reinterpret_cast<VkQueue*>(a[3]);
    g_queue_family[q] = (uint32_t)a[1];
    if (!g_first_queue) g_first_queue = q;
    vlog(fmt("vkGetDeviceQueue(familia %u, índice %u)", (unsigned)a[1], (unsigned)a[2]));
    return 0;
}

// ---------------------------------------------------------------- swapchain
struct Swap {
    VkFormat fmt;
    VkExtent2D ext, render;   // presentación física y composición del juego
    uint32_t layers;
    std::vector<VkImage> images;
    VkSwapchainCreateInfoKHR create;
#ifdef _WIN32
    std::vector<uint32_t> qfam;
    VkSwapchainKHR real = VK_NULL_HANDLE;     // real: la que presenta el driver
    std::vector<VkImage> rimages;
    VkSemaphore acq_sem = VK_NULL_HANDLE;     // acquire real -> copia virtual->real
    std::vector<VkSemaphore> copy_sems;       // una por imagen real: copia -> present real
    VkFence fence = VK_NULL_HANDLE;           // submit de la copia (se espera antes de reutilizarlo)
    bool pending = false, need_recreate = false, can_blit = false, waiting = false;
    uint32_t next = 0;                        // rotación de la imagen virtual
#endif
};
std::map<VkSwapchainKHR, Swap> g_swaps;
#ifndef _WIN32
std::atomic<uint64_t> g_present_extent{0};
uint64_t pack_extent(VkExtent2D size) { return (uint64_t(size.width) << 32) | size.height; }
#endif
std::set<VkImage> g_swap_images;
#ifdef _WIN32
// Handles sintéticos de swapchain (nunca se entregan al driver: el driver sólo ve sw.real). El juego
// puede recrear la swapchain pasando la vieja en oldSwapchain o destruirla después; esos handles
// deben seguir siendo válidos aunque la swapchain real del driver ya se haya recreado/destruido.
std::atomic<uint64_t> g_swap_fake{0x5357100000000001ull};
inline bool is_fake_swap(VkSwapchainKHR h) { uint64_t v = (uint64_t)h; return v >= 0x5357100000000000ull && v < 0x5357200000000000ull; }
std::atomic<int> g_sw_recreates{0};
#endif
VkFormat g_remap_from = VK_FORMAT_UNDEFINED, g_remap_to = VK_FORMAT_UNDEFINED;   // formato fijo no soportado -> soportado
VkFormat swap_rb(VkFormat x) {
    switch (x) {
        case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
        case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_B8G8R8A8_SRGB;
        case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
        default: return x;
    }
}
#include "vk_scale.inc"
#include "vk_dump.inc"

void finish_render_change(const char* reason) {
    discard_prepared_render(g_dev);
    g_render_recreating = false;
    g_render_ready = VK_NULL_HANDLE;
    g_render_failure = nullptr;
    if (g_plat->render_changed) g_plat->render_changed(g_fixed_scene_scale > 0, reason);
    g_render_request.store(-1);
}

VkExtent2D query_surface_extent(VkSurfaceKHR surface, VkExtent2D pixels) {
    auto query = instance_proc<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>("vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    VkSurfaceCapabilitiesKHR caps{};
    if (query(g_phys, surface, &caps) != VK_SUCCESS) return {};
    g_real_caps = caps;
    return surface_extent(caps, pixels);
}

#ifdef _WIN32
// Semáforos para la swapchain real: uno para el acquire y uno por imagen para la copia->present.
bool swap_make_sems(uint32_t n, std::vector<VkSemaphore>& copy, VkSemaphore& acq, VkFence& fence) {
    auto create = D<PFN_vkCreateSemaphore>("vkCreateSemaphore");
    auto destroy = D<PFN_vkDestroySemaphore>("vkDestroySemaphore");
    auto cf = D<PFN_vkCreateFence>("vkCreateFence");
    auto df = D<PFN_vkDestroyFence>("vkDestroyFence");
    if (!create || !destroy || !cf || !df || !n) return false;
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    std::vector<VkSemaphore> v(n, VK_NULL_HANDLE);
    VkSemaphore a = VK_NULL_HANDLE;
    VkFence f = VK_NULL_HANDLE;
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    bool ok = create(g_dev, &si, nullptr, &a) == VK_SUCCESS && cf(g_dev, &fi, nullptr, &f) == VK_SUCCESS;
    for (uint32_t i = 0; ok && i < n; i++) ok = create(g_dev, &si, nullptr, &v[i]) == VK_SUCCESS;
    if (!ok) {
        if (a) destroy(g_dev, a, nullptr);
        if (f) df(g_dev, f, nullptr);
        for (auto s : v) if (s) destroy(g_dev, s, nullptr);
        return false;
    }
    copy = std::move(v), acq = a, fence = f;
    return true;
}
void swap_free_real(Swap& sw) {   // con el dispositivo ya en reposo
    auto destroy = D<PFN_vkDestroySwapchainKHR>("vkDestroySwapchainKHR");
    auto ds = D<PFN_vkDestroySemaphore>("vkDestroySemaphore");
    auto df = D<PFN_vkDestroyFence>("vkDestroyFence");
    if (destroy && sw.real) destroy(g_dev, sw.real, nullptr);
    if (ds) { if (sw.acq_sem) ds(g_dev, sw.acq_sem, nullptr); for (auto s : sw.copy_sems) if (s) ds(g_dev, s, nullptr); }
    if (df && sw.fence) df(g_dev, sw.fence, nullptr);
    sw.real = VK_NULL_HANDLE, sw.acq_sem = VK_NULL_HANDLE, sw.fence = VK_NULL_HANDLE;
    sw.copy_sems.clear(), sw.rimages.clear(), sw.pending = false;
}
void swap_blit_ok(Swap& sw) {
    VkFormatProperties fp{};
    auto gp = D<PFN_vkGetPhysicalDeviceFormatProperties>("vkGetPhysicalDeviceFormatProperties");
    sw.can_blit = false;
    if (gp && g_phys) {
        gp(g_phys, sw.fmt, &fp);
        sw.can_blit = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT);
    }
}
// Recrea la swapchain REAL (la virtual y todo lo del juego no se tocan). Devuelve false si la
// ventana está minimizada o el driver no da un tamaño/swapchain válidos: se reintentará luego.
bool swap_recreate(Swap& sw) {
    if (window_minimized()) return false;
    auto idle = D<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle");
    auto create = D<PFN_vkCreateSwapchainKHR>("vkCreateSwapchainKHR");
    auto getimgs = D<PFN_vkGetSwapchainImagesKHR>("vkGetSwapchainImagesKHR");
    if (!idle || !create || !getimgs || !g_dev) return false;
    const auto ne = query_surface_extent(sw.create.surface, window_extent());
    if (!ne.width || !ne.height) return false;
    // Nadie usa ya las imágenes reales viejas. Con el dispositivo perdido también se pueden destruir; con otro error, no.
    // shortcut: vkDeviceWaitIdle no admite plazo; si no vuelve, lo dice atasco.txt.
    if (const VkResult ir = driver_call("vkDeviceWaitIdle (recrear)", idle, g_dev); ir != VK_SUCCESS && ir != VK_ERROR_DEVICE_LOST) return false;
    VkSwapchainCreateInfoKHR ci = sw.create;
    ci.oldSwapchain = sw.real;
    ci.imageExtent = ne;
    if (!sw.qfam.empty()) ci.pQueueFamilyIndices = sw.qfam.data();
    VkSwapchainKHR ns = VK_NULL_HANDLE;
    VkResult r = driver_call("vkCreateSwapchainKHR (recrear)", create, g_dev, &ci, nullptr, &ns);
    swap_free_real(sw);   // oldSwapchain queda retirada incluso si vkCreateSwapchainKHR falla
    if (r != VK_SUCCESS) {
        if (first_time(fmt("recreate falla %s", string_VkResult(r))))
            vlog(fmt("vkCreateSwapchainKHR (recrear %ux%u) = %s; se reintentará", ne.width, ne.height, string_VkResult(r)));
        return false;
    }
    uint32_t n = 0;
    r = getimgs(g_dev, ns, &n, nullptr);
    std::vector<VkImage> imgs;
    if (r == VK_SUCCESS && n) {
        imgs.resize(n);
        r = getimgs(g_dev, ns, &n, imgs.data());
        imgs.resize(n);
    }
    std::vector<VkSemaphore> copy;
    VkSemaphore acq = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    if (r != VK_SUCCESS || imgs.empty() || !swap_make_sems((uint32_t)imgs.size(), copy, acq, fence)) {
        auto destroy = D<PFN_vkDestroySwapchainKHR>("vkDestroySwapchainKHR");
        if (destroy) destroy(g_dev, ns, nullptr);
        return false;
    }
    sw.real = ns, sw.rimages = std::move(imgs), sw.ext = ne;
    sw.copy_sems = std::move(copy), sw.acq_sem = acq, sw.fence = fence;
    sw.need_recreate = false;
    swap_blit_ok(sw);
    g_sw_recreates.fetch_add(1);
    vlog(fmt("swapchain real recreada: %ux%u (la virtual sigue %ux%u)", ne.width, ne.height, sw.render.width, sw.render.height));
    return true;
}

#endif

uint64_t sp_vkCreateSwapchainKHR(uint64_t* a, void* f) {
    VkSwapchainCreateInfoKHR ci = *reinterpret_cast<const VkSwapchainCreateInfoKHR*>(a[1]);
    std::string s = fmt("vkCreateSwapchainKHR (lo que pide el juego): %s / %s, minImageCount %u, %ux%u, usage %s, preTransform %s, compositeAlpha %s, presentMode %s, clipped %u, oldSwapchain %s, sharing %u",
                        string_VkFormat(ci.imageFormat), string_VkColorSpaceKHR(ci.imageColorSpace), ci.minImageCount, ci.imageExtent.width,
                        ci.imageExtent.height, string_VkImageUsageFlags(ci.imageUsage).c_str(), string_VkSurfaceTransformFlagBitsKHR(ci.preTransform),
                        string_VkCompositeAlphaFlagBitsKHR(ci.compositeAlpha), string_VkPresentModeKHR(ci.presentMode), ci.clipped,
                        ci.oldSwapchain ? "≠NULL" : "NULL", ci.imageSharingMode);
    auto it = std::find_if(g_formats.begin(), g_formats.end(), [&](auto& x) { return x.format == ci.imageFormat && x.colorSpace == ci.imageColorSpace; });
    s += it != g_formats.end() ? fmt("\n  formato: posición %zu de %zu en la lista del driver", (size_t)(it - g_formats.begin()), g_formats.size())
                               : std::string("\n  formato: NO está en la lista del driver");
    if (rewrite()) {
        std::string ch;
        if (it == g_formats.end() && !g_formats.empty()) {
            // Formato fijo no soportado: el equivalente de la lista (RGBA <-> BGRA, UNORM/SRGB), y lo
            // mismo en las image views del swapchain y en los render passes que acaban en PRESENT_SRC.
            VkFormat alt = swap_rb(ci.imageFormat);
            auto j = std::find_if(g_formats.begin(), g_formats.end(), [&](auto& x) { return x.format == alt; });
            g_remap_from = ci.imageFormat;
            g_remap_to = j != g_formats.end() ? alt : g_formats[0].format;
            ci.imageFormat = g_remap_to;
            ci.imageColorSpace = j != g_formats.end() ? j->colorSpace : g_formats[0].colorSpace;
            ch += fmt(" formato %s -> %s;", string_VkFormat(g_remap_from), string_VkFormat(g_remap_to));
        }
        if (!(g_caps.supportedCompositeAlpha & ci.compositeAlpha)) {
            VkCompositeAlphaFlagBitsKHR c = (g_caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
                                                ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                                                : (VkCompositeAlphaFlagBitsKHR)(g_caps.supportedCompositeAlpha & (0u - g_caps.supportedCompositeAlpha));
            ch += fmt(" compositeAlpha %s -> %s;", string_VkCompositeAlphaFlagBitsKHR(ci.compositeAlpha), string_VkCompositeAlphaFlagBitsKHR(c));
            ci.compositeAlpha = c;
        }
        // Con FIFO, Wayland frena a 1 fps la ventana que no se ve; las pruebas no pueden depender de eso.
        if (const char* m = std::getenv("PB3_PRESENT"); m && !std::strcmp(m, "mailbox")) ci.presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
        if (std::find(g_modes.begin(), g_modes.end(), ci.presentMode) == g_modes.end()) {
            ch += fmt(" presentMode %s -> FIFO;", string_VkPresentModeKHR(ci.presentMode));
            ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        }
        g_vsync = ci.presentMode == VK_PRESENT_MODE_FIFO_KHR || ci.presentMode == VK_PRESENT_MODE_FIFO_RELAXED_KHR;
        if (ci.preTransform != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
            ch += fmt(" preTransform %s -> IDENTITY;", string_VkSurfaceTransformFlagBitsKHR(ci.preTransform));
            ci.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        }
        if (g_caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;   // capturas
        s += "\n  cambios:" + (ch.empty() ? std::string(" ninguno;") : ch) + " usage += TRANSFER_SRC (capturas)";
    }
    strip_android("vkCreateSwapchainKHR", &ci);
    const auto device_handle = reinterpret_cast<VkDevice>(a[0]);
    const auto guest = ci.imageExtent;
    const auto pixels = g_plat && g_plat->window_size ? window_extent() : guest;
    if (rewrite()) {
        ci.imageExtent = query_surface_extent(ci.surface, pixels);
        if (!ci.imageExtent.width || !ci.imageExtent.height) return RES(VK_ERROR_OUT_OF_DATE_KHR);
        vlog(fmt("swapchain real: %ux%u (currentExtent del driver: %ux%u)", ci.imageExtent.width, ci.imageExtent.height,
                 g_real_caps.currentExtent.width, g_real_caps.currentExtent.height));
    }
    VkExtent2D render = ci.imageExtent;
    float scene_scale = 0.0f;
    const char* fallback = nullptr;
    const bool can_scale = may_scale_swapchain();
    uint32_t family = 0;
    t_swap_extent = {};
    if (can_scale) {
        scene_scale = g_plat->render_target(ci.imageExtent.width, ci.imageExtent.height, &render.width, &render.height, g_use_configured_render);
        if (!same_extent(render, ci.imageExtent)) fallback = scale_supported(ci, render, family);
    }
#ifndef _WIN32
    ScaledSwap scaled;
    std::vector<VkImage> real_images;
    const bool blit = can_scale && !same_extent(render, ci.imageExtent) && !fallback;
    auto render_info = ci;
    render_info.pNext = nullptr;
    render_info.pQueueFamilyIndices = nullptr;
    if (blit) ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkResult r = FWD(f, PFN_vkCreateSwapchainKHR)(device_handle, &ci, nullptr, reinterpret_cast<VkSwapchainKHR*>(a[3]));
    s += std::string("\n  = ") + string_VkResult(r);
    vlog(s);
    if (r == VK_SUCCESS) {
        const auto handle = *reinterpret_cast<VkSwapchainKHR*>(a[3]);
        if (blit) {
            auto get = R<PFN_vkGetSwapchainImagesKHR>("vkGetSwapchainImagesKHR");
            uint32_t count = 0;
            VkResult result = get(device_handle, handle, &count, nullptr);
            if (result == VK_SUCCESS && count) {
                real_images.resize(count);
                result = get(device_handle, handle, &count, real_images.data());
                if (result == VK_SUCCESS) {
                    real_images.resize(count);
                    result = create_scaled_swap(device_handle, render_info, render, family, real_images, scaled);
                }
            }
            if (result != VK_SUCCESS || scaled.images.empty()) {
                destroy_scaled_swap(device_handle, scaled);
                scaled = {};
                fallback = result == VK_SUCCESS ? "swapchain sin imágenes" : string_VkResult(result);
            }
        }
        const auto effective = scaled.images.empty() ? ci.imageExtent : render;
        if (can_scale) {
            g_fixed_scene_scale = fallback ? 0.0f : scene_scale;
            if (!same_extent(effective, guest)) t_swap_extent = effective;
            if (g_plat->render_size) g_plat->render_size(pixels.width, pixels.height, effective.width, effective.height);
            if (fallback) log(fmt("resolucion_render %ux%u: se usa Automática (%s)", render.width, render.height, fallback));
            else if (blit) log(fmt("resolucion_render: %ux%u -> %ux%u (blit)", render.width, render.height,
                                   ci.imageExtent.width, ci.imageExtent.height));
            else if (scene_scale > 0) log(fmt("resolucion_render: escena fija %.6f, composición %ux%u", scene_scale, effective.width, effective.height));
            else log(fmt("resolucion_render: normal, composición %ux%u", effective.width, effective.height));
        }
        {
            std::lock_guard l(g_mu);
            g_swaps[handle] = {ci.imageFormat, ci.imageExtent, effective, ci.imageArrayLayers, std::move(real_images), render_info};
            g_attachment_base = effective;
            g_present_extent.store(pack_extent(ci.imageExtent), std::memory_order_relaxed);
            if (!scaled.images.empty()) {
                g_scaled_peak = std::max(g_scaled_peak, g_scaled_bytes);
                for (const auto& img : scaled.images) {
                    g_scaled_images.insert(img.image);
                    g_swap_images.insert(img.image);
                }
                g_scaled_swaps.emplace(handle, std::move(scaled));
                g_have_scaled_swaps.store(true, std::memory_order_relaxed);
            }
        }
        if (g_render_recreating) {
            if (fallback) g_use_configured_render = false;
            g_render_ready = handle;
            g_render_failure = fallback;
        } else if (fallback && g_plat->render_changed) g_plat->render_changed(false, fallback);
    } else if (g_render_recreating) {
        g_use_configured_render = g_fixed_scene_scale > 0;
        if (g_plat->render_size && ci.oldSwapchain) {
            std::lock_guard lock(g_mu);
            if (auto it = g_swaps.find(ci.oldSwapchain); it != g_swaps.end())
                g_plat->render_size(pixels.width, pixels.height, it->second.render.width, it->second.render.height);
        }
        if (g_plat->request_surface_resize) g_plat->request_surface_resize();
        finish_render_change(string_VkResult(r));
    }
    if (r == VK_SUCCESS) start_stall_watch();
    return RES(r);
#else
    if (!(g_real_caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return RES(VK_ERROR_FEATURE_NOT_PRESENT);
    if (window_minimized()) return RES(VK_ERROR_OUT_OF_DATE_KHR);
    const auto guest_old = ci.oldSwapchain;
    Swap* old_sw = nullptr;
    {
        std::lock_guard lock(g_mu);
        if (auto it = g_swaps.find(guest_old); it != g_swaps.end()) old_sw = &it->second;
    }
    ci.oldSwapchain = old_sw ? old_sw->real : VK_NULL_HANDLE;
    ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkSwapchainKHR real = VK_NULL_HANDLE;
    VkResult r = FWD(f, PFN_vkCreateSwapchainKHR)(device_handle, &ci, nullptr, &real);
    vlog(s + "\n  = " + string_VkResult(r));
    if (old_sw) {
        driver_call("vkDeviceWaitIdle (cambiar swapchain)", D<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle"), g_dev);
        swap_free_real(*old_sw);
    }
    Swap sw{ci.imageFormat, ci.imageExtent, fallback ? ci.imageExtent : render, ci.imageArrayLayers, {}, ci};
    sw.create.pNext = nullptr;
    sw.create.oldSwapchain = VK_NULL_HANDLE;
    sw.create.pQueueFamilyIndices = nullptr;
    if (ci.queueFamilyIndexCount && ci.pQueueFamilyIndices)
        sw.qfam.assign(ci.pQueueFamilyIndices, ci.pQueueFamilyIndices + ci.queueFamilyIndexCount);
    sw.real = real;
    ScaledSwap virtual_images;
    if (r == VK_SUCCESS) {
        auto get = D<PFN_vkGetSwapchainImagesKHR>("vkGetSwapchainImagesKHR");
        uint32_t count = 0;
        r = get(g_dev, real, &count, nullptr);
        if (r == VK_SUCCESS && count) {
            sw.rimages.resize(count);
            r = get(g_dev, real, &count, sw.rimages.data());
            sw.rimages.resize(count);
        }
        if (r == VK_SUCCESS && !swap_make_sems(count, sw.copy_sems, sw.acq_sem, sw.fence))
            r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if (r == VK_SUCCESS) {
            const auto usage = scaled_image_info(ci, sw.render).usage;
            if (g_prepared_render.swap.images.size() == count && g_prepared_render.format == ci.imageFormat &&
                g_prepared_render.usage == usage && same_extent(g_prepared_render.extent, sw.render)) {
                virtual_images.images.swap(g_prepared_render.swap.images);
            } else {
                discard_prepared_render(g_dev);
                r = allocate_scaled_images(g_dev, ci, sw.render, count, virtual_images);
            }
            if (r != VK_SUCCESS && !same_extent(sw.render, sw.ext)) {
                destroy_scaled_swap(g_dev, virtual_images);
                virtual_images = {};
                fallback = string_VkResult(r);
                sw.render = sw.ext;
                r = allocate_scaled_images(g_dev, ci, sw.render, count, virtual_images);
            }
        }
    }
    if (r != VK_SUCCESS) {
        destroy_scaled_swap(g_dev, virtual_images);
        swap_free_real(sw);
        if (g_render_recreating) {
            g_use_configured_render = g_fixed_scene_scale > 0;
            if (old_sw && g_plat->render_size)
                g_plat->render_size(pixels.width, pixels.height, old_sw->render.width, old_sw->render.height);
            if (g_plat->request_surface_resize) g_plat->request_surface_resize();
            finish_render_change(string_VkResult(r));
        }
        return RES(r);
    }
    if (can_scale) {
        g_fixed_scene_scale = fallback ? 0.0f : scene_scale;
        if (!same_extent(sw.render, guest)) t_swap_extent = sw.render;
        if (g_plat->render_size) g_plat->render_size(pixels.width, pixels.height, sw.render.width, sw.render.height);
        if (fallback) log(fmt("resolucion_render %ux%u: se usa Automática (%s)", render.width, render.height, fallback));
        else log(fmt("resolucion_render: escena %.6f, composición %ux%u", scene_scale, sw.render.width, sw.render.height));
    }
    swap_blit_ok(sw);
    const auto fake = (VkSwapchainKHR)g_swap_fake.fetch_add(1);
    *reinterpret_cast<VkSwapchainKHR*>(a[3]) = fake;
    {
        std::lock_guard lock(g_mu);
        g_attachment_base = sw.render;
        g_scaled_peak = std::max(g_scaled_peak, g_scaled_bytes);
        for (const auto& img : virtual_images.images) {
            sw.images.push_back(img.image);
            g_scaled_images.insert(img.image);
            g_swap_images.insert(img.image);
        }
        g_swaps.emplace(fake, std::move(sw));
        g_scaled_swaps.emplace(fake, std::move(virtual_images));
        g_have_scaled_swaps.store(true, std::memory_order_relaxed);
    }
    if (g_render_recreating) {
        if (fallback) g_use_configured_render = false;
        g_render_ready = fake;
        g_render_failure = fallback;
    } else if (fallback && g_plat->render_changed) g_plat->render_changed(false, fallback);
    start_stall_watch();
    return RES(VK_SUCCESS);
#endif
}
// Aquí y no al presentar: entonces el juego tiene tomado el mutex de su cola. Es donde ya espera a que haya una imagen libre.
// Se llama sin ningún mutex de la capa (tests/test_cola.cpp): en Windows, desde sh<>.
void limit_frame() {
    if (!g_plat) return;
    static const double limit = [] {   // PB3_FPS: otro límite, o 0 para medir sin él
        const char* v = std::getenv("PB3_FPS");
        char* end = nullptr;
        const double n = v ? std::strtod(v, &end) : 60;
        return v && (end == v || *end || !(n >= 0)) ? 60 : n;
    }();
    static FrameLimit pace;   // solo el hilo del juego adquiere imágenes
    const int64_t now = std::chrono::nanoseconds(std::chrono::steady_clock::now().time_since_epoch()).count();
    const int64_t due = pace.next(now, paced_fps(limit, g_vsync, g_plat->monitor_hz ? g_plat->monitor_hz() : 0));
    if (due <= now) return;
    WatchHost watch("limit_frame");
    sleep_ns(due - now);
}
#ifndef _WIN32
uint64_t sp_vkDestroySwapchainKHR(uint64_t* a, void* f) {
    const auto device_handle = reinterpret_cast<VkDevice>(a[0]);
    const auto handle = (VkSwapchainKHR)a[1];
    ScaledSwap scaled;
    {
        std::lock_guard lock(g_mu);
        if (auto it = g_scaled_swaps.find(handle); it != g_scaled_swaps.end()) {
            scaled = std::move(it->second);
            g_scaled_swaps.erase(it);
            g_have_scaled_swaps.store(!g_scaled_swaps.empty(), std::memory_order_relaxed);
            for (const auto& img : scaled.images) {
                g_scaled_images.erase(img.image);
                g_swap_images.erase(img.image);
            }
        }
        if (auto it = g_swaps.find(handle); it != g_swaps.end()) {
            for (auto img : it->second.images) g_swap_images.erase(img);
            g_swaps.erase(it);
        }
    }
    if (!scaled.images.empty()) {
        R<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle")(device_handle);
        destroy_scaled_swap(device_handle, scaled);
    }
    FWD(f, PFN_vkDestroySwapchainKHR)(device_handle, handle, nullptr);
    return 0;
}

uint64_t sp_vkGetSwapchainImagesKHR(uint64_t* a, void* f) {
    if (have_scaled_swaps()) {
        std::lock_guard lock(g_mu);
        if (const auto it = g_scaled_swaps.find((VkSwapchainKHR)a[1]); it != g_scaled_swaps.end()) {
            const auto& images = it->second.images;
            auto* count = reinterpret_cast<uint32_t*>(a[2]);
            const uint32_t total = static_cast<uint32_t>(images.size());
            if (!a[3]) { *count = total; return VK_SUCCESS; }
            auto* out = reinterpret_cast<VkImage*>(a[3]);
            *count = std::min(*count, total);
            for (uint32_t i = 0; i < *count; ++i) out[i] = images[i].image;
            return *count == total ? VK_SUCCESS : VK_INCOMPLETE;
        }
    }
    VkResult r = FWD(f, PFN_vkGetSwapchainImagesKHR)(reinterpret_cast<VkDevice>(a[0]), (VkSwapchainKHR)a[1], reinterpret_cast<uint32_t*>(a[2]),
                                                    reinterpret_cast<VkImage*>(a[3]));
    if (a[3] && r >= 0) {
        std::lock_guard l(g_mu);
        auto& sw = g_swaps[(VkSwapchainKHR)a[1]];
        sw.images.assign(reinterpret_cast<VkImage*>(a[3]), reinterpret_cast<VkImage*>(a[3]) + ld<uint32_t>(a[2]));
        for (VkImage i : sw.images) g_swap_images.insert(i);
        vlog(fmt("vkGetSwapchainImagesKHR: %u imágenes", ld<uint32_t>(a[2])));
    }
    return RES(r);
}
uint64_t sp_vkAcquireNextImageKHR(uint64_t* a, void* f) {
    limit_frame();
    const auto dev = reinterpret_cast<VkDevice>(a[0]);
    const auto swapchain = (VkSwapchainKHR)a[1];
    auto* index = reinterpret_cast<uint32_t*>(a[5]);
    const VkResult result = FWD(f, PFN_vkAcquireNextImageKHR)(dev, swapchain, a[2], (VkSemaphore)a[3], (VkFence)a[4], index);
    if (have_scaled_swaps() && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)) {
        if (auto* image = scaled_image(swapchain, *index)) {
            const VkResult reuse = reuse_render_image(dev, *image);
            if (reuse != VK_SUCCESS) return RES(reuse);
        }
    }
    return RES(result);
}
#else
uint64_t sp_vkDestroySwapchainKHR(uint64_t* a, void* f) {
    VkSwapchainKHR sc = (VkSwapchainKHR)a[1];
    Swap sw;
    ScaledSwap virtual_images;
    bool had = false;
    {
        std::lock_guard l(g_mu);
        if (auto it = g_swaps.find(sc); it != g_swaps.end()) { sw = std::move(it->second); g_swaps.erase(it); had = true; }
        if (auto node = g_scaled_swaps.extract(sc); node) virtual_images = std::move(node.mapped());
        g_have_scaled_swaps.store(!g_scaled_swaps.empty(), std::memory_order_relaxed);
        for (auto image : sw.images) {
            g_scaled_images.erase(image);
            g_swap_images.erase(image);
        }
    }
    if (!had) {
        if (!is_fake_swap(sc)) FWD(f, PFN_vkDestroySwapchainKHR)(reinterpret_cast<VkDevice>(a[0]), sc, nullptr);
        return 0;
    }
    if (auto idle = D<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle")) driver_call("vkDeviceWaitIdle (destruir swapchain)", idle, g_dev);
    destroy_scaled_swap(g_dev, virtual_images);
    swap_free_real(sw);
    return 0;
}
uint64_t sp_vkGetSwapchainImagesKHR(uint64_t* a, void* f) {
    std::lock_guard l(g_mu);
    auto it = g_swaps.find((VkSwapchainKHR)a[1]);
    if (it == g_swaps.end()) {
        if (is_fake_swap((VkSwapchainKHR)a[1])) {
            if (a[3] && a[2]) st<uint32_t>(a[2], 0);
            return RES(VK_ERROR_OUT_OF_DATE_KHR);
        }
        return RES(FWD(f, PFN_vkGetSwapchainImagesKHR)(reinterpret_cast<VkDevice>(a[0]), (VkSwapchainKHR)a[1], reinterpret_cast<uint32_t*>(a[2]),
                                                       reinterpret_cast<VkImage*>(a[3])));
    }
    const auto& v = it->second.images;
    uint32_t n = ld<uint32_t>(a[2]);
    if (!a[3]) {
        st<uint32_t>(a[2], (uint32_t)v.size());
        return RES(VK_SUCCESS);
    }
    uint32_t k = std::min(n, (uint32_t)v.size());
    if (k) std::memcpy(reinterpret_cast<void*>(a[3]), v.data(), k * sizeof(VkImage));
    st<uint32_t>(a[2], k);
    vlog(fmt("vkGetSwapchainImagesKHR: %u imágenes (virtuales)", k));
    return RES(k < v.size() ? VK_INCOMPLETE : VK_SUCCESS);
}
// El juego adquiere una de las imágenes VIRTUALES (rotando); el semáforo/fence que pasa se
// señala con un submit vacío en su cola. La imagen real se adquiere al presentar.
uint64_t sp_vkAcquireNextImageKHR(uint64_t* a, void* f) {
    VkSwapchainKHR sc = (VkSwapchainKHR)a[1];
    Swap* swp = nullptr;
    {
        std::lock_guard l(g_mu);
        auto it = g_swaps.find(sc);
        if (it != g_swaps.end() && !it->second.images.empty()) swp = &it->second;
    }
    if (!swp) {
        if (is_fake_swap(sc)) return RES(VK_ERROR_OUT_OF_DATE_KHR);
        return RES(FWD(f, PFN_vkAcquireNextImageKHR)(reinterpret_cast<VkDevice>(a[0]), sc, (uint64_t)a[2], (VkSemaphore)a[3], (VkFence)a[4],
                                                      reinterpret_cast<uint32_t*>(a[5])));
    }
    Swap& sw = *swp;
    uint32_t idx = sw.next;
    sw.next = (sw.next + 1) % (uint32_t)sw.images.size();
    st<uint32_t>(a[5], idx);
    VkSemaphore sem = (VkSemaphore)a[3];
    VkFence fence = (VkFence)a[4];
    if (sem || fence) {
        auto submit = D<PFN_vkQueueSubmit>("vkQueueSubmit");
        VkQueue q = g_first_queue;
        if (!q || !submit) return RES(VK_SUCCESS);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.signalSemaphoreCount = sem ? 1 : 0;
        si.pSignalSemaphores = sem ? &sem : nullptr;
        VkResult r = driver_call("vkQueueSubmit (imagen virtual)", submit, q, 1, &si, fence);
        if (r != VK_SUCCESS) {
            if (first_time("acquire virtual falla")) log(fmt("Vulkan: señal de vkAcquireNextImageKHR = %s", string_VkResult(r)));
            return RES(r);
        }
    }
    return RES(VK_SUCCESS);
}
#endif
bool may_use_virtual_images() {
#ifdef _WIN32
    return true;
#else
    return g_scale_present_fences;
#endif
}
uint64_t sp_vkCreateImageView(uint64_t* a, void* f) {
    VkImageViewCreateInfo ci = *reinterpret_cast<const VkImageViewCreateInfo*>(a[1]);
    if (g_remap_from != VK_FORMAT_UNDEFINED && ci.format == g_remap_from && g_swap_images.count(ci.image)) ci.format = g_remap_to;
    ci.format = tex_real(ci.format);
    VkResult r = FWD(f, PFN_vkCreateImageView)(reinterpret_cast<VkDevice>(a[0]), &ci, nullptr, reinterpret_cast<VkImageView*>(a[3]));
    if (r == VK_SUCCESS) {
        const auto view = *reinterpret_cast<VkImageView*>(a[3]);
        if (have_scaled_swaps()) {
            std::lock_guard lock(g_mu);
            if (g_scaled_images.count(ci.image)) g_scaled_views.insert(view);
        }
        dump_view(view, ci.image);
    }
    return RES(r);
}
uint64_t sp_vkDestroyImageView(uint64_t* a, void* f) {
    if (may_use_virtual_images()) {
        std::lock_guard lock(g_mu);
        g_scaled_views.erase((VkImageView)a[1]);
    }
    FWD(f, PFN_vkDestroyImageView)(reinterpret_cast<VkDevice>(a[0]), (VkImageView)a[1], nullptr);
    return 0;
}
std::atomic<int> g_rp_logged{0};
uint64_t sp_vkCreateRenderPass(uint64_t* a, void* f) {
    VkRenderPassCreateInfo ci = *reinterpret_cast<const VkRenderPassCreateInfo*>(a[1]);
    std::vector<VkAttachmentDescription> att(ci.pAttachments, ci.pAttachments + ci.attachmentCount);
    if (g_rp_logged.fetch_add(1) < 40) {
        std::string s = fmt("vkCreateRenderPass: %u adjuntos, %u subpasos, %u dependencias", ci.attachmentCount, ci.subpassCount, ci.dependencyCount);
        for (auto& d : att)
            s += fmt("\n  %s x%u load %s store %s stencil %s/%s %s -> %s", string_VkFormat(d.format), (unsigned)d.samples, string_VkAttachmentLoadOp(d.loadOp),
                     string_VkAttachmentStoreOp(d.storeOp), string_VkAttachmentLoadOp(d.stencilLoadOp), string_VkAttachmentStoreOp(d.stencilStoreOp),
                     string_VkImageLayout(d.initialLayout), string_VkImageLayout(d.finalLayout));
        vlog(s);
    }
    for (auto& d : att) {
        // El juego vuelve a leer adjuntos cargados en pases posteriores. DONT_CARE permite descartarlos.
        if (d.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD && d.storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE)
            d.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (d.stencilLoadOp == VK_ATTACHMENT_LOAD_OP_LOAD && d.stencilStoreOp == VK_ATTACHMENT_STORE_OP_DONT_CARE)
            d.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
        // Con el formato del swapchain remapeado: los adjuntos que acaban en PRESENT_SRC usan el nuevo.
        if (g_remap_from != VK_FORMAT_UNDEFINED && d.format == g_remap_from && d.finalLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) d.format = g_remap_to;
    }
    ci.pAttachments = att.data();
    const auto dev = reinterpret_cast<VkDevice>(a[0]);
    const auto create = FWD(f, PFN_vkCreateRenderPass);
    const VkResult r = create(dev, &ci, nullptr, reinterpret_cast<VkRenderPass*>(a[3]));
    if (r != VK_SUCCESS) return RES(r);
    const auto pass = *reinterpret_cast<VkRenderPass*>(a[3]);
    dump_renderpass(pass, ci);
    if (may_use_virtual_images() && std::any_of(att.begin(), att.end(), [](const auto& d) {
            return d.initialLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR || d.finalLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        })) {
        for (auto& d : att) {
            d.initialLayout = render_image_layout(d.initialLayout);
            d.finalLayout = render_image_layout(d.finalLayout);
        }
        VkRenderPass variant = VK_NULL_HANDLE;
        const VkResult result = create(dev, &ci, nullptr, &variant);
        if (result != VK_SUCCESS) {
            D<PFN_vkDestroyRenderPass>("vkDestroyRenderPass")(dev, pass, nullptr);
            return RES(result);
        }
        std::lock_guard lock(g_mu);
        g_scaled_passes.emplace(pass, variant);
    }
    return RES(r);
}
uint64_t sp_vkDestroyRenderPass(uint64_t* a, void* f) {
    const auto dev = reinterpret_cast<VkDevice>(a[0]);
    const auto pass = (VkRenderPass)a[1];
    const auto destroy = FWD(f, PFN_vkDestroyRenderPass);
    if (may_use_virtual_images()) {
        std::lock_guard lock(g_mu);
        if (auto variant = g_scaled_passes.extract(pass); variant) destroy(dev, variant.mapped(), nullptr);
    }
    destroy(dev, pass, nullptr);
    return 0;
}

// ---------------------------------------------------------------- imágenes y memoria (resumen de decisiones)
struct MemAgg { uint64_t n = 0, bytes = 0, live = 0, peak = 0, maxone = 0; };
std::map<uint32_t, MemAgg> g_mem_agg;
std::map<VkDeviceMemory, std::pair<uint32_t, VkDeviceSize>> g_mem_live;
VkDeviceSize guest_allocated_bytes() {
    VkDeviceSize live = 0;
    for (const auto& [type, memory] : g_mem_agg) live += memory.live;
    return live;
}
#include "vk_mem.inc"
#include "vk_tex.inc"
struct ImgAgg { uint64_t n = 0, bytes = 0, maxone = 0; VkImageUsageFlags usage = 0; std::set<std::string> shapes; };
std::map<VkFormat, ImgAgg> g_img_agg;
uint64_t sp_vkCreateImage(uint64_t* a, void* f) {
    VkImageCreateInfo real = *reinterpret_cast<const VkImageCreateInfo*>(a[1]);
    auto* ci = &real;
    if (ci->pNext) strip_android("vkCreateImage", ci);
    const VkFormat asked = real.format;
    real.format = tex_real(asked);
    {
        std::lock_guard l(g_mu);
        auto& g = g_img_agg[ci->format];
        g.n++;
        g.usage |= ci->usage;
        if (g.shapes.size() < 6)
            g.shapes.insert(fmt("%ux%u mips %u capas %u x%u %s", ci->extent.width, ci->extent.height, ci->mipLevels, ci->arrayLayers, (unsigned)ci->samples,
                                ci->tiling == VK_IMAGE_TILING_OPTIMAL ? "optimal" : "linear"));
    }
    VkResult r = FWD(f, PFN_vkCreateImage)(reinterpret_cast<VkDevice>(a[0]), ci, nullptr, reinterpret_cast<VkImage*>(a[3]));
    if (r == VK_SUCCESS) {   // lo que ocupa de verdad en este driver (con ASTC emulado, mucho más que en el móvil)
        VkMemoryRequirements mr;
        const auto image = *reinterpret_cast<VkImage*>(a[3]);
        R<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(reinterpret_cast<VkDevice>(a[0]), image, &mr);
        std::lock_guard l(g_mu);
        auto& g = g_img_agg[ci->format];
        dump_image(image, *ci);
        const auto attachments = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
        if (may_scale_swapchain() && ci->imageType == VK_IMAGE_TYPE_2D && (ci->usage & attachments))
            g_attachment_memory[image] = {{ci->extent.width, ci->extent.height}, g_attachment_base, mr.size};
        if (AstcFmt af = astc_fmt(asked); af.bw) g_tex[image] = {*ci, af};
        if (ci->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) g_copy_sources[image] = {ci->format, ci->arrayLayers};
        g.bytes += mr.size, g.maxone = std::max<uint64_t>(g.maxone, mr.size);
    }
    return RES(r);
}
uint64_t sp_vkAllocateMemory(uint64_t* a, void* f) {
    VkMemoryAllocateInfo info = *reinterpret_cast<const VkMemoryAllocateInfo*>(a[1]);
    auto* ai = &info;
    if (ai->pNext) strip_android("vkAllocateMemory", ai);
    // Tope propio: RADV deja asignar por encima del heap, y al agotarse la GTT amdgpu rechaza las
    // órdenes de TODOS los procesos (cayó la terminal). Mejor un error de memoria solo para el juego.
    std::lock_guard l(g_mu);
    const auto live = guest_allocated_bytes() + g_scaled_bytes;
    if (live + ai->allocationSize > allocation_cap()) {
        vlog(fmt("TOPE: vkAllocateMemory de %llu MB con %llu MB vivos (PB3_VRAM_MB)", (unsigned long long)(ai->allocationSize >> 20), (unsigned long long)(live >> 20)));
        return RES(VK_ERROR_OUT_OF_DEVICE_MEMORY);
    }
    info.memoryTypeIndex = remap_type(info.memoryTypeIndex, info.allocationSize);
    VkResult r = FWD(f, PFN_vkAllocateMemory)(reinterpret_cast<VkDevice>(a[0]), ai, nullptr, reinterpret_cast<VkDeviceMemory*>(a[3]));
    if (r == VK_SUCCESS) {
        auto& m = g_mem_agg[ai->memoryTypeIndex];
        m.n++, m.bytes += ai->allocationSize, m.live += ai->allocationSize;
        g_guest_bytes += ai->allocationSize;
        m.peak = std::max(m.peak, m.live), m.maxone = std::max<uint64_t>(m.maxone, ai->allocationSize);
        g_mem_live[*reinterpret_cast<VkDeviceMemory*>(a[3])] = {ai->memoryTypeIndex, ai->allocationSize};
        g_mem_log[*reinterpret_cast<VkDeviceMemory*>(a[3])] = g_mem_rows.size();
        g_mem_rows.push_back({since_oncreate_ms(), ai->memoryTypeIndex, ai->allocationSize, (VkDeviceMemory)ld<uint64_t>(a[3])});
    }
    return RES(r);
}
uint64_t sp_vkFreeMemory(uint64_t* a, void* f) {
    {
        std::lock_guard l(g_mu);
        auto it = g_mem_live.find((VkDeviceMemory)a[1]);
        if (it != g_mem_live.end()) { g_mem_agg[it->second.first].live -= it->second.second; g_guest_bytes -= it->second.second; g_mem_live.erase(it); }
        if (auto r = g_mem_log.find((VkDeviceMemory)a[1]); r != g_mem_log.end()) { mem_watch_forget(g_mem_rows[r->second].map); g_mem_log.erase(r); }
    }
    FWD(f, PFN_vkFreeMemory)(reinterpret_cast<VkDevice>(a[0]), (VkDeviceMemory)a[1], nullptr);
    return 0;
}

// ---------------------------------------------------------------- frames, capturas y memoria
using Clock = std::chrono::steady_clock;
std::vector<double> g_present_ms;          // instante de cada present (ms desde el primero)
Clock::time_point g_first_present{};
double g_first_present_since_start = -1;
std::string g_mem_samples;                 // una línea por captura (RSS, presupuesto)
double g_next_shot = 0;
std::string g_shot_name;                   // vk_shot(): captura pedida (bajo g_mu)
int g_shot_n = 0;
VkCommandPool g_cap_pool = VK_NULL_HANDLE;
uint32_t g_cap_family = ~0u;
VkSemaphore g_cap_sem = VK_NULL_HANDLE;
VkFence g_cap_fence = VK_NULL_HANDLE;
#ifdef _WIN32
VkCommandPool g_copy_pool = VK_NULL_HANDLE;   // copia virtual -> real (bajo g_sw_mu)
VkCommandBuffer g_copy_cb = VK_NULL_HANDLE;
uint32_t g_copy_family = ~0u;
#endif

std::string proc_status() {
#ifdef _WIN32
    return "";   // sin /proc en Windows; el presupuesto de memoria sigue por VK_EXT_memory_budget
#else
    std::ifstream f("/proc/self/status");
    std::string line, s;
    while (std::getline(f, line))
        if (line.rfind("VmRSS", 0) == 0 || line.rfind("VmHWM", 0) == 0) s += line.substr(0, 5) + " " + std::to_string(std::atol(line.c_str() + 6) / 1024) + " MB  ";
    return s;
#endif
}
bool query_memory_budget(VkPhysicalDeviceMemoryProperties2& properties) {
    auto f = instance_proc<PFN_vkGetPhysicalDeviceMemoryProperties2KHR>("vkGetPhysicalDeviceMemoryProperties2KHR");
    if (!f || !g_phys) return false;
    static const bool has = [] {
        auto e = instance_proc<PFN_vkEnumerateDeviceExtensionProperties>("vkEnumerateDeviceExtensionProperties");
        uint32_t n = 0;
        e(g_phys, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> v(n);
        e(g_phys, nullptr, &n, v.data());
        return has_ext(v, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    }();
    if (!has) return false;
    f(g_phys, &properties);
    return true;
}
std::string budget() {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT b{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &b};
    if (!query_memory_budget(p)) return "(sin presupuesto de memoria)";
    std::string s;
    for (uint32_t i = 0; i < p.memoryProperties.memoryHeapCount; i++)
        s += fmt("heap%u %s: uso %llu MB de %llu  ", i, (p.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) ? "VRAM" : "RAM",
                 (unsigned long long)(b.heapUsage[i] >> 20), (unsigned long long)(b.heapBudget[i] >> 20));
    return s;
}

// Copia la imagen del swapchain a un buffer antes de presentarla: el submit espera a los semáforos
// del present y el present espera al semáforo de la copia. Solo con save_png (el PC).
void capture(VkQueue q, VkPresentInfoKHR& info, double t_ms, const VkSemaphore* scaled_semaphore, bool virtual_image) {
    static bool stuck = false;   // una copia no terminó: su fence y su buffer siguen en uso
    if (stuck) return;
    const auto* pi = &info;
    VkSwapchainKHR sc = pi->pSwapchains[0];
    Swap sw;
    uint32_t fam;
    {
        std::lock_guard l(g_mu);
        if (!g_swaps.count(sc) || !g_queue_family.count(q)) return;
        sw = g_swaps[sc];
        fam = g_queue_family[q];
    }
    if (pi->pImageIndices[0] >= sw.images.size()) return;
    VkImage img = sw.images[pi->pImageIndices[0]];
    const auto size = virtual_image ? sw.render : sw.ext;
    const uint32_t w = size.width, h = size.height;
    const auto layout = virtual_image ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
#define DF(n) auto n = D<PFN_##n>(#n)
    DF(vkCreateCommandPool); DF(vkAllocateCommandBuffers); DF(vkBeginCommandBuffer); DF(vkEndCommandBuffer); DF(vkCmdPipelineBarrier);
    DF(vkCmdCopyImageToBuffer); DF(vkQueueSubmit); DF(vkWaitForFences); DF(vkResetFences); DF(vkCreateBuffer); DF(vkGetBufferMemoryRequirements);
    DF(vkAllocateMemory); DF(vkBindBufferMemory); DF(vkMapMemory); DF(vkDestroyBuffer); DF(vkFreeMemory); DF(vkCreateSemaphore); DF(vkCreateFence);
    DF(vkFreeCommandBuffers);
#undef DF
    if (fam != g_cap_family) {
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, fam};
        vkCreateCommandPool(g_dev, &pci, nullptr, &g_cap_pool);
        g_cap_family = fam;
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vkCreateSemaphore(g_dev, &si, nullptr, &g_cap_sem);
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vkCreateFence(g_dev, &fi, nullptr, &g_cap_fence);
    }
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = (VkDeviceSize)w * h * 4;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buf;
    if (vkCreateBuffer(g_dev, &bi, nullptr, &buf) != VK_SUCCESS) return;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(g_dev, buf, &mr);
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = ~0u;
    for (uint32_t i = 0; i < g_memprops.memoryTypeCount && type == ~0u; i++)
        if ((mr.memoryTypeBits >> i & 1) && (g_memprops.memoryTypes[i].propertyFlags & want) == want) type = i;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, type};
    VkDeviceMemory mem;
    if (type == ~0u || vkAllocateMemory(g_dev, &ai, nullptr, &mem) != VK_SUCCESS) { vkDestroyBuffer(g_dev, buf, nullptr); return; }
    vkBindBufferMemory(g_dev, buf, mem, 0);
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, g_cap_pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb;
    vkAllocateCommandBuffers(g_dev, &cai, &cb);
    VkCommandBufferBeginInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(cb, &cbi);
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b.oldLayout = layout;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    VkBufferImageCopy rg{};
    rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    rg.imageExtent = {w, h, 1};
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &rg);
    b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b.dstAccessMask = 0;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.newLayout = layout;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    vkEndCommandBuffer(cb);
    std::vector<VkPipelineStageFlags> stages(pi->waitSemaphoreCount, VK_PIPELINE_STAGE_TRANSFER_BIT);
    const VkSemaphore* signal = scaled_semaphore ? scaled_semaphore : &g_cap_sem;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, pi->waitSemaphoreCount, pi->pWaitSemaphores, stages.data(), 1, &cb, 1, signal};
    vkResetFences(g_dev, 1, &g_cap_fence);
    if (driver_call("vkQueueSubmit (captura)", vkQueueSubmit, q, 1, &si, g_cap_fence) == VK_SUCCESS) {
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = signal;
        if (const VkResult r = driver_call("vkWaitForFences (captura)", vkWaitForFences, g_dev, 1, &g_cap_fence, VK_TRUE, 5'000'000'000ull); r != VK_SUCCESS) {
            log(fmt("captura: la copia no terminó (%s); no se harán más", string_VkResult(r)));
            stuck = true;   // la GPU puede seguir usándolo todo: no se libera ni se reinicia el fence
            return;
        }
        void* p = nullptr;
        vkMapMemory(g_dev, mem, 0, VK_WHOLE_SIZE, 0, &p);
        std::vector<uint8_t> rgba(static_cast<uint8_t*>(p), static_cast<uint8_t*>(p) + (size_t)w * h * 4);
        bool bgr = sw.fmt == VK_FORMAT_B8G8R8A8_UNORM || sw.fmt == VK_FORMAT_B8G8R8A8_SRGB;
        for (size_t i = 0; i < rgba.size(); i += 4) {
            if (bgr) std::swap(rgba[i], rgba[i + 2]);
            rgba[i + 3] = 255;   // la ventana es opaca
        }
        std::string name;
        { std::lock_guard l(g_mu); name.swap(g_shot_name); }
        std::string path = name.empty() ? fmt("%s/captura_%02d_%06.0fms.png", g_out.c_str(), g_shot_n++, t_ms) : g_out + "/foto_" + name + ".png";
        g_plat->save_png(path, w, h, rgba.data());
        vlog(fmt("captura %s (%s)", path.c_str(), string_VkFormat(sw.fmt)));
    }
    vkFreeCommandBuffers(g_dev, g_cap_pool, 1, &cb);
    vkDestroyBuffer(g_dev, buf, nullptr);
    vkFreeMemory(g_dev, mem, nullptr);
}

#ifdef _WIN32
// Presenta un frame del juego con la swapchain VIRTUAL: adquiere una imagen real (recreando la
// swapchain real si hace falta), copia/escalea la virtual en la real y la presenta. Mientras la
// ventana está minimizada (o la swapchain real no está disponible) descarta el frame: consume
// los semáforos del juego y devuelve VK_SUCCESS, nunca OUT_OF_DATE (el juego no sabe recrear la
// swapchain y se colgaría en bucle). Devuelve false si la swapchain no es de esta capa.
// Con g_sw_mu tomado: aquí no se duerme, y solo swap_recreate espera sin plazo.
constexpr uint64_t kPresentTimeout = 1'000'000'000;   // ns; al vencer se descarta el cuadro y se vuelve a intentar en el siguiente
bool present_virtual(VkQueue q, void* f, const VkPresentInfoKHR* pi, bool& presented) {
    if (!pi || pi->swapchainCount != 1 || !pi->pSwapchains || !pi->pImageIndices) return false;
    VkSwapchainKHR sc = pi->pSwapchains[0];
    Swap* swp = nullptr;
    uint32_t fam = 0;
    {
        std::lock_guard l(g_mu);
        auto it = g_swaps.find(sc);
        if (it != g_swaps.end()) swp = &it->second;
        auto qf = g_queue_family.find(q);
        if (qf != g_queue_family.end()) fam = qf->second;
    }
    if (!swp) {
        if (!is_fake_swap(sc)) return false;
        // Swapchain ya destruida pero el juego presenta un frame: consumir sus semaforos.
        if (auto submit = D<PFN_vkQueueSubmit>("vkQueueSubmit")) {
            VkPipelineStageFlags top = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            if (pi->waitSemaphoreCount && pi->pWaitSemaphores) {
                std::vector<VkPipelineStageFlags> stg(pi->waitSemaphoreCount, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
                si.waitSemaphoreCount = pi->waitSemaphoreCount;
                si.pWaitSemaphores = pi->pWaitSemaphores;
                si.pWaitDstStageMask = stg.data();
                driver_call("vkQueueSubmit (descartar cuadro)", submit, q, 1, &si, VK_NULL_HANDLE);
            }
        }
        return true;
    }
    Swap& sw = *swp;
    if (pi->pImageIndices[0] >= sw.images.size()) return false;
    auto present_real = FWD(f, PFN_vkQueuePresentKHR);
    auto submit = D<PFN_vkQueueSubmit>("vkQueueSubmit");
    auto waitf = D<PFN_vkWaitForFences>("vkWaitForFences");
    auto resetf = D<PFN_vkResetFences>("vkResetFences");
    auto acquire = D<PFN_vkAcquireNextImageKHR>("vkAcquireNextImageKHR");
    // Descarta el frame consumiendo los semáforos que el juego pasó al present (o el de captura): así no quedan señalados para el siguiente.
    auto discard = [&]() {
        if (!submit) return;
        VkPipelineStageFlags top = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        if (!pi->waitSemaphoreCount) return;
        std::vector<VkPipelineStageFlags> stg(pi->waitSemaphoreCount, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
        si.waitSemaphoreCount = pi->waitSemaphoreCount;
        si.pWaitSemaphores = pi->pWaitSemaphores;
        si.pWaitDstStageMask = stg.data();
        driver_call("vkQueueSubmit (descartar cuadro)", submit, q, 1, &si, VK_NULL_HANDLE);
    };
    // Sin plazo cumplido no hay nada que recrear: la imagen real y el fence siguen pendientes y sirven para el siguiente cuadro.
    auto late = [&](const char* what, VkResult r) {
        if (first_time(fmt("present tarde %s %s", what, string_VkResult(r)))) {
            log(fmt("Vulkan: %s = %s al presentar; se descarta el cuadro", what, string_VkResult(r)));
            vlog(fmt("ERROR: %s = %s al presentar; se descarta el cuadro", what, string_VkResult(r)));
        }
        discard();
        g_rest = true;
        return true;
    };
    auto pause = [&]() {
        sw.need_recreate = true;
        if (!sw.waiting) {
            sw.waiting = true;
            log("ventana: presentación en espera (minimizada o swapchain real no disponible)");
        }
        g_rest = true;   // la espera, en sh<>: aquí pararía a los demás hilos que usan la cola
    };

    const bool minimized = window_minimized();
    if (minimized || !acquire || !submit) {
        discard();
        pause();
        return true;
    }
    // El submit de copia anterior tiene que haber terminado antes de reutilizar sus semáforos.
    if (sw.pending) {
        if (!waitf || !resetf) return late("vkWaitForFences", VK_ERROR_EXTENSION_NOT_PRESENT);
        copy_fence("esperando a que termine la copia");
        const VkResult wr = driver_call("vkWaitForFences (copia)", waitf, g_dev, 1, &sw.fence, VK_TRUE, kPresentTimeout);
        if (wr != VK_SUCCESS) {   // sigue en uso: ni se reinicia ni se reutiliza
            copy_fence(wr == VK_TIMEOUT ? "sin señalar al vencer el plazo" : "la espera falló");
            return late("vkWaitForFences", wr);
        }
        if (const VkResult rr = driver_call("vkResetFences (copia)", resetf, g_dev, 1, &sw.fence); rr != VK_SUCCESS) return late("vkResetFences", rr);
        copy_fence("libre");
        sw.pending = false;
    }
    if ((!sw.real || sw.need_recreate) && !swap_recreate(sw)) {
        discard();
        pause();
        return true;
    }
    // Adquirir la imagen real; si el driver dice que la swapchain ya no vale, recrearla y reintentar.
    uint32_t ri = 0;
    VkResult ar = VK_ERROR_OUT_OF_DATE_KHR;
    for (int attempt = 0; attempt < 2; attempt++) {
        ar = driver_call("vkAcquireNextImageKHR (real)", acquire, g_dev, sw.real, kPresentTimeout, sw.acq_sem, VK_NULL_HANDLE, &ri);
        if (ar == VK_SUCCESS || ar == VK_SUBOPTIMAL_KHR) break;
        if (ar != VK_ERROR_OUT_OF_DATE_KHR || attempt || !swap_recreate(sw)) break;
    }
    if (ar == VK_TIMEOUT || ar == VK_NOT_READY) return late("vkAcquireNextImageKHR", ar);   // no señalará acq_sem
    if ((ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) || ri >= sw.rimages.size() || ri >= sw.copy_sems.size()) {
        if (first_time(fmt("acquire real falla %s", string_VkResult(ar))))
            vlog(fmt("swapchain real: vkAcquireNextImageKHR = %s; se descarta el frame", string_VkResult(ar)));
        discard();
        pause();
        return true;
    }
    if (ar == VK_SUBOPTIMAL_KHR) sw.need_recreate = true;
    #define DF(n) auto n = D<PFN_##n>(#n)
    DF(vkCreateCommandPool); DF(vkDestroyCommandPool); DF(vkAllocateCommandBuffers); DF(vkResetCommandBuffer);
    DF(vkBeginCommandBuffer); DF(vkEndCommandBuffer); DF(vkCmdPipelineBarrier); DF(vkCmdCopyImage); DF(vkCmdBlitImage);
    #undef DF
    const bool resize = sw.render.width != sw.ext.width || sw.render.height != sw.ext.height;
    if (!vkBeginCommandBuffer || !vkResetCommandBuffer || !vkEndCommandBuffer || !vkCmdPipelineBarrier || !vkCmdCopyImage ||
        (resize && !vkCmdBlitImage)) {
        discard();
        pause();
        return true;
    }
    if (fam != g_copy_family) {
        if (g_copy_pool) {
            if (vkDestroyCommandPool) vkDestroyCommandPool(g_dev, g_copy_pool, nullptr);
            g_copy_pool = VK_NULL_HANDLE, g_copy_cb = VK_NULL_HANDLE, g_copy_family = ~0u;
        }
        if (vkCreateCommandPool) {
            VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, fam};
            if (vkCreateCommandPool(g_dev, &pci, nullptr, &g_copy_pool) == VK_SUCCESS) {
                VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, g_copy_pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
                if (vkAllocateCommandBuffers && vkAllocateCommandBuffers(g_dev, &cai, &g_copy_cb) == VK_SUCCESS) g_copy_family = fam;
            }
        }
    }
    if (!g_copy_pool || !g_copy_cb) {
        discard();
        pause();
        return true;
    }
    VkCommandBuffer cb = g_copy_cb;
    vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(cb, &cbi);
    const VkImage vi = sw.images[pi->pImageIndices[0]];
    const VkImage ri_img = sw.rimages[ri];
    const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier vb{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    vb.srcAccessMask = 0;
    vb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vb.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vb.srcQueueFamilyIndex = vb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    vb.image = vi;
    vb.subresourceRange = whole;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &vb);
    VkImageMemoryBarrier rb = vb;
    rb.srcAccessMask = 0;
    rb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    rb.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    rb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    rb.image = ri_img;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &rb);
    if (!resize) {
        VkImageCopy rc{};
        rc.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        rc.dstSubresource = rc.srcSubresource;
        rc.extent = {sw.render.width, sw.render.height, 1};
        vkCmdCopyImage(cb, vi, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, ri_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rc);
    } else if (sw.can_blit) {
        VkImageBlit rb2{};
        rb2.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        rb2.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        rb2.srcOffsets[1] = {(int32_t)sw.render.width, (int32_t)sw.render.height, 1};
        rb2.dstOffsets[1] = {(int32_t)sw.ext.width, (int32_t)sw.ext.height, 1};
        vkCmdBlitImage(cb, vi, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, ri_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rb2, VK_FILTER_LINEAR);
    } else {
        VkImageCopy rc{};
        rc.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        rc.dstSubresource = rc.srcSubresource;
        rc.extent = {std::min(sw.render.width, sw.ext.width), std::min(sw.render.height, sw.ext.height), 1};
        vkCmdCopyImage(cb, vi, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, ri_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rc);
    }
    vb.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vb.dstAccessMask = 0;
    vb.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &vb);
    rb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    rb.dstAccessMask = 0;
    rb.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    rb.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &rb);
    vkEndCommandBuffer(cb);
    // Esperas: los semáforos del render del juego (o g_cap_sem si hubo captura) y el acquire real.
    std::vector<VkSemaphore> waits;
    std::vector<VkPipelineStageFlags> stg;
    for (uint32_t i = 0; i < pi->waitSemaphoreCount; i++) {
        waits.push_back(pi->pWaitSemaphores[i]);
        stg.push_back(VK_PIPELINE_STAGE_TRANSFER_BIT);
    }
    waits.push_back(sw.acq_sem);
    stg.push_back(VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = (uint32_t)waits.size();
    si.pWaitSemaphores = waits.data();
    si.pWaitDstStageMask = stg.data();
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &sw.copy_sems[ri];
    VkResult sr = driver_call("vkQueueSubmit (copia)", submit, q, 1, &si, sw.fence);
    if (sr != VK_SUCCESS) {
        if (first_time(fmt("submit copia falla %s", string_VkResult(sr))))
            log(fmt("Vulkan: submit de la copia virtual->real = %s; se descarta el frame", string_VkResult(sr)));
        discard();
        pause();
        return true;
    }
    sw.pending = true;
    copy_fence("enviado con la copia, sin comprobar aún");
    VkPresentInfoKHR rp{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    rp.waitSemaphoreCount = 1;
    rp.pWaitSemaphores = &sw.copy_sems[ri];
    rp.swapchainCount = 1;
    rp.pSwapchains = &sw.real;
    rp.pImageIndices = &ri;
    VkResult pr = driver_call("vkQueuePresentKHR (real)", present_real, q, &rp);
    if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR || pr == VK_ERROR_SURFACE_LOST_KHR) {
        sw.need_recreate = true;
        if (first_time(fmt("present real %s", string_VkResult(pr)))) vlog(fmt("present real = %s; se recreará la swapchain", string_VkResult(pr)));
    } else if (pr != VK_SUCCESS && first_time(fmt("present real error %s", string_VkResult(pr)))) {
        vlog(fmt("present real = %s", string_VkResult(pr)));
    }
    if (sw.waiting) {
        sw.waiting = false;
        log("ventana: presentación reanudada");
    }
    presented = pr == VK_SUCCESS || pr == VK_SUBOPTIMAL_KHR;
    return true;
}

#endif

bool prepare_render_change(VkSwapchainKHR handle, VkExtent2D pixels) {
    const auto real = surface_extent(g_real_caps, pixels);
    const int requested = g_render_request.load();
    if (requested < 0 || !real.width || !real.height) return false;
    if (g_render_recreating) {
        if (g_render_ready != handle) return !g_render_ready;
        finish_render_change(g_render_failure);
        return false;
    }
    Swap swap;
    {
        std::lock_guard lock(g_mu);
        if (auto it = g_swaps.find(handle); it != g_swaps.end()) swap = it->second;
        else return false;
    }
    // En Wayland se espera a que se aplique el cambio de SDL. En X11 el driver ya puede
    // confirmar el tamaño nuevo mientras todavía se presenta la swapchain anterior.
    if (!same_extent(real, swap.ext) && g_real_caps.currentExtent.width == UINT32_MAX) return false;
    swap.ext = real;
    VkExtent2D render{};
    const float scale = g_plat->render_target(real.width, real.height, &render.width, &render.height, requested);
    const bool recreate = !same_extent(render, swap.render);
    if (recreate && !same_extent(render, real)) {
        uint32_t family;
        const char* reason = scale_supported(swap.create, render, family);
        if (!reason) {
            g_prepared_render.extent = render;
            g_prepared_render.format = swap.create.imageFormat;
            g_prepared_render.usage = scaled_image_info(swap.create, render).usage;
            const auto result = allocate_scaled_images(g_dev, swap.create, render, static_cast<uint32_t>(swap.images.size()), g_prepared_render.swap);
            reason = result == VK_SUCCESS ? check_render_memory(swap, render) : string_VkResult(result);
        }
        if (reason) {
            finish_render_change(reason);
            return false;
        }
    }
    g_use_configured_render = requested;
    g_render_recreating = recreate;
    if (g_render_recreating) {
        if (g_plat->render_size) g_plat->render_size(pixels.width, pixels.height, render.width, render.height);
        if (g_plat->request_surface_resize) g_plat->request_surface_resize();
    } else {
        g_fixed_scene_scale = scale;
        finish_render_change(nullptr);
    }
    return false;
}

uint64_t sp_vkQueuePresentKHR(uint64_t* a, void* f) {
    auto* pi = reinterpret_cast<const VkPresentInfoKHR*>(a[1]);
    VkPresentInfoKHR info = *pi;
    auto now = Clock::now();
    double t;
    bool shot = false;
    {
        std::lock_guard l(g_mu);
        if (g_present_ms.empty()) {
            g_first_present = now;
            g_first_present_since_start = since_oncreate_ms();
            vlog(fmt("PRIMER vkQueuePresentKHR (%u swapchain, %u semáforos) a los %.1f ms de onCreate", pi->swapchainCount, pi->waitSemaphoreCount,
                     g_first_present_since_start));
            log(fmt("primer vkQueuePresentKHR a los %.1f ms de onCreate", g_first_present_since_start));
        }
        t = std::chrono::duration<double, std::milli>(now - g_first_present).count();
        g_present_ms.push_back(t);
        const char* ev = std::getenv("PB3_SHOT_EVERY");
        double every = ev ? std::atof(ev) * 1000 : 5000;
        if (t >= g_next_shot && g_plat && g_plat->save_png && pi->swapchainCount == 1) { shot = true; g_next_shot = t + every; }
        if (!g_shot_name.empty() && g_plat && g_plat->save_png) shot = true;
    }
    peek(t);
    mem_watch_present(t);
    dump_present(reinterpret_cast<VkQueue>(a[0]), t);
    tex_swap_present(reinterpret_cast<VkQueue>(a[0]));
#ifndef _WIN32
    RenderImage* scaled = nullptr;
    if (have_scaled_swaps() && info.swapchainCount == 1) {
        scaled = scaled_image(info.pSwapchains[0], info.pImageIndices[0]);
        if (scaled) {
            const VkResult result = submit_scaled_present(reinterpret_cast<VkQueue>(a[0]), info, *scaled);
            if (result != VK_SUCCESS) return RES(result);
        }
    }
    if (shot && info.swapchainCount == 1)
        capture(reinterpret_cast<VkQueue>(a[0]), info, t, scaled ? &scaled->captured : nullptr, false);
#else
    if (shot && info.swapchainCount == 1) capture(reinterpret_cast<VkQueue>(a[0]), info, t, nullptr, true);
#endif
    if (shot) {
        std::string m = fmt("t=%7.1f s  frame %zu  ", t / 1000, g_present_ms.size()) + proc_status() + budget();
        std::lock_guard l(g_mu);
        g_mem_samples += m + "\n";
    }
    if (info.pNext) strip_android("vkQueuePresentKHR", &info);
#ifndef _WIN32
    VkSwapchainPresentFenceInfoEXT fence{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT};
    if (scaled) {
        fence.pNext = info.pNext;
        fence.swapchainCount = 1;
        fence.pFences = &scaled->presented;
        info.pNext = &fence;
    }
    const VkResult result = FWD(f, PFN_vkQueuePresentKHR)(reinterpret_cast<VkQueue>(a[0]), &info);
    if (scaled) {
        // WSI también encola la espera cuando rechaza una presentación por el estado de la superficie.
        scaled->present_pending = result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR ||
                                  result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR ||
                                  result == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT;
    }
    const bool presented = result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
#else
    bool presented = false;
    const bool virtual_swap = present_virtual(reinterpret_cast<VkQueue>(a[0]), f, &info, presented);
    const VkResult result = virtual_swap ? VK_SUCCESS : FWD(f, PFN_vkQueuePresentKHR)(reinterpret_cast<VkQueue>(a[0]), &info);
#endif
    if (presented) g_presented.fetch_add(1, std::memory_order_relaxed);
    if (may_scale_swapchain() && presented) {
        const auto pixels = window_extent();
        if (info.swapchainCount == 1 && prepare_render_change(info.pSwapchains[0], pixels))
            return RES(VK_SUBOPTIMAL_KHR);
#ifndef _WIN32
        // Wayland puede presentar el búfer anterior después de redimensionar la ventana.
        if (pixels.width && pixels.height && pack_extent(pixels) != g_present_extent.load(std::memory_order_relaxed))
            return RES(VK_SUBOPTIMAL_KHR);
#endif
    }
    return RES(result);
}

// ---------------------------------------------------------------- la tabla
// X(nombre, índice de pAllocator o -1, devuelve VkResult, tratamiento especial o NO)
#define SP(n) sp_##n
#define NO nullptr
#define VK_LIST(X)                                                                                      \
    X(vkEnumerateInstanceVersion, -1, 1, SP(vkEnumerateInstanceVersion))                               \
    X(vkEnumerateInstanceExtensionProperties, -1, 1, SP(vkEnumerateInstanceExtensionProperties))       \
    X(vkEnumerateInstanceLayerProperties, -1, 1, SP(vkEnumerateInstanceLayerProperties))               \
    X(vkCreateInstance, 1, 1, SP(vkCreateInstance))                                                    \
    X(vkGetInstanceProcAddr, -1, 0, SP(vkGetInstanceProcAddr))                                         \
    X(vkGetDeviceProcAddr, -1, 0, SP(vkGetDeviceProcAddr))                                             \
    X(vkEnumeratePhysicalDevices, -1, 1, SP(vkEnumeratePhysicalDevices))                               \
    X(vkGetPhysicalDeviceProperties, -1, 0, SP(vkGetPhysicalDeviceProperties))                         \
    X(vkGetPhysicalDeviceFeatures, -1, 0, SP(vkGetPhysicalDeviceFeatures))                             \
    X(vkGetPhysicalDeviceMemoryProperties, -1, 0, SP(vkGetPhysicalDeviceMemoryProperties))             \
    X(vkGetPhysicalDeviceQueueFamilyProperties, -1, 0, SP(vkGetPhysicalDeviceQueueFamilyProperties))   \
    X(vkGetPhysicalDeviceFormatProperties, -1, 0, SP(vkGetPhysicalDeviceFormatProperties))             \
    X(vkEnumerateDeviceExtensionProperties, -1, 1, SP(vkEnumerateDeviceExtensionProperties))           \
    X(vkCreateDevice, 2, 1, SP(vkCreateDevice))                                                        \
    X(vkGetDeviceQueue, -1, 0, SP(vkGetDeviceQueue))                                                   \
    X(vkDeviceWaitIdle, -1, 1, NO)                                                                     \
    X(vkDestroyDevice, 1, 0, NO)                                                                       \
    X(vkDestroyInstance, 1, 0, NO)                                                                     \
    X(vkCreateAndroidSurfaceKHR, 2, 1, SP(vkCreateAndroidSurfaceKHR))                                  \
    X(vkDestroySurfaceKHR, 2, 0, NO)                                                                   \
    X(vkGetPhysicalDeviceSurfaceSupportKHR, -1, 1, SP(vkGetPhysicalDeviceSurfaceSupportKHR))           \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR, -1, 1, SP(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)) \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR, -1, 1, SP(vkGetPhysicalDeviceSurfaceFormatsKHR))           \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR, -1, 1, SP(vkGetPhysicalDeviceSurfacePresentModesKHR)) \
    X(vkCreateSwapchainKHR, 2, 1, SP(vkCreateSwapchainKHR))                                            \
    X(vkDestroySwapchainKHR, 2, 0, SP(vkDestroySwapchainKHR))                                          \
    X(vkGetSwapchainImagesKHR, -1, 1, SP(vkGetSwapchainImagesKHR))                                     \
    X(vkAcquireNextImageKHR, -1, 1, SP(vkAcquireNextImageKHR))                                         \
    X(vkQueuePresentKHR, -1, 1, SP(vkQueuePresentKHR))                                                 \
    X(vkGetRefreshCycleDurationGOOGLE, -1, 1, NO)                                                      \
    X(vkGetPastPresentationTimingGOOGLE, -1, 1, NO)                                                    \
    X(vkAllocateMemory, 2, 1, SP(vkAllocateMemory))                                                    \
    X(vkFreeMemory, 2, 0, SP(vkFreeMemory))                                                            \
    X(vkMapMemory, -1, 1, SP(vkMapMemory))                                                                    \
    X(vkUnmapMemory, -1, 0, SP(vkUnmapMemory))                                                                  \
    X(vkFlushMappedMemoryRanges, -1, 1, NO)                                                            \
    X(vkInvalidateMappedMemoryRanges, -1, 1, NO)                                                       \
    X(vkCreateBuffer, 2, 1, SP(vkCreateBuffer))                                                                  \
    X(vkDestroyBuffer, 2, 0, SP(vkDestroyBuffer))                                                                 \
    X(vkCreateImage, 2, 1, SP(vkCreateImage))                                                          \
    X(vkDestroyImage, 2, 0, SP(vkDestroyImage))                                                        \
    X(vkCreateImageView, 2, 1, SP(vkCreateImageView))                                                  \
    X(vkDestroyImageView, 2, 0, SP(vkDestroyImageView))                                                                    \
    X(vkCreateSampler, 2, 1, NO)                                                                       \
    X(vkDestroySampler, 2, 0, NO)                                                                      \
    X(vkCreateFramebuffer, 2, 1, SP(vkCreateFramebuffer))                                              \
    X(vkDestroyFramebuffer, 2, 0, SP(vkDestroyFramebuffer))                                                                  \
    X(vkCreateRenderPass, 2, 1, SP(vkCreateRenderPass))                                                \
    X(vkDestroyRenderPass, 2, 0, SP(vkDestroyRenderPass))                                                                   \
    X(vkCreateShaderModule, 2, 1, SP(vkCreateShaderModule))                                            \
    X(vkDestroyShaderModule, 2, 0, NO)                                                                 \
    X(vkBindBufferMemory, -1, 1, SP(vkBindBufferMemory))                                                             \
    X(vkBindImageMemory, -1, 1, NO)                                                                    \
    X(vkGetBufferMemoryRequirements, -1, 0, SP(vkGetBufferMemoryRequirements))                                                  \
    X(vkGetImageMemoryRequirements, -1, 0, NO)                                                         \
    X(vkCreatePipelineCache, 2, 1, NO)                                                                 \
    X(vkDestroyPipelineCache, 2, 0, NO)                                                                \
    X(vkGetPipelineCacheData, -1, 1, NO)                                                               \
    X(vkCreatePipelineLayout, 2, 1, NO)                                                                \
    X(vkDestroyPipelineLayout, 2, 0, NO)                                                               \
    X(vkCreateGraphicsPipelines, 4, 1, SP(vkCreateGraphicsPipelines))                                  \
    X(vkCreateComputePipelines, 4, 1, NO)                                                              \
    X(vkDestroyPipeline, 2, 0, NO)                                                                     \
    X(vkCreateDescriptorSetLayout, 2, 1, NO)                                                           \
    X(vkDestroyDescriptorSetLayout, 2, 0, NO)                                                          \
    X(vkCreateDescriptorPool, 2, 1, NO)                                                                \
    X(vkDestroyDescriptorPool, 2, 0, NO)                                                               \
    X(vkResetDescriptorPool, -1, 1, NO)                                                                \
    X(vkAllocateDescriptorSets, -1, 1, NO)                                                             \
    X(vkFreeDescriptorSets, -1, 1, NO)                                                                 \
    X(vkUpdateDescriptorSets, -1, 0, NO)                                                               \
    X(vkCreateCommandPool, 2, 1, NO)                                                                   \
    X(vkDestroyCommandPool, 2, 0, NO)                                                                  \
    X(vkResetCommandPool, -1, 1, NO)                                                                   \
    X(vkAllocateCommandBuffers, -1, 1, NO)                                                             \
    X(vkFreeCommandBuffers, -1, 0, NO)                                                                 \
    X(vkBeginCommandBuffer, -1, 1, SP(vkBeginCommandBuffer))                                                                 \
    X(vkEndCommandBuffer, -1, 1, NO)                                                                   \
    X(vkResetCommandBuffer, -1, 1, NO)                                                                 \
    X(vkCmdBeginRenderPass, -1, 0, SP(vkCmdBeginRenderPass))                                           \
    X(vkCmdNextSubpass, -1, 0, NO)                                                                     \
    X(vkCmdEndRenderPass, -1, 0, SP(vkCmdEndRenderPass))                                               \
    X(vkCmdBindPipeline, -1, 0, SP(vkCmdBindPipeline))                                                 \
    X(vkCmdBindDescriptorSets, -1, 0, SP(vkCmdBindDescriptorSets))                                                              \
    X(vkCmdBindIndexBuffer, -1, 0, NO)                                                                 \
    X(vkCmdBindVertexBuffers, -1, 0, NO)                                                               \
    X(vkCmdDraw, -1, 0, SP(vkCmdDraw))                                                                 \
    X(vkCmdDrawIndexed, -1, 0, SP(vkCmdDrawIndexed))                                                   \
    X(vkCmdDrawIndexedIndirect, -1, 0, SP(vkCmdDrawIndexedIndirect))                                   \
    X(vkCmdDispatch, -1, 0, SP(vkCmdDispatch))                                                         \
    X(vkCmdSetViewport, -1, 0, NO)                                                                     \
    X(vkCmdSetScissor, -1, 0, NO)                                                                      \
    X(vkCmdPushConstants, -1, 0, SP(vkCmdPushConstants))                                               \
    X(vkCmdPipelineBarrier, -1, 0, SP(vkCmdPipelineBarrier))                                           \
    X(vkCmdCopyBuffer, -1, 0, SP(vkCmdCopyBuffer))                                                     \
    X(vkCmdCopyBufferToImage, -1, 0, SP(vkCmdCopyBufferToImage))                                       \
    X(vkCmdCopyImage, -1, 0, SP(vkCmdCopyImage))                                                       \
    X(vkCmdCopyImageToBuffer, -1, 0, SP(vkCmdCopyImageToBuffer))                                       \
    X(vkCmdBlitImage, -1, 0, SP(vkCmdBlitImage))                                                       \
    X(vkCmdClearColorImage, -1, 0, NO)                                                                 \
    X(vkCmdClearDepthStencilImage, -1, 0, NO)                                                          \
    X(vkCmdFillBuffer, -1, 0, NO)                                                                      \
    X(vkCmdResetQueryPool, -1, 0, NO)                                                                  \
    X(vkCmdWriteTimestamp, -1, 0, NO)                                                                  \
    X(vkCreateFence, 2, 1, NO)                                                                         \
    X(vkDestroyFence, 2, 0, NO)                                                                        \
    X(vkResetFences, -1, 1, NO)                                                                        \
    X(vkWaitForFences, -1, 1, NO)                                                                      \
    X(vkGetFenceStatus, -1, 1, NO)                                                                     \
    X(vkCreateSemaphore, 2, 1, NO)                                                                     \
    X(vkDestroySemaphore, 2, 0, NO)                                                                    \
    X(vkQueueSubmit, -1, 1, SP(vkQueueSubmit))                                                         \
    X(vkQueueWaitIdle, -1, 1, NO)                                                                      \
    X(vkCreateQueryPool, 2, 1, NO)                                                                     \
    X(vkDestroyQueryPool, 2, 0, NO)                                                                    \
    X(vkGetQueryPoolResults, -1, 1, NO)

#define ENTRY(n, al, res, sp) {#n, al, res, sp},
Entry g_e[] = {VK_LIST(ENTRY)};
#undef ENTRY
constexpr size_t kN = sizeof(g_e) / sizeof(g_e[0]);
template <size_t... I> constexpr std::array<Shim, sizeof...(I)> make_shims(std::index_sequence<I...>) { return {sh<(int)I>...}; }
const std::array<Shim, kN> g_shims = make_shims(std::make_index_sequence<kN>{});
int find_entry(const std::string& n) {
    for (size_t i = 0; i < kN; i++) if (n == g_e[i].name) return (int)i;
    return -1;
}

uint64_t proc_addr(const char* who, uint64_t handle_arg, const std::string& n, bool device) {
    int i = find_entry(n);
    void* r = nullptr;
    if (fake_mode()) r = (n.rfind("vkEnumerateInstance", 0) == 0 || n == "vkCreateInstance" || n == "vkGetInstanceProcAddr") ? (void*)1 : nullptr;
    else if (device && g_gdpa) r = reinterpret_cast<void*>(g_gdpa(reinterpret_cast<VkDevice>(handle_arg), n.c_str()));
    else if (!device && g_gipa) r = reinterpret_cast<void*>(g_gipa(reinterpret_cast<VkInstance>(handle_arg), n.c_str()));
    uint64_t h = (i >= 0 && r) ? register_handle(n, g_shims[i]) : 0;
    if (first_time(std::string(who) + " " + n))
        vlog(fmt("%s(%s) = %s", who, n.c_str(), h ? "ranura de shim" : i < 0 ? "NULL (sin shim en la tabla)" : "NULL (el driver no la tiene)"));
    return h;
}

}  // namespace

// ---------------------------------------------------------------- API
Shim find_vulkan_shim(const std::string& n) {
    int i = find_entry(n);
    return i < 0 ? nullptr : g_shims[i];
}

// dlsym(libvulkan, "vk..."): una ranura de shim si la función está en la tabla y en libvulkan.
uint64_t vk_dlsym(const std::string& n) {
    int i = find_entry(n);
    if (i < 0) return 0;
    if (!fake_mode() && (!g_lib || !dlsym(g_lib, n.c_str()))) return 0;
    return register_handle(n, g_shims[i]);
}

void vk_load() {
    if (fake_mode() || g_lib) return;
    // ASTC: RADV (GFX10.3, sin ASTC en hardware) lo emula con vk_require_astc (M2 9a), que tiene que
    // estar antes de que se cargue el driver. Si las convierte la capa (M6), no hace falta.
    if (tex_mode() == TEX_DRIVER) setenv("vk_require_astc", "true", 0);
#ifdef __ANDROID__
    g_lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
#elif defined(_WIN32)
    // Windows: el cargador de Vulkan del sistema (vulkan-1.dll); sin selector de drivers de Mesa.
    g_lib = dlopen("vulkan-1.dll", RTLD_NOW | RTLD_LOCAL);
#else
    g_lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
#endif
    if (!g_lib) { log(std::string("no se pudo cargar libvulkan: ") + dlerror()); return; }
    g_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(g_lib, "vkGetInstanceProcAddr"));
}
void* vk_real_proc(uint64_t instance, const char* name) {
    return g_gipa ? reinterpret_cast<void*>(g_gipa(reinterpret_cast<VkInstance>(instance), name)) : nullptr;
}
void set_vk_platform(const VkPlatform* p) {
    g_plat = p;
    if (p && p->window_size && p->render_target) {
        g_use_configured_render = p->render_configured;
        const auto real = window_extent();
        VkExtent2D render;
        if (real.width && real.height)
            g_fixed_scene_scale = p->render_target(real.width, real.height, &render.width, &render.height, g_use_configured_render);
    }
}
float vk_fixed_scene_scale() { return g_fixed_scene_scale; }
void vk_request_render(bool configured) {
    if (!may_scale_swapchain()) return;
    int idle = -1;
    g_render_request.compare_exchange_strong(idle, configured);
}
bool vk_take_swap_extent(uint32_t& w, uint32_t& h) {
    if (!t_swap_extent.width) return false;
    w = t_swap_extent.width;
    h = t_swap_extent.height;
    t_swap_extent = {};
    return true;
}
void vk_tex_swap() { g_tex_swap = true; }
void vk_set_out(const std::string& dir) {
    g_out = dir;
    if (!fake_mode() && !g_log) g_log = std::fopen((dir + "/vulkan.txt").c_str(), "w");
}
void vk_shot(const std::string& name) {
    std::lock_guard l(g_mu);
    g_shot_name = name;
}
size_t vk_frames() {
    std::lock_guard l(g_mu);
    return g_present_ms.size();
}

void vk_stall_closing() {
    if (g_out.empty() || !g_presented || watch_looper_alive()) return;
    report_stall(fmt("al cerrar, el hilo del juego sigue ocupado, tras %llu cuadros", (unsigned long long)g_presented.load()), 0);
}

// Resumen al final: tiempos de frame, memoria, decisiones del juego, llamadas y validación.
void vk_report() {
    if (fake_mode() || g_out.empty()) return;
    std::lock_guard l(g_mu);
    std::ofstream o(g_out + "/frames.txt");
    size_t n = g_present_ms.size();
    o << "frames presentados: " << n << "\n";
#ifdef _WIN32
    if (int rc = g_sw_recreates.load()) o << "swapchain real recreada " << rc << " veces\n";
#endif
    if (n) o << fmt("primer present a los %.1f ms de onCreate\n", g_first_present_since_start);
    if (n > 1) {
        std::vector<double> d;
        for (size_t i = 1; i < n; i++) d.push_back(g_present_ms[i] - g_present_ms[i - 1]);
        double sum = 0;
        for (double x : d) sum += x;
        std::vector<double> s = d;
        std::sort(s.begin(), s.end());
        auto pct = [&](double p) { return s[std::min(s.size() - 1, (size_t)(p * (s.size() - 1) + 0.5))]; };
        o << fmt("duración %.1f s, media %.2f ms (%.1f fps), p50 %.2f, p95 %.2f, p99 %.2f, máx %.2f ms\n", g_present_ms.back() / 1000, sum / d.size(),
                 1000.0 * d.size() / sum, pct(0.5), pct(0.95), pct(0.99), s.back());
        o << "frames en cada segundo:";
        for (int sec = 0; sec <= (int)(g_present_ms.back() / 1000); sec++)
            o << " " << std::count_if(g_present_ms.begin(), g_present_ms.end(), [&](double t) { return (int)(t / 1000) == sec; });
        o << "\n";
        std::ofstream fd(g_out + "/frame_ms.tsv");
        for (size_t i = 1; i < n; i++) fd << fmt("%.3f\t%.3f\n", g_present_ms[i], d[i - 1]);
    }
    o << "\n## memoria (en cada captura)\n" << g_mem_samples << "al final: " << proc_status() << budget() << "\n";
    o << "\n## memoria Vulkan por tipo (vkAllocateMemory)\n";
    if (g_scaled_peak) o << "pico de imágenes de escala (bytes): " << g_scaled_peak << "\n";
    for (auto& [t, m] : g_mem_agg)
        o << fmt("tipo %u (%s): %llu asignaciones, %llu MB en total, pico vivo %llu MB, viva al final %llu MB, la mayor %llu KB\n", t,
                 t < g_memprops.memoryTypeCount ? string_VkMemoryPropertyFlags(g_memprops.memoryTypes[t].propertyFlags).c_str() : "?",
                 (unsigned long long)m.n, (unsigned long long)(m.bytes >> 20), (unsigned long long)(m.peak >> 20), (unsigned long long)(m.live >> 20),
                 (unsigned long long)(m.maxone >> 10));
    mem_report();
    if (tex_mode() != TEX_DRIVER) o << "\n## texturas ASTC convertidas\n" << tex_report() << "\n";
    o << "\n## imágenes por formato (vkCreateImage)\n";
    for (auto& [f, g] : g_img_agg) {
        o << fmt("%s: %llu, %llu MB (la mayor %llu MB), usage %s\n", string_VkFormat(f), (unsigned long long)g.n, (unsigned long long)(g.bytes >> 20), (unsigned long long)(g.maxone >> 20), string_VkImageUsageFlags(g.usage).c_str());
        for (auto& sh : g.shapes) o << "    " << sh << "\n";
    }
    o << "\n## llamadas por función\n";
    std::vector<std::pair<uint64_t, const char*>> calls;
    for (auto& e : g_e) if (e.calls) calls.push_back({e.calls.load(), e.name});
    std::sort(calls.rbegin(), calls.rend());
    for (auto& [k, nm] : calls) o << fmt("%10llu  %s\n", (unsigned long long)k, nm);
    std::lock_guard<std::mutex> lv(g_val_mu);
    if (!g_val_count.empty()) {
        std::ofstream v(g_out + "/validacion_resumen.txt");
        for (auto& [k, c] : g_val_count) v << c << "\t" << k << "\n";
    }
}

void set_stop_hook(void (*hook)(const std::string& what, const std::string& dump)) { g_stop = hook; }

#include "vk_prepare.inc"

}  // namespace rt::android

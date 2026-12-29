// android.cpp — APIs de Android falsas, compartidas por el PC y el oráculo del teléfono.
// Ver android.hpp para la configuración fija del dispositivo.
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "android.hpp"

namespace rt {
uint64_t export_addr(const std::string& name);   // loader (PC) / oracle (teléfono): relativa a g_base
}

namespace rt::android {

Shim find_looper_shim(const std::string& n);   // looper.cpp
Shim find_vulkan_shim(const std::string& n);   // vulkan.cpp
Shim find_opensl_shim(const std::string& n);   // opensl.cpp

namespace {

Paths g_paths;
std::mutex g_mu;

// Objetos opacos: memoria del anfitrión con nombre en la traza.
template <class T> T* make_obj(const std::string& name) {
    T* p = new T();
    trace_object(reinterpret_cast<uint64_t>(p), sizeof(T), name);
    return p;
}

// ---------------------------------------------------------------- AAssetManager (solo lectura)
struct AssetManager { int dummy; };
struct Asset { int fd; int64_t size, pos; };
AssetManager* g_am = nullptr;
int g_asset_n = 0;

void sh_AAssetManager_fromJava(Ctx* c) {
    std::lock_guard<std::mutex> l(g_mu);
    if (!g_am) g_am = make_obj<AssetManager>("AAssetManager");
    retp(c, g_am);
}
// AAsset* AAssetManager_open(AAssetManager*, const char* filename, int mode)
void sh_AAssetManager_open(Ctx* c) {
    std::string name = cstr(X(c, 1));
    if (name.find("..") != std::string::npos) { retp(c, nullptr); return; }   // el APK no tiene rutas así
    while (!name.empty() && name[0] == '/') name.erase(0, 1);
    int fd = open((g_paths.assets + "/" + name).c_str(), O_RDONLY | O_CLOEXEC);
    struct stat sb;
    if (fd < 0 || fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode)) {
        if (fd >= 0) close(fd);
        retp(c, nullptr);
        return;
    }
    std::lock_guard<std::mutex> l(g_mu);
    Asset* a = make_obj<Asset>("AAsset#" + std::to_string(g_asset_n++) + ":" + name);
    *a = {fd, (int64_t)sb.st_size, 0};
    retp(c, a);
}
void sh_AAsset_read(Ctx* c) {   // int AAsset_read(AAsset*, void* buf, size_t count)
    Asset* a = P<Asset>(c, 0);
    int64_t n = std::min<int64_t>((int64_t)X(c, 2), a->size - a->pos);
    if (n <= 0) { ret(c, 0); return; }
    ssize_t r = pread(a->fd, P<void>(c, 1), (size_t)n, a->pos);
    if (r > 0) a->pos += r;
    ret(c, (uint32_t)(int32_t)(r < 0 ? -1 : r));
}
void sh_AAsset_seek64(Ctx* c) {   // off64_t AAsset_seek64(AAsset*, off64_t offset, int whence)
    Asset* a = P<Asset>(c, 0);
    int64_t off = (int64_t)X(c, 1), base = 0;
    int w = (int)X(c, 2);
    if (w == SEEK_CUR) base = a->pos;
    else if (w == SEEK_END) base = a->size;
    else if (w != SEEK_SET) { ret(c, (uint64_t)-1); return; }
    int64_t np = base + off;
    if (np < 0 || np > a->size) { ret(c, (uint64_t)-1); return; }
    a->pos = np;
    ret(c, (uint64_t)np);
}
// int AAsset_openFileDescriptor64(AAsset*, off64_t* outStart, off64_t* outLength): el fichero
// extraído empieza en 0 (en el APK sería el desplazamiento dentro del zip).
void sh_AAsset_openFileDescriptor64(Ctx* c) {
    Asset* a = P<Asset>(c, 0);
    int fd = fcntl(a->fd, F_DUPFD_CLOEXEC, 0);
    if (fd >= 0) {
        st<int64_t>(X(c, 1), 0);
        st<int64_t>(X(c, 2), a->size);
    }
    ret(c, (uint32_t)fd);
}
void sh_AAsset_close(Ctx* c) {
    Asset* a = P<Asset>(c, 0);
    close(a->fd);
    delete a;   // shortcut: la traza conserva el nombre del objeto (una dirección reutilizada lo heredaría)
    ret(c, 0);
}

// ---------------------------------------------------------------- AConfiguration (fija)
struct Config { int dummy; };
void sh_AConfiguration_new(Ctx* c) {
    static int n = 0;
    std::lock_guard<std::mutex> l(g_mu);
    retp(c, make_obj<Config>("AConfiguration#" + std::to_string(n++)));
}
void sh_AConfiguration_delete(Ctx* c) { delete P<Config>(c, 0); ret(c, 0); }
void sh_AConfiguration_fromAssetManager(Ctx* c) { ret(c, 0); }
void sh_AConfiguration_getLanguage(Ctx* c) { std::memcpy(P<char>(c, 1), device().language.c_str(), 2); ret(c, 0); }
void sh_AConfiguration_getCountry(Ctx* c) { std::memcpy(P<char>(c, 1), device().country.c_str(), 2); ret(c, 0); }
#define CFG(name, v) void sh_AConfiguration_get##name(Ctx* c) { ret(c, (uint32_t)(v)); }
CFG(Density, device().dpi)
CFG(Orientation, 2)   // ACONFIGURATION_ORIENTATION_LAND
CFG(Touchscreen, 3)   // FINGER
CFG(Keyboard, 1)      // NOKEYS
CFG(KeysHidden, 3)    // SOFT (teléfono sin teclado físico)
CFG(Navigation, 1)    // NONAV
CFG(NavHidden, 2)     // YES
CFG(ScreenSize, 2)    // NORMAL (640x360 dp)
CFG(ScreenLong, 2)    // YES (16:9)
CFG(UiModeType, 1)    // NORMAL
CFG(UiModeNight, 1)   // NO
CFG(SdkVersion, kSdk)
CFG(Mcc, 0)
CFG(Mnc, 0)
#undef CFG

// ---------------------------------------------------------------- ANativeWindow (sin superficie)
struct Window { int dummy; };   // el tamaño es el de device()
Window* g_win = nullptr;
void sh_ANativeWindow_fromSurface(Ctx* c) {
    std::lock_guard<std::mutex> l(g_mu);
    if (!g_win) g_win = make_obj<Window>("ANativeWindow");
    retp(c, X(c, 1) ? g_win : nullptr);
}
void sh_ANativeWindow_acquire(Ctx* c) { ret(c, 0); }
void sh_ANativeWindow_release(Ctx* c) { ret(c, 0); }
void sh_ANativeWindow_getWidth(Ctx* c) { ret(c, (uint32_t)device().width); }
void sh_ANativeWindow_getHeight(Ctx* c) { ret(c, (uint32_t)device().height); }

// ---------------------------------------------------------------- sensores: no hay ninguno
struct SensorManager { int dummy; };
struct SensorQueue { int dummy; };
void sh_ASensorManager_getInstanceForPackage(Ctx* c) {
    static SensorManager* m = make_obj<SensorManager>("ASensorManager");
    retp(c, m);
}
void sh_ASensorManager_getDefaultSensor(Ctx* c) { retp(c, nullptr); }
void sh_ASensorManager_createEventQueue(Ctx* c) {
    static SensorQueue* q = make_obj<SensorQueue>("ASensorEventQueue");
    retp(c, q);
}
void sh_ASensorEventQueue_enableSensor(Ctx* c) { ret(c, (uint32_t)-EINVAL); }
void sh_ASensorEventQueue_disableSensor(Ctx* c) { ret(c, (uint32_t)-EINVAL); }
void sh_ASensorEventQueue_setEventRate(Ctx* c) { ret(c, (uint32_t)-EINVAL); }
void sh_ASensorEventQueue_getEvents(Ctx* c) { ret(c, 0); }

// OpenSL ES: "no disponible" (slCreateEngine -> SL_RESULT_FEATURE_UNSUPPORTED) hace que
// HW_InitAudio aborte (assert), así que es un sumidero nulo: opensl.cpp.

// ---------------------------------------------------------------- dlopen / dlsym
// Bibliotecas del sistema: un handle opaco por nombre; dlsym en ellas no encuentra nada (las
// APIs opcionales de libandroid/libmediandk quedan "no disponibles"), salvo las vk* de
// libvulkan, que van al Vulkan falso. dlsym en el propio .so (o RTLD_DEFAULT) da sus exports.
struct Lib { std::string name; };
void sh_dlopen(Ctx* c) {
    std::string n = cstr(X(c, 0));
    std::lock_guard<std::mutex> l(g_mu);
    static std::vector<Lib*> libs;
    std::string base = n.substr(n.rfind('/') + 1);
    for (Lib* lb : libs) if (lb->name == base) { retp(c, lb); return; }
    Lib* lb = make_obj<Lib>("lib:" + (n.empty() ? std::string("self") : base));
    lb->name = base;
    libs.push_back(lb);
    retp(c, lb);
}
void sh_dlsym(Ctx* c) {
    std::string sym = cstr(X(c, 1));
    Lib* lb = (X(c, 0) && X(c, 0) > 0x1000) ? P<Lib>(c, 0) : nullptr;   // RTLD_DEFAULT = 0, RTLD_NEXT = -1
    std::string lib = lb ? lb->name : "";
    uint64_t r = 0;
    if (lib.empty() || lib == "libpayback3.so") { uint64_t off = export_addr(sym); r = off ? g_base + off : 0; }
    if (!r && (lib.empty() || lib == "libvulkan.so") && sym.rfind("vk", 0) == 0) r = vk_dlsym(sym);
    ret(c, r);
}
void sh_dlclose(Ctx* c) { ret(c, 0); }
void sh_dlerror(Ctx* c) { retp(c, nullptr); }

// dl_iterate_phdr(callback, data): solo la imagen del juego (para el desenrollado de libunwind).
// struct dl_phdr_info (bionic arm64): dlpi_addr, dlpi_name, dlpi_phdr, u16 dlpi_phnum.
void sh_dl_iterate_phdr(Ctx* c) {
    static const char kName[] = "libpayback3.so";
    struct { uint64_t addr, name, phdr; uint16_t phnum; uint16_t pad[3]; } info{};
    info.addr = g_base;
    info.name = reinterpret_cast<uint64_t>(kName);
    info.phdr = g_base + ld<uint64_t>(g_base + 0x20);   // e_phoff (el ELF de cabecera está mapeado)
    info.phnum = ld<uint16_t>(g_base + 0x38);
    ret(c, call(c, X(c, 0), reinterpret_cast<uint64_t>(&info), sizeof info, X(c, 1)));
}

// ---------------------------------------------------------------- red: sin conexión
void sh_socket(Ctx* c) { errno = EACCES; ret(c, (uint32_t)-1); }   // como una app sin permiso de red
void sh_badfd(Ctx* c) { errno = EBADF; ret(c, (uint64_t)-1); }
void sh_getaddrinfo(Ctx* c) { if (X(c, 3)) st<uint64_t>(X(c, 3), 0); ret(c, 7); }   // EAI_NODATA (bionic)
void sh_freeaddrinfo(Ctx* c) { ret(c, 0); }

// ---------------------------------------------------------------- sistema
// __system_property_get(name, value): lo del Galaxy A15. En modo oráculo de M2 (comparación de
// INIT_ARRAY con oracle.py) siguen sin existir, como allí.
void sh___system_property_get(Ctx* c) {
    std::string n = cstr(X(c, 0)), v;
    if (!g_oracle_layout && n == "ro.build.version.sdk") v = std::to_string(kSdk);
    std::memcpy(P<char>(c, 1), v.c_str(), v.size() + 1);
    ret(c, (uint32_t)v.size());
}
// sysconf con los números de bionic (no los de glibc).
void sh_sysconf(Ctx* c) {
    switch ((int)X(c, 0)) {
        case 0x60: case 0x61: ret(c, 8); return;          // _SC_NPROCESSORS_CONF / _ONLN (A15: 8 núcleos)
        case 0x27: case 0x28: ret(c, 4096); return;       // _SC_PAGESIZE / _SC_PAGE_SIZE
        case 0x06: ret(c, 100); return;                   // _SC_CLK_TCK
        case 0x62: ret(c, (5600ull << 20) / 4096); return;  // _SC_PHYS_PAGES (~5.5 GB útiles)
    }
    log("sysconf(" + std::to_string((int)X(c, 0)) + ") sin valor fijo");
    errno = EINVAL;
    ret(c, (uint64_t)-1);
}
// arc4random: en Android es aleatorio de verdad. Para que las dos bandas vean las mismas
// entradas, aquí es un generador fijo (xorshift64*, semilla constante), compartido por todos los hilos.
uint64_t g_rng = 0x9E3779B97F4A7C15ull;
uint32_t rng32() {
    std::lock_guard<std::mutex> l(g_mu);
    g_rng ^= g_rng >> 12; g_rng ^= g_rng << 25; g_rng ^= g_rng >> 27;
    return (uint32_t)((g_rng * 0x2545F4914F6CDD1Dull) >> 32);
}
void sh_arc4random(Ctx* c) { ret(c, rng32()); }
void sh_arc4random_uniform(Ctx* c) {
    uint32_t n = (uint32_t)X(c, 0);
    if (n < 2) { ret(c, 0); return; }
    uint32_t min = -n % n, r;   // mismo rechazo que OpenBSD
    do r = rng32(); while (r < min);
    ret(c, r % n);
}
void sh_arc4random_buf(Ctx* c) {
    uint8_t* p = P<uint8_t>(c, 0);
    for (uint64_t i = 0; i < X(c, 1); i++) p[i] = (uint8_t)rng32();
    ret(c, 0);
}

// Fin del proceso o error fatal del juego: se escriben las trazas y se sale.
[[noreturn]] void fatal(Ctx* c, const std::string& why) {
    std::fprintf(stderr, "rt: %s\nbacktrace del invitado:\n%s", why.c_str(), guest_backtrace(c).c_str());
    trace_note("FATAL " + why);
    trace_flush_all("fatal");
    vk_report();   // frames y memoria hasta aquí: suele ser lo que explica la parada
    std::_Exit(134);
}
void sh___assert2(Ctx* c) {   // (file, line, function, expr)
    fatal(c, "assert: " + cstr(X(c, 0)) + ":" + std::to_string((int)X(c, 1)) + " " + cstr(X(c, 2)) + ": " + cstr(X(c, 3)));
}
void sh___android_log_assert(Ctx* c) {   // (cond, tag, fmt, ...)
    fatal(c, "__android_log_assert [" + cstr(X(c, 1)) + "] " + (X(c, 2) ? guest_format(P<char>(c, 2), VarArgs::from_regs(c, 3)) : ""));
}
void sh_android_set_abort_message(Ctx* c) { log("abort message: " + cstr(X(c, 0))); ret(c, 0); }
void sh_exit(Ctx* c) {
    trace_note("exit(" + std::to_string((int)X(c, 0)) + ")");
    trace_flush_all("exit");
    std::fflush(nullptr);
    std::_Exit((int)X(c, 0));
}
void sh_syslog(Ctx* c) { log("syslog: " + guest_format(P<char>(c, 1), VarArgs::from_regs(c, 2))); ret(c, 0); }
void sh_nop(Ctx* c) { ret(c, 0); }
// setpriority: una app Android puede subir sus hilos de audio a -19 (THREAD_PRIORITY_URGENT_AUDIO);
// en el PC sin privilegios fallaría y el hilo del juego tomaría otro camino. Aquí siempre "funciona"
// (sin cambiar nada) en las dos bandas.
void sh_setpriority(Ctx* c) { ret(c, 0); }

// fopen: /proc/meminfo es una ENTRADA (el juego reserva más o menos memoria según MemTotal), así que las dos
// bandas leen la del Galaxy A15; cualquier otra ruta va a la libc de la plataforma.
void sh_fopen(Ctx* c) {
    std::string path = cstr(X(c, 0));
    if (path == "/proc/meminfo") {
        // PB3_MEMTOTAL_KB (solo PC): con >= 4194304 el juego dobla el tamaño de 18 atlas y de los búferes de geometría. El nivel de
        // más detalle de esos atlas viene en el paquete hqtextures; sin él queda vacío y las texturas son las mismas.
        const char* kb = std::getenv("PB3_MEMTOTAL_KB");
        std::string mi = std::string("MemTotal:        ") + (kb ? kb : "5690100") + " kB\n";
        char* buf = strdup(mi.c_str());
        retp(c, fmemopen(buf, mi.size(), "r"));  // shortcut: buf no se libera (una vez por arranque)
        return;
    }
    retp(c, std::fopen(path.c_str(), cstr(X(c, 1)).c_str()));
}

}  // namespace

void set_paths(const Paths& p) { g_paths = p; }

// Los fds que abre el juego salen en la traza: se ocupan todos los < 64 con /dev/null para que
// el primero libre sea el mismo en las dos bandas (el proceso de adb hereda más fds que el del PC).
void reserve_low_fds() {
    for (;;) {
        int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (fd < 0) return;
        if (fd >= 64) { close(fd); return; }
    }
}
const Paths& paths() { return g_paths; }

void log(const std::string& s) {
    std::fprintf(stderr, "[android] %s\n", s.c_str());
    trace_note(s);
}

Shim find_android_shim(const std::string& n) {
#define E(x) if (n == #x) return sh_##x
    E(AAssetManager_fromJava); E(AAssetManager_open); E(AAsset_read); E(AAsset_seek64); E(AAsset_openFileDescriptor64);
    E(AAsset_close); E(AConfiguration_new); E(AConfiguration_delete); E(AConfiguration_fromAssetManager);
    E(AConfiguration_getLanguage); E(AConfiguration_getCountry); E(AConfiguration_getDensity);
    E(AConfiguration_getOrientation); E(AConfiguration_getTouchscreen); E(AConfiguration_getKeyboard);
    E(AConfiguration_getKeysHidden); E(AConfiguration_getNavigation); E(AConfiguration_getNavHidden);
    E(AConfiguration_getScreenSize); E(AConfiguration_getScreenLong); E(AConfiguration_getUiModeType);
    E(AConfiguration_getUiModeNight); E(AConfiguration_getSdkVersion); E(AConfiguration_getMcc); E(AConfiguration_getMnc);
    E(ANativeWindow_fromSurface); E(ANativeWindow_acquire); E(ANativeWindow_release); E(ANativeWindow_getWidth);
    E(ANativeWindow_getHeight); E(ASensorManager_getInstanceForPackage); E(ASensorManager_getDefaultSensor);
    E(ASensorManager_createEventQueue); E(ASensorEventQueue_enableSensor); E(ASensorEventQueue_disableSensor);
    E(ASensorEventQueue_setEventRate); E(ASensorEventQueue_getEvents); E(dlopen); E(dlsym);
    E(dlclose); E(dlerror); E(dl_iterate_phdr); E(socket); E(getaddrinfo); E(freeaddrinfo); E(__system_property_get);
    E(sysconf); E(arc4random); E(arc4random_uniform); E(arc4random_buf); E(__assert2); E(__android_log_assert);
    E(android_set_abort_message); E(exit); E(syslog); E(fopen); E(setpriority);
#undef E
    if (n == "_exit") return sh_exit;
    if (n == "connect" || n == "send" || n == "recv" || n == "select" || n == "setsockopt") return sh_badfd;
    if (n == "openlog" || n == "closelog") return sh_nop;
    if (Shim s = find_looper_shim(n)) return s;
    if (Shim s = find_opensl_shim(n)) return s;
    return find_vulkan_shim(n);
}

}  // namespace rt::android

// android.hpp — implementaciones FALSAS de las APIs de Android que usa el juego (M3, tarea 4).
//
// Son las MISMAS en las dos bandas: se compilan para el PC (libpb3, el juego recompilado) y para
// el oráculo del teléfono (el .so original ejecutándose nativo, tools/oracle). Cada una es un
// shim "void f(Ctx*)" que lee sus argumentos del ABI AArch64:
//   * en el PC, el Ctx es el del código recompilado;
//   * en el teléfono, un trampolín guarda los registros nativos en un Ctx y llama al shim.
// Las llamadas de vuelta al código del juego (callbacks de ALooper, nativos JNI, hilos) usan
// rt::call(), que en el PC ejecuta la función recompilada y en el teléfono salta a la nativa.
//
// Configuración por defecto (la única en el teléfono): ventana 1280x720 landscape;
// densidad 320 dpi (2.0); idioma "en", país "US"; SDK 36. En el PC la cambia port.toml (M5).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "guest_args.hpp"
#include "rt_host.hpp"
#include "trace.hpp"

namespace rt::android {

// ---------------------------------------------------------------- configuración del dispositivo falso
constexpr int kSdk = 36;                   // Android 16, como el A15
struct Device {
    // El juego mira el tamaño de la ventana en cada frame y se adapta; lo cambia el hilo principal.
    std::atomic<int> width = 1280, height = 720;   // píxeles
    std::atomic<int> dpi = 320;            // ACONFIGURATION_DENSITY_XHIGH
    std::string language = "en", country = "US";
    float density() const { return dpi / 160.0f; }
    int dp(int px) const { return px * 160 / dpi; }
};
Device& device();

struct Paths {
    std::string internal_data;   // GameActivity.internalDataPath (vacío al inicio)
    std::string external_data;   // externalDataPath
    std::string obb;             // obbPath (no existe)
    std::string assets;          // raíz de los assets del APK (solo lectura)
};
void set_paths(const Paths& p);
void reserve_low_fds();   // antes de cargar nada: fds del juego iguales en las dos bandas
const Paths& paths();

// Busca un shim de las APIs falsas (Android, JNI, Vulkan, y lo de libc que debe ser igual en las
// dos bandas: __system_property_get, sysconf, dlopen/dlsym, red, log...). nullptr si no es suyo.
Shim find_android_shim(const std::string& name);

// ---------------------------------------------------------------- JNI (jni.cpp)
uint64_t jni_vm();
uint64_t jni_env();
// Objetos Java falsos para el driver: una instancia de una clase, y cadenas.
uint64_t java_object(const std::string& cls);
uint64_t java_string(const std::string& s);
// Métodos Java que responde el anfitrión (M5: teclado de texto, eventos de entrada). La clave es
// "nombre firma"; se llaman en el hilo que hace la llamada JNI.
struct JavaArg { int64_t i = 0; double d = 0; std::string s; };
struct JavaResult { double num = 0; std::string str; };
using JavaMethod = std::function<JavaResult(const std::vector<JavaArg>&)>;
void set_java_method(const std::string& key, JavaMethod f);
// Vista prestada por el invitado. Cualquier copia debe hacerse durante la llamada Java.
struct JavaBuffer { const uint8_t* data = nullptr; size_t size = 0; };
JavaBuffer java_buffer(uint64_t ref);

// ---------------------------------------------------------------- ALooper (looper.cpp)
// El hilo principal (el "hilo UI" de Android) ya tiene looper antes de onCreate.
void looper_prepare_main();
// Una vuelta del looper del hilo actual (como ALooper_pollOnce): despacha callbacks. Devuelve
// lo mismo que ALooper_pollOnce.
int looper_poll(int timeout_ms);

// ---------------------------------------------------------------- Vulkan (vulkan.cpp)
// Al llegar a la función de PB3_STOP (vkCreateInstance por defecto, como en M3; vkCreateDevice en el
// oráculo de M4) se llama al gancho con su nombre y el volcado de su CreateInfo; el gancho escribe
// los resultados y termina el proceso.
void set_stop_hook(void (*hook)(const std::string& what, const std::string& dump));
// Lo que pone la plataforma (M4): en el PC, la ventana de SDL; en el teléfono, una ventana de
// AImageReader para el oráculo. Sin plataforma, las superficies van al driver tal cual.
struct VkPlatform {
    std::vector<std::string> instance_extensions;   // sustituyen a VK_KHR_android_surface (vacío: se deja)
    uint64_t (*create_surface)(uint64_t instance) = nullptr;   // VkSurfaceKHR, o 0 si falla
    void (*window_size)(uint32_t* w, uint32_t* h) = nullptr;
    void (*render_size)(uint32_t window_w, uint32_t window_h, uint32_t render_w, uint32_t render_h) = nullptr;
    float (*render_target)(uint32_t window_w, uint32_t window_h, uint32_t* w, uint32_t* h, bool configured) = nullptr;
    void (*render_changed)(bool configured, const char* reason) = nullptr;
    void (*request_surface_resize)() = nullptr;
    bool render_configured = true;
    bool may_scale_swapchain = false;
    std::string device_selector;
    int ram_mb = 0;   // RAM del equipo, para el límite automático de memoria de GPU (gpu_limit.hpp)
    double (*monitor_hz)() = nullptr;   // frecuencia del monitor de la ventana; 0 si no se conoce (frame_limit.hpp)
    bool (*window_minimized)() = nullptr;   // la ventana está minimizada: no se presenta ni se recrea la swapchain real
    void (*save_png)(const std::string& path, uint32_t w, uint32_t h, const uint8_t* rgba) = nullptr;
    bool rewrite_surface = false;   // currentExtent/transform/compositeAlpha/presentMode a lo del PC
    // Texturas ASTC en un driver que no las tiene (M6, vk_tex.inc). Pasa una región de w x h píxeles, en bloques ASTC de
    // bw x bh seguidos, a bloques BC7, a RGBA8 o a RGBA8 pasando por BC7 (lo que se ve con BC7). false: ASTC no válido.
    enum Texture { TO_RGBA8, TO_BC7, TO_RGBA8_VIA_BC7 };
    bool (*convert_texture)(int bw, int bh, int w, int h, const uint8_t* astc, Texture to, uint8_t* out) = nullptr;
    // Lo mismo en compute, para los datos que escribe la GPU: SPIR-V (tamaño en bytes) y las tablas del decodificador.
    const uint32_t *tex_decode = nullptr, *tex_encode = nullptr, *tex_lut = nullptr;
    size_t tex_decode_bytes = 0, tex_encode_bytes = 0, tex_lut_bytes = 0;
    // El VkPipelineCache de esos dos shaders, en disco. load: nullptr si vale para esa clave o por qué no.
    const char* (*load_pipelines)(const std::string& key, std::vector<uint8_t>* data) = nullptr;
    bool (*save_pipelines)(const std::string& key, const std::vector<uint8_t>& data) = nullptr;
};
void set_vk_platform(const VkPlatform* p);
// Compila los shaders del conversor sin abrir el juego y guarda su VkPipelineCache, si el de disco no vale (vk_prepare.inc).
int vk_prepare_converter();
float vk_fixed_scene_scale();
void vk_request_render(bool configured);
bool vk_take_swap_extent(uint32_t& w, uint32_t& h);
void vk_shot(const std::string& name);   // captura del siguiente frame en OUT/foto_<name>.png
void vk_tex_swap();   // calidad (PB3_TEXTURAS=rgba8 y PB3_TEX_AB=1): cambia las texturas por su versión BC7, y al revés
void vk_load();                     // setenv vk_require_astc (según PB3_TEXTURAS) y dlopen de libvulkan (antes que SDL)
void* vk_real_proc(uint64_t instance, const char* name);   // vkGetInstanceProcAddr real
uint64_t vk_dlsym(const std::string& name);                // dlsym(libvulkan, name) para el juego
void vk_set_out(const std::string& dir);                   // OUT/vulkan.txt, capturas
void vk_report();                   // OUT/frames.txt (tiempos, memoria, decisiones, llamadas)
void vk_stall_closing();            // OUT/atasco.txt, si al cerrar el hilo del juego sigue ocupado
size_t vk_frames();                 // frames presentados hasta ahora

// ---------------------------------------------------------------- OpenSL (opensl.cpp)
// Salida de audio del anfitrión (M5). start(true/false) sigue a SetPlayState. Sin ella (M3 y el
// teléfono), un hilo reloj consume la cola sin sonar.
struct AudioPlatform {
    void (*start)(int channels, int hz, bool playing) = nullptr;
    void (*enqueued)(const void* pcm, uint32_t bytes) = nullptr;   // lo que el juego encola (grabación)
};
void set_audio_platform(const AudioPlatform* p);
// Saca el siguiente buffer de la cola: se lo pasa a put y llama al callback del juego. false si está vacía.
bool audio_pop(void (*put)(const void* pcm, uint32_t bytes));

// ---------------------------------------------------------------- driver (driver.cpp)
// Hace de GameActivity.java en el hilo actual (que pasa a ser el hilo principal). Con parada
// (PB3_STOP), termina el proceso con código 0 al llegar, tras escribir en out_dir <parada>.txt,
// datos_internos.txt y tiempo.txt (y las trazas). Devuelve !=0 si no se llega (2 = tiempo agotado).
// Sin parada (M4): el juego corre timeout_s segundos (o hasta cerrar la ventana) y se cierra con el
// ciclo de vida de Android (foco, onPause, onSurfaceDestroyed, onStop, terminateNativeCode).
int run_lifecycle(const std::string& out_dir, int timeout_s);
// Algo más que escribir en out_dir al terminar (el PC: los contadores de recomp --count).
void set_before_exit(void (*f)(const std::string& out_dir));
// Eventos de la ventana del anfitrión, que el hilo principal recoge entre vuelta y vuelta del looper.
enum HostEvent { HOST_NONE = 0, HOST_CLOSE, HOST_FOCUS_ON, HOST_FOCUS_OFF, HOST_PAUSE, HOST_RESUME, HOST_RESIZE };
// La actividad, para llamar desde el hilo principal a sus nativos (entrada, M5). 0 si aún no existe.
struct Activity { uint64_t env = 0, object = 0, handle = 0; };
const Activity& activity();
uint64_t activity_native(const std::string& name);   // dirección del nativo registrado, o 0
void set_save_pending(bool (*f)());   // ¿quedan partidas por escribir? El cierre espera a que no
void set_host_pump(int (*pump)());   // devuelve un HostEvent (HOST_NONE si no hay más)
double since_oncreate_ms();          // ms desde initializeNativeCode
bool activity_paused();              // entre onPause y onResume

// ---------------------------------------------------------------- utilidades para los shims
inline uint64_t X(const Ctx* c, int i) { return c->x[i]; }
template <class T> inline T* P(const Ctx* c, int i) { return reinterpret_cast<T*>(c->x[i]); }
inline void ret(Ctx* c, uint64_t v) { c->x[0] = v; }
inline void retp(Ctx* c, const void* p) { c->x[0] = reinterpret_cast<uint64_t>(p); }
inline void retf(Ctx* c, float v) { set_scalar<float>(c->vr[0], v); }
inline void retd(Ctx* c, double v) { set_scalar<double>(c->vr[0], v); }
inline std::string cstr(uint64_t a) { return a ? std::string(reinterpret_cast<const char*>(a)) : std::string(); }
// Registro de diagnóstico (stderr y una línea en la traza del hilo).
void log(const std::string& s);

}  // namespace rt::android

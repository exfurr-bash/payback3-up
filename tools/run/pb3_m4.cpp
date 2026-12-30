// pb3_m4 — el juego recompilado con Vulkan real y una ventana SDL3 (M4, tarea 1), con audio, entrada y
// configuración (M5: audio.cpp, input.cpp, config.cpp), en el PC.
//
//   pb3_m4 libpayback3.so libbionic.so ASSETS OUT [segundos=60]
//   pb3_m4 --conversor     sin abrir el juego: compila el conversor de texturas para la GPU que se usará y lo guarda en
//                          PB3_CACHE/bc7/conversor.bin, si no está ya (runtime/android/vk_prepare.inc)
//
// Hilos, como en Android:
//   * T0, el hilo principal del anfitrión = el "hilo UI" de Android: crea la SDL_Window de
//     la resolución configurada (Wayland nativo, X11 de respaldo), hace de GameActivity (driver.cpp) y bombea los
//     eventos de SDL entre vuelta y vuelta del looper: cerrar la ventana -> cierre ordenado del ciclo
//     de vida; foco -> onWindowFocusChangedNative (y onPause/onResume si pausa_sin_foco).
//   * T0.1 = android_main, que lo crea el glue del juego con pthread_create, igual que en Android.
// El ANativeWindow falso queda respaldado por esta ventana: vkCreateAndroidSurfaceKHR crea la
// superficie con SDL_Vulkan_CreateSurface (vulkan.cpp + la plataforma de abajo).
//
// Entorno: el de pb3_m3 (PB3_DATA, PB3_EXT, PB3_OBB, PB3_NOTRACE) y además:
//   PB3_STOP (vacío por defecto: sin parada), PB3_VK_VALIDATION=1, PB3_VK_SYNC=1,
//   PB3_APK=ruta para getPackageCodePath (el .so si no), PB3_SHOT_EVERY=segundos entre capturas (5), PB3_VK_FMT_REVERSE=1 (experimento del formato).
//   PB3_CONFIG=port.toml (por defecto F7/port.toml; /dev/null: valores por defecto),
//   PB3_RES=1920x1080, PB3_LOCALE=es_MX, PB3_PAUSE=0|1, PB3_AUDIO=0|1 (mandan sobre el fichero),
//   PB3_FPS=60 (límite de cuadros; 0 lo quita, solo para medir: a más de 60 el juego se acelera),
//   PB3_CACHE=dir (~/.cache/payback3): lo que se puede volver a generar (mips del juego, texturas BC7),
//   PB3_INPUT_PLAY / PB3_INPUT_REC (input.cpp), PB3_AUDIO_REC=1 (audio.cpp).
// En OUT: vulkan.txt (consultas y decisiones), frames.txt + frame_ms.tsv, captura_*.png,
// validacion*.txt, tiempo.txt, las trazas por hilo y, con recomp --count, counts.tsv.
#include <optional>
#include <vulkan/vulkan.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <elf.h>
#include <png.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include "android/android.hpp"
#include "elf_image.hpp"
#include "bc7cache.hpp"
#include "host.hpp"
#include "radio/player.hpp"
#include "rt_count.hpp"
#include "rt_host.hpp"
#include "trace.hpp"

namespace {

SDL_Window* g_win = nullptr;
std::string g_diag_out;   // OUT: diagnósticos del cierre
std::deque<std::string> g_ev_ring;   // últimos eventos SDL (para saber qué desencadena el cierre)
bool g_pause_on_blur = true;
int g_dpi = 0;   // el de port.toml; 0: según el tamaño
float g_render_scale = 1.0f;
uint32_t g_render_height = 0;
std::atomic<uint64_t> g_window_pixels{0};
std::mutex g_window_size_mutex;
std::atomic<bool> g_surface_resize{false};
std::atomic<bool> g_window_minimized{false};
std::atomic<float> g_monitor_hz{0};

// La superficie se crea desde el hilo del juego (T0.1, donde Android la crearía). En Wayland y X11,
// SDL_Vulkan_CreateSurface solo llama a vkCreate{Wayland,Xlib}SurfaceKHR con los handles de la
// ventana, que es seguro desde otro hilo.
uint64_t create_surface(uint64_t instance) {
    VkSurfaceKHR s = VK_NULL_HANDLE;
    if (!SDL_Vulkan_CreateSurface(g_win, reinterpret_cast<VkInstance>(instance), nullptr, &s)) {
        std::fprintf(stderr, "[sdl] SDL_Vulkan_CreateSurface: %s\n", SDL_GetError());
        return 0;
    }
    return (uint64_t)s;
}
void window_size(uint32_t* w, uint32_t* h) {
    const uint64_t pixels = g_window_pixels.load();
    *w = static_cast<uint32_t>(pixels >> 32);
    *h = static_cast<uint32_t>(pixels);
}
float render_target(uint32_t window_w, uint32_t window_h, uint32_t* w, uint32_t* h, bool configured) {
    const auto plan = host::render_plan(window_w, window_h, configured ? g_render_height : 0, configured ? g_render_scale : 1.0f);
    *w = plan.blit ? plan.width : window_w;
    *h = plan.blit ? plan.height : window_h;
    return plan.scene_scale;
}
void publish_render_size(uint64_t pixels, uint32_t w, uint32_t h) {
    const int physical_w = static_cast<int>(pixels >> 32), physical_h = static_cast<int>(static_cast<uint32_t>(pixels));
    if (!physical_w || !physical_h || !w || !h) return;
    const int dpi = g_dpi ? g_dpi : host::dpi_for(physical_w, physical_h);
    rt::android::Device& dev = rt::android::device();
    dev.dpi = static_cast<int>(std::lround(dpi * static_cast<double>(h) / physical_h));
    dev.width = static_cast<int>(w);
    dev.height = static_cast<int>(h);
}
void render_size(uint32_t window_w, uint32_t window_h, uint32_t w, uint32_t h) {
    const uint64_t pixels = static_cast<uint64_t>(window_w) << 32 | window_h;
    std::lock_guard lock(g_window_size_mutex);
    // La swapchain puede haberse creado para un tamaño que SDL ya sustituyó.
    if (g_window_pixels.load() == pixels) publish_render_size(pixels, w, h);
}
bool window_minimized() { return g_window_minimized.load(); }
double monitor_hz() { return g_monitor_hz.load(); }
void update_monitor() {
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(g_win));
    g_monitor_hz = mode ? mode->refresh_rate : 0;
}
void save_png(const std::string& path, uint32_t w, uint32_t h, const uint8_t* rgba) {
    png_image img{};
    img.version = PNG_IMAGE_VERSION;
    img.width = w;
    img.height = h;
    img.format = PNG_FORMAT_RGBA;
    if (!png_image_write_to_file(&img, path.c_str(), 0, rgba, 0, nullptr)) std::fprintf(stderr, "[png] %s: %s\n", path.c_str(), img.message);
}
bool update_size(bool configured) {
    // Minimizada, SDL en Windows informa del tamaño reducido (160x28): se conserva el último
    // tamaño real y al restaurar llega SDL_EVENT_WINDOW_RESTORED con el tamaño bueno.
    if (SDL_GetWindowFlags(g_win) & SDL_WINDOW_MINIMIZED) return false;
    int w = 0, h = 0;
    if (!SDL_GetWindowSizeInPixels(g_win, &w, &h) || w <= 0 || h <= 0) return false;
    const uint64_t pixels = static_cast<uint64_t>(w) << 32 | static_cast<uint32_t>(h);
    std::lock_guard lock(g_window_size_mutex);
    if (g_window_pixels.exchange(pixels) == pixels) return false;
    uint32_t render_w, render_h;
    render_target(w, h, &render_w, &render_h, configured);
    publish_render_size(pixels, render_w, render_h);
    return true;
}

std::string event_desc(const SDL_Event& e) {
    switch (e.type) {
        case SDL_EVENT_QUIT: return "QUIT";
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED: return "WINDOW_CLOSE_REQUESTED";
        case SDL_EVENT_WINDOW_FOCUS_GAINED: return "WINDOW_FOCUS_GAINED";
        case SDL_EVENT_WINDOW_FOCUS_LOST: return "WINDOW_FOCUS_LOST";
        case SDL_EVENT_WINDOW_SHOWN: return "WINDOW_SHOWN";
        case SDL_EVENT_WINDOW_HIDDEN: return "WINDOW_HIDDEN";
        case SDL_EVENT_WINDOW_MINIMIZED: return "WINDOW_MINIMIZED";
        case SDL_EVENT_WINDOW_RESTORED: return "WINDOW_RESTORED";
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: return "WINDOW_PIXEL_SIZE_CHANGED";
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            const char* n = SDL_GetScancodeName(e.key.scancode);
            return std::string(e.key.down ? "KEY_DOWN " : "KEY_UP ") + (n && *n ? n : "?") +
                   " key=" + std::to_string((int)e.key.key) + " mod=" + std::to_string((int)e.key.mod) +
                   (e.key.repeat ? " repeat" : "");
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            return std::string("MOUSE_BUTTON_") + (e.button.down ? "DOWN " : "UP ") + std::to_string((int)e.button.button) +
                   " at " + std::to_string((int)e.button.x) + "," + std::to_string((int)e.button.y);
        case SDL_EVENT_MOUSE_MOTION: return "MOUSE_MOTION";
        case SDL_EVENT_TEXT_INPUT: return "TEXT_INPUT";
        default: return "EVENT_" + std::to_string((int)e.type);
    }
}
void ring_note(const std::string& s) {
    g_ev_ring.push_back(s);
    if (g_ev_ring.size() > 40) g_ev_ring.pop_front();
}
void dump_close_events(const std::string& cause) {
    if (g_diag_out.empty()) return;
    std::ofstream f(g_diag_out + "/cierre_eventos.txt");
    if (!f) return;
    const bool* ks = SDL_GetKeyboardState(nullptr);
    f << "causa: " << cause << "\n";
    f << "teclas abajo al cerrar:";
    if (ks) {
        for (int i = 0; i < SDL_SCANCODE_COUNT; ++i)
            if (ks[i]) { const char* n = SDL_GetScancodeName((SDL_Scancode)i); f << " " << (n && *n ? n : std::to_string(i)); }
    }
    f << "\neventos (últimos " << g_ev_ring.size() << "):\n";
    for (const auto& s : g_ev_ring) f << "  " << s << "\n";
    f.flush();
}

// Eventos de SDL -> eventos del ciclo de vida (driver.cpp los traduce a nativos de GameActivity).
int pump() {
    using namespace rt::android;
    static std::deque<int> next;
    // Orden de Android al irse a segundo plano: onPause y después el foco; al volver, al revés. El audio
    // se corta en cuanto se va el foco y vuelve con él.
    auto focus = [](bool on, bool scripted) {
        ring_note(std::string("foco ") + (on ? "sí" : "no") + (scripted ? " (guion)" : "") + (g_pause_on_blur ? "" : " [pausa_sin_foco=0, sin onPause]"));
        host::input_focus(on, scripted);
        if (!g_pause_on_blur) return;
        if (on) { next.push_back(HOST_RESUME); next.push_back(HOST_FOCUS_ON); }
        else { next.push_back(HOST_PAUSE); next.push_back(HOST_FOCUS_OFF); }
        host::audio_suspend(!on);
    };
    if (next.empty()) {
        SDL_Event e;
        bool resized = false;
        while (next.empty() && SDL_PollEvent(&e)) {
            g_window_minimized = (SDL_GetWindowFlags(g_win) & SDL_WINDOW_MINIMIZED) != 0;
            ring_note(event_desc(e));
            if (host::input_event(e)) continue;
            switch (e.type) {
                case SDL_EVENT_QUIT:
                case SDL_EVENT_WINDOW_CLOSE_REQUESTED: dump_close_events(event_desc(e)); host::audio_suspend(true); return HOST_CLOSE;
                case SDL_EVENT_WINDOW_FOCUS_GAINED: focus(true, false); break;
                case SDL_EVENT_WINDOW_FOCUS_LOST: focus(false, false); break;
                case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
                case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED: update_monitor(); break;
                case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                case SDL_EVENT_WINDOW_RESTORED: resized = update_size(vk_fixed_scene_scale() > 0) || resized; break;
                default: break;
            }
        }
        if (g_surface_resize.exchange(false) || (resized && (g_render_height || g_render_scale != 1.0f)))
            next.push_back(HOST_RESIZE);
    }
    if (next.empty()) {
        int r = host::input_tick();
        if (r == HOST_CLOSE) host::audio_suspend(true);
        if (r == HOST_FOCUS_ON || r == HOST_FOCUS_OFF) focus(r == HOST_FOCUS_ON, true);   // "foco" del guion
        else return r;
    }
    if (next.empty()) return HOST_NONE;
    int r = next.front();
    next.pop_front();
    return r;
}

bc7::Cache* g_tex_cache = nullptr;
bool convert_texture(int bw, int bh, int w, int h, const uint8_t* astc, rt::android::VkPlatform::Texture to, uint8_t* out) {
    using P = rt::android::VkPlatform;
    const bc7::Astc a{bw, bh, w, h, astc};
    static const int threads = (int)std::max(1u, std::thread::hardware_concurrency());
    if (to == P::TO_BC7) return g_tex_cache->get(a, threads, out);
    if (to == P::TO_RGBA8) {
        std::atomic<bool> ok{true};
        bc7::parallel_for((h + bc7::kStrip - 1) / bc7::kStrip, threads, [&](int i) {
            const int y = i * bc7::kStrip;
            if (!bc7::decode_rows(a, y, std::min(bc7::kStrip, h - y), out + (size_t)y * w * 4)) ok = false;
        });
        return ok;
    }
    std::vector<uint8_t> bc(bc7::bc7_bytes(w, h));
    if (!g_tex_cache->get(a, threads, bc.data())) return false;
    bc7::decode_bc7(bc.data(), w, h, threads, out);
    return true;
}

std::string home_dir() {
#ifdef _WIN32
    return pb3_home_env();
#else
    return std::getenv("HOME") ? std::getenv("HOME") : ".";
#endif
}
std::string env(const char* k, const std::string& d) { const char* v = std::getenv(k); return v ? v : d; }
std::string cache_dir() { return env("PB3_CACHE", home_dir() + "/.cache/payback3"); }
// Both --conversor and the game must use the same portable profile.
std::string config_path() {
    if (const char* path = std::getenv("PB3_CONFIG")) return path;
    const char* base = SDL_GetBasePath();
    return std::string(base ? base : "./") + "F7/port.toml";
}

// Lo que comparten el juego y --conversor: la GPU elegida y su conversor de texturas.
void gpu_platform(rt::android::VkPlatform& plat, const host::Config& cfg) {
    Uint32 n = 0;
    const char* const* ex = SDL_Vulkan_GetInstanceExtensions(&n);
    for (Uint32 i = 0; i < n; i++) plat.instance_extensions.push_back(ex[i]);
    plat.create_surface = create_surface;
#if defined(__linux__) && !defined(__ANDROID__)
    plat.device_selector = cfg.gpu_device;
#endif
    const bc7::Gpu& tg = bc7::gpu();
    plat.tex_decode = tg.decode, plat.tex_decode_bytes = tg.decode_bytes;
    plat.tex_encode = tg.encode, plat.tex_encode_bytes = tg.encode_bytes;
    plat.tex_lut = tg.lut.data(), plat.tex_lut_bytes = tg.lut.size() * 4;
    static const std::string pipelines = cache_dir() + "/bc7/conversor.bin";
    plat.load_pipelines = [](const std::string& key, std::vector<uint8_t>* data) { return bc7::load_file(pipelines, key, data); };
    plat.save_pipelines = [](const std::string& key, const std::vector<uint8_t>& data) { return bc7::store_file(pipelines, key, data); };
}

int prepare_converter() {
    auto fail = [](const std::string& s) { std::printf("[conversor] error: %s\n", s.c_str()); return 1; };
    setenv("PB3_STOP", "-", 0);
    host::Config cfg;
    try {
        const host::ConfigLock lock(config_path());
        cfg = host::load_config(config_path());
    } catch (const std::exception& e) { return fail(std::string("port.toml: ") + e.what()); }
    rt::android::vk_load();
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "windows,wayland,x11,offscreen");   // sin escritorio (preparar por SSH) también vale
    if (!SDL_Init(SDL_INIT_VIDEO)) return fail(std::string("No se pudo iniciar el vídeo. ") + SDL_GetError());
    if (!SDL_Vulkan_LoadLibrary(nullptr)) {
        std::fprintf(stderr, "[sdl] SDL_Vulkan_LoadLibrary: %s\n", SDL_GetError());
        std::puts("[conversor] bloquea: Vulkan no funciona en este equipo. Instala o actualiza el controlador de tu GPU.");
        return 1;
    }
    g_win = SDL_CreateWindow("Payback 3 UP", 64, 64, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN);
    if (!g_win) return fail(std::string("No se pudo crear la ventana de Vulkan. ") + SDL_GetError());
    static rt::android::VkPlatform plat;
    gpu_platform(plat, cfg);
    rt::android::set_vk_platform(&plat);
    return rt::android::vk_prepare_converter();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && !std::strcmp(argv[1], "--conversor")) return prepare_converter();
    if (argc < 5) {
        std::fprintf(stderr, "uso: %s libpayback3.so libbionic.so ASSETS OUT [segundos=60]\n", argv[0]);
        return 1;
    }
    const std::string home = home_dir();
    rt::android::Paths p;
    p.internal_data = env("PB3_DATA", home + "/.local/share/payback3");
    p.external_data = env("PB3_EXT", home + "/.local/share/payback3-ext");
    p.obb = env("PB3_OBB", home + "/.local/share/payback3-obb");
    p.assets = argv[3];
    rt::android::set_paths(p);
    rt::android::reserve_low_fds();
    std::string out = argv[4];
    g_diag_out = out;
    int timeout = argc > 5 ? std::atoi(argv[5]) : 60;
    rt::set_guest_localtime_utc();
    setenv("PB3_STOP", "-", 0);   // sin parada salvo que se pida ("-": Windows no admite variables vacías)
    // memoria_mb y limite_mb: sus valores por defecto y el porqué, en config.cpp.
    host::Config cfg;
    std::optional<host::ConfigLock> config_lock;
    try {
        const auto path = config_path();
        config_lock.emplace(path);
        cfg = host::load_config(path);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[config] port.toml: %s\n", e.what());
        return 1;
    }
    g_pause_on_blur = cfg.pause_on_focus_loss;
    g_render_scale = cfg.render_scale;
    g_render_height = cfg.render_height;

    // Vulkan antes que SDL: con texturas = "astc_emulado", vk_require_astc tiene que estar puesto cuando se carga el driver.
    rt::android::vk_load();
#ifndef _WIN32
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland,x11");
    SDL_SetAppMetadata("Payback 3 UP", nullptr, "payback3-up");
#endif
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) { std::fprintf(stderr, "[sdl] SDL_Init: %s\n", SDL_GetError()); return 1; }
    rt::android::Device& dev = rt::android::device();
    g_dpi = cfg.dpi;
    dev.language = cfg.locale.substr(0, 2);
    dev.country = cfg.locale.substr(3);
    SDL_WindowFlags flags = SDL_WINDOW_VULKAN;
    if (cfg.fixed_render()) flags |= SDL_WINDOW_RESIZABLE;
    g_win = SDL_CreateWindow("Payback 3 UP (Unofficial Port)", cfg.width, cfg.height, flags);
    if (!g_win) { std::fprintf(stderr, "[sdl] SDL_CreateWindow: %s\n", SDL_GetError()); return 1; }
    if (cfg.screen != host::WINDOWED) host::set_screen(g_win, cfg), SDL_SyncWindow(g_win);
    update_size(cfg.render_configured);
    update_monitor();
    static rt::android::VkPlatform plat;
    gpu_platform(plat, cfg);
    plat.window_size = window_size;
    plat.render_size = render_size;
    plat.render_target = render_target;
    plat.render_changed = host::render_changed;
    plat.request_surface_resize = [] { g_surface_resize = true; };
    plat.render_configured = cfg.render_configured;
    plat.may_scale_swapchain = cfg.fixed_render();
    plat.ram_mb = SDL_GetSystemRAM();
    plat.window_minimized = window_minimized;
    plat.monitor_hz = monitor_hz;
    plat.save_png = save_png;
    plat.rewrite_surface = true;
    plat.convert_texture = convert_texture;
    rt::android::set_vk_platform(&plat);
    rt::android::set_host_pump(pump);
    host::input_init(cfg, g_win, out);
    namespace radio = host::radio;
    const auto folder = cfg.path.empty() ? std::filesystem::path{} : std::filesystem::absolute(radio::from_utf8(cfg.path)).parent_path();
    radio::start(cfg.radio, folder.empty() ? folder : folder / "radio-index", folder.empty() ? folder : folder / "radio-posicion");
    host::photo_init();
    // El juego los vuelve a pedir cuando cambia el tamaño; la tabla de jni.cpp se queda con los del arranque.
    rt::android::set_java_method("ANDROID_getScreenDensity ()F", [](auto&) { return rt::android::JavaResult{rt::android::device().density(), ""}; });
    rt::android::set_java_method("ANDROID_getScreenPPI ()F", [](auto&) { return rt::android::JavaResult{(double)rt::android::device().dpi, ""}; });
    // Con carpeta de caché el juego guarda los mips que genera (MipGen_<textura>.bin) y no los rehace en cada arranque.
    // java.io.File es aquí su propia ruta: lo único que el juego hace con él es getAbsolutePath.
    std::string cache = cache_dir(), game_cache = cache + "/juego";
    std::filesystem::create_directories(game_cache);
    static bc7::Cache tex_cache(cache + "/bc7");
    g_tex_cache = &tex_cache;
    for (const char* m : {"getCacheDir ()Ljava/io/File;", "getAbsolutePath ()Ljava/lang/String;"})
        rt::android::set_java_method(m, [game_cache](auto&) { return rt::android::JavaResult{0, game_cache}; });
    // La identidad de esa caché es un hash de la ruta, el tamaño y la fecha del APK; sin él no guarda nada. PB3_APK: la copia
    // estable del APK base que deja el lanzador (ruta y fecha fijas, M8), para que reinstalar no la invalide; sin él vale el .so.
    std::string so = std::filesystem::absolute(env("PB3_APK", argv[1])).string();
    rt::android::set_java_method("getPackageCodePath ()Ljava/lang/String;", [so](auto&) { return rt::android::JavaResult{0, so}; });
    if (cfg.audio) host::audio_init(out);
    std::string exs;
    for (auto& e : plat.instance_extensions) exs += " " + e;
    uint32_t window_width, window_height;
    window_size(&window_width, &window_height);
    std::fprintf(stderr, "[sdl] vídeo %s, ventana %ux%u píxeles, extensiones:%s\n", SDL_GetCurrentVideoDriver(), window_width, window_height, exs.c_str());

    if (!std::getenv("PB3_NOTRACE")) {
        rt::trace_start(out);
        rt::trace_path_alias(p.internal_data, "$DATA");
        rt::trace_path_alias(p.external_data, "$EXT");
        rt::trace_path_alias(p.obb, "$OBB");
        rt::trace_path_alias(p.assets, "$ASSETS");
        rt::g_trace_handle_name = rt::handle_name;
    }
    rt::load_bionic(argv[2]);
    rt::check_target(argv[1]);
    rt::load_image(argv[1]);
    rt::trace_image(rt::g_base, rt::image_span());
    rt::Ctx* c = rt::thread_ctx();
    rt::trace_set_thread("T0", c->stack_lo, c->stack_hi);

    // Constructores (DT_INIT_ARRAY) y JNI_OnLoad, como System.loadLibrary.
    elfimg::Image img(argv[1]);
    uint64_t arr = img.dyn(DT_INIT_ARRAY), cnt = img.dyn(DT_INIT_ARRAYSZ) / 8;
    rt::trace_note("carga: DT_INIT_ARRAY (" + std::to_string(cnt) + ")");
    for (uint64_t i = 0; i < cnt; i++) rt::call(c, rt::ld<uint64_t>(rt::g_base + arr + 8 * i));
    rt::trace_note("carga: JNI_OnLoad");
    uint64_t r = rt::call(c, rt::g_base + rt::export_addr("JNI_OnLoad"), rt::jni_vm(), 0);
    rt::trace_note("carga: JNI_OnLoad = " + std::to_string((uint32_t)r));
    rt::android::set_before_exit([](const std::string& o) {
        host::photo_wait();
        host::radio::stop();
        rt::write_counts((o + "/counts.tsv").c_str());
        std::ofstream(o + "/audio.txt") << host::audio_report();
        std::fprintf(stderr, "[bc7] caché: %s\n", g_tex_cache->report().c_str());
    });
    return rt::android::run_lifecycle(out, timeout);
}

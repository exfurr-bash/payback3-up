// driver.cpp — el "lado Java" de GameActivity (M3, tarea 4). Compartido PC/teléfono.
//
// Hace lo que hace com.google.androidgamesdk.GameActivity (jadx, GameActivity.java) en el hilo
// principal, en el orden real de Android:
//   onCreate:  initializeNativeCode(filesDir, obbDir, externalFilesDir, assets, null, config)
//              setInputConnectionNative(handle, inputConnection)
//   onStart -> onStartNative;  onResume -> onResumeNative
//   onApplyWindowInsets -> onWindowInsetsChangedNative
//   surfaceCreated -> onSurfaceCreatedNative(surface); surfaceChanged -> onSurfaceChangedNative(surface, 4, 1280, 720)
//   onGlobalLayout -> onContentRectChangedNative(0, 0, 1280, 720)
//   onWindowFocusChanged(true) -> onWindowFocusChangedNative(true)
// Entre paso y paso se vacía el ALooper del hilo principal (por él llegan las peticiones del
// hilo del juego al "hilo UI"). Después se sigue atendiendo el looper (y, en M4, los eventos de la
// ventana del anfitrión) hasta la parada de PB3_STOP (el gancho escribe los resultados y termina el
// proceso) o hasta el límite de tiempo / el cierre de la ventana, que en M4 cierran el juego con el
// orden de Android: onWindowFocusChanged(false) -> onPause -> surfaceDestroyed -> onStop ->
// onSaveInstanceState -> onDestroy (terminateNativeCode). Un perro guardián corta el proceso si un paso no vuelve.
#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <thread>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <string>

#include "android.hpp"
#include "guest_watch.hpp"

namespace rt {
uint64_t export_addr(const std::string& name);
}

namespace rt::android {

namespace {

std::string g_out;
std::ofstream g_cierre;   // OUT/cierre_pasos.txt: pasos del cierre (pausa, guardado, destroy)
void (*g_before_exit)(const std::string&) = nullptr;
std::chrono::steady_clock::time_point g_t0;

double ms_since_start() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_t0).count(); }
void step(const std::string& s) {
    if (!g_cierre) return;
    g_cierre << ms_since_start() << " ms  " << s << "\n";
    g_cierre.flush();
}
// Ficheros de partida en DATA (nombre, tamaño y fecha): un .sav.new pasa a .sav cuando termina de escribirse.
std::string save_files_snapshot() {
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<std::string> out;
    for (fs::directory_iterator it(paths().internal_data, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string n = it->path().filename().string();
        if (n.rfind("Resume_", 0) != 0 && n.rfind("Campaign", 0) != 0) continue;
        std::error_code e2;
        const auto sz = it->file_size(e2);
        const auto mt = it->last_write_time(e2);
        out.push_back(n + " " + std::to_string(sz) + " " + std::to_string((long long)mt.time_since_epoch().count()));
    }
    std::sort(out.begin(), out.end());
    std::string s;
    for (const auto& x : out) s += (s.empty() ? "" : "; ") + x;
    return s;
}
int (*g_pump)() = nullptr;
bool (*g_save_pending)() = nullptr;
Activity g_activity;
std::atomic<bool> g_paused{false};

// Contenido de un directorio: ruta relativa, tamaño y FNV-1a de los bytes (para comparar las bandas).
void list_dir(const std::string& root, const std::string& rel, std::map<std::string, std::string>& out) {
    DIR* d = opendir((root + rel).c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        std::string p = rel + "/" + n;
        struct stat sb;
        if (stat((root + p).c_str(), &sb) != 0) continue;
        if (S_ISDIR(sb.st_mode)) { out[p + "/"] = "dir"; list_dir(root, p, out); continue; }
        uint64_t h = 0xcbf29ce484222325ull;
        if (FILE* f = std::fopen((root + p).c_str(), "rb")) {
            int ch;
            while ((ch = std::fgetc(f)) != EOF) h = (h ^ (uint8_t)ch) * 0x100000001b3ull;
            std::fclose(f);
        }
        char b[64];
        std::snprintf(b, sizeof b, "%lld bytes fnv=%016llx", (long long)sb.st_size, (unsigned long long)h);
        out[p] = b;
    }
    closedir(d);
}

void write_results(const std::string& what, const std::string& file, const std::string& body) {
    double ms = ms_since_start();
    if (!file.empty()) std::ofstream(g_out + "/" + file) << body;
    std::map<std::string, std::string> files;
    list_dir(paths().internal_data, "", files);
    std::ofstream d(g_out + "/datos_internos.txt");
    for (auto& [k, v] : files) d << k << "  " << v << "\n";
    std::ofstream(g_out + "/tiempo.txt") << what << "\nms desde initializeNativeCode: " << ms << "\n";
    std::fprintf(stderr, "[driver] %s a los %.1f ms de onCreate; resultados en %s\n", what.c_str(), ms, g_out.c_str());
}

void stop_at_vk(const std::string& what, const std::string& dump) {
    trace_note("PARADA en " + what);
    write_results(what, what + ".txt", dump);
    trace_flush_all(what.c_str());
    if (g_before_exit) g_before_exit(g_out);
    std::fflush(nullptr);
    std::_Exit(0);
}

std::string fmt_frames() { return ", " + std::to_string(vk_frames()) + " frames"; }

void pump(int ms) {
    // Atiende el looper hasta que pase un intervalo sin nada que hacer.
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end)
        if (looper_poll(5) == -3 /* TIMEOUT */ && ms == 0) break;
}

// Perro guardián: si el hilo principal no vuelve de un paso antes del plazo (un nativo del ciclo
// de vida que espera a un hilo del juego colgado), se escriben los resultados y se sale con 3.
std::atomic<int64_t> g_deadline_ms{0};
std::atomic<const char*> g_doing{""};
void watchdog() {
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        int64_t d = g_deadline_ms.load();
        if (d && ms_since_start() > d) {
            std::string what = std::string("COLGADO: el hilo principal no volvió de ") + g_doing.load();
            log(what);
            vk_report();
            write_results(what, "", "");
            trace_flush_all("watchdog");
            if (g_before_exit) g_before_exit(g_out);
            std::fflush(nullptr);
            std::_Exit(3);
        }
    }
}
void guard(const char* doing, int seconds) {
    g_doing = doing;
    g_deadline_ms = seconds ? (int64_t)ms_since_start() + seconds * 1000 : 0;
}

}  // namespace

double since_oncreate_ms() { return g_t0.time_since_epoch().count() ? ms_since_start() : 0; }
void set_save_pending(bool (*f)()) { g_save_pending = f; }
void set_host_pump(int (*pump)()) { g_pump = pump; }
const Activity& activity() { return g_activity; }
bool activity_paused() { return g_paused; }
uint64_t activity_native(const std::string& name) {
    for (auto& n : jni_natives())
        if (n.cls == "com/google/androidgamesdk/GameActivity" && n.name == name) return n.fn;
    return 0;
}

void set_before_exit(void (*f)(const std::string& out_dir)) { g_before_exit = f; }

// Devuelve el código de salida si no se llega a vkCreateInstance (si se llega, el proceso termina).
int run_lifecycle(const std::string& out_dir, int timeout_s) {
    g_out = out_dir;
    g_cierre.open(out_dir + "/cierre_pasos.txt", std::ios::trunc);
    set_stop_hook(stop_at_vk);
    vk_set_out(out_dir);
    const char* stop = std::getenv("PB3_STOP");
    bool run_free = !stop || !*stop || std::strcmp(stop, "-") == 0;   // M4: sin parada, el juego corre hasta timeout_s o el cierre
    std::thread(watchdog).detach();
    looper_prepare_main();
    Ctx* c = thread_ctx();
    uint64_t env = jni_env();
    uint64_t act = java_object("net/apex_designs/pb3/PaybackActivity");
    uint64_t init = export_addr("Java_com_google_androidgamesdk_GameActivity_initializeNativeCode");
    if (!init) { log("no existe initializeNativeCode"); return 3; }

    g_t0 = std::chrono::steady_clock::now();
    log(host_report());
    trace_note("ciclo: onCreate -> initializeNativeCode");
    const Paths& p = paths();
    uint64_t handle = call(c, g_base + init, env, act, java_string(p.internal_data), java_string(p.obb), java_string(p.external_data),
                           java_object("android/content/res/AssetManager"), 0, java_object("android/content/res/Configuration"));
    trace_note("ciclo: initializeNativeCode = " + std::string(handle ? "handle" : "0"));
    if (!handle) { log("initializeNativeCode devolvió 0"); trace_flush_all("init"); return 4; }

    g_activity = {env, act, handle};
    uint64_t surface = java_object("android/view/Surface");
    auto surface_changed = [&](uint64_t f) { call(c, f, env, act, handle, surface, 4, device().width.load(), device().height.load()); };
    auto content_rect_changed = [&](uint64_t f) { call(c, f, env, act, handle, 0, 0, device().width.load(), device().height.load()); };
    struct Step { const char* java; const char* native; std::function<void(uint64_t)> call; };
    const Step steps[] = {
        {"onCreate", "setInputConnectionNative", [&](uint64_t f) { call(c, f, env, act, handle, java_object("com/google/androidgamesdk/gametextinput/InputConnection")); }},
        {"onStart", "onStartNative", [&](uint64_t f) { call(c, f, env, act, handle); }},
        {"onResume", "onResumeNative", {}},   // resumed()
        {"onApplyWindowInsets", "onWindowInsetsChangedNative", [&](uint64_t f) { call(c, f, env, act, handle); }},
        {"surfaceCreated", "onSurfaceCreatedNative", [&](uint64_t f) { call(c, f, env, act, handle, surface); }},
        {"surfaceChanged", "onSurfaceChangedNative", surface_changed},
        {"onGlobalLayout", "onContentRectChangedNative", content_rect_changed},
        {"onWindowFocusChanged", "onWindowFocusChangedNative", [&](uint64_t f) { call(c, f, env, act, handle, 1); }},
    };
    auto call_native = [&](const char* java, const char* name, std::function<void(uint64_t)> fn) {
        uint64_t f = activity_native(name);
        if (!f) { log(std::string("nativo no registrado: ") + name); return; }
        trace_note(std::string("ciclo: ") + java + " -> " + name);
        guard(name, 20);
        fn(f);
        guard("", 0);
    };
    // PaybackActivity (3.0.5) avisa después de super.onResume() y antes de super.onPause(). En segundo plano el juego no apunta qué
    // shader está compilando, para no tomar un cierre normal por un cuelgue del controlador.
    const uint64_t in_front = export_addr("Java_net_apex_1designs_pb3_PaybackActivity_GAME_1SetInFront");
    if (!in_front) log("no existe GAME_SetInFront");
    auto resumed = [&](bool on) {
        if (!on) g_paused = true;
        if (on) call_native("onResume", "onResumeNative", [&](uint64_t f) { call(c, f, env, act, handle); });
        if (in_front) trace_note(std::string("ciclo: GAME_SetInFront ") + (on ? "1" : "0")), call(c, g_base + in_front, env, act, on ? 1 : 0);
        if (!on) call_native("onPause", "onPauseNative", [&](uint64_t f) { call(c, f, env, act, handle); });
        if (on) g_paused = false;
    };
    for (auto& s : steps) {
        pump(0);
        if (std::string(s.java) == "onResume") resumed(true);
        else call_native(s.java, s.native, s.call);
    }
    trace_note(run_free ? "ciclo: el juego corre" : "ciclo: esperando a la parada");
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_s);
    bool closed = false;
    // Aquí es donde el juego guarda los ajustes y la partida en curso (Resume_.sav).
    auto save_state = [&](const char* when) {
        step(std::string("onSaveInstanceState (") + when + ") ...");
        call_native("onSaveInstanceState", "onSaveInstanceStateNative", [&](uint64_t f) { call(c, f, env, act, handle); });
        const bool pending0 = g_save_pending && g_save_pending();
        step(std::string("onSaveInstanceState volvió; save_pending=") + (pending0 ? "sí" : "no"));
        return pending0;
    };
    while (!closed && std::chrono::steady_clock::now() < end) {
        looper_poll(g_pump ? 4 : 20);
        while (int e = g_pump ? g_pump() : HOST_NONE) {
            if (e == HOST_CLOSE) { step("HOST_CLOSE recibido de pump()"); closed = true; break; }
            if (e == HOST_RESIZE) {
                call_native("surfaceChanged", "onSurfaceChangedNative", surface_changed);
                call_native("onGlobalLayout", "onContentRectChangedNative", content_rect_changed);
                continue;
            }
            if (e == HOST_PAUSE || e == HOST_RESUME) {
                log(std::string("ventana: ") + (e == HOST_PAUSE ? "onPause" : "onResume"));
                step(e == HOST_PAUSE ? "HOST_PAUSE -> onPause + save_state" : "HOST_RESUME -> onResume");
                resumed(e == HOST_RESUME);
                if (e == HOST_PAUSE) save_state("pausa por foco");
                continue;
            }
            bool on = e == HOST_FOCUS_ON;
            log(std::string("ventana: foco ") + (on ? "sí" : "no"));
            step(std::string("HOST_FOCUS ") + (on ? "on" : "off"));
            call_native("onWindowFocusChanged", "onWindowFocusChangedNative", [&](uint64_t f) { call(c, f, env, act, handle, on ? 1 : 0); });
        }
    }
    if (!run_free) {
        trace_note("TIEMPO AGOTADO sin " + std::string(stop ? stop : "vkCreateInstance"));
        write_results("tiempo agotado (" + std::to_string(timeout_s) + " s)", "", "");
        trace_flush_all("timeout");
        if (g_before_exit) g_before_exit(g_out);
        std::fflush(nullptr);
        std::_Exit(2);   // los hilos del juego siguen vivos: exit() destruiría los globales que usan
    }
    // Cierre ordenado (M4): lo que hace Android al cerrar la actividad.
    std::string why = closed ? "ventana cerrada" : "fin del plazo (" + std::to_string(timeout_s) + " s)";
    step("cierre: " + why);
    log("cierre: " + why + fmt_frames());
    std::ofstream(g_out + "/jni.txt") << java_calls();
    vk_stall_closing();
    vk_report();   // antes del cierre: lo que se vio con el juego corriendo
    if (g_before_exit) g_before_exit(g_out);   // ídem (counts.tsv)
    step("onWindowFocusChanged(false)");
    call_native("onWindowFocusChanged", "onWindowFocusChangedNative", [&](uint64_t f) { call(c, f, env, act, handle, 0); });
    pump(50);
    step("onPause + GAME_SetInFront(0)");
    resumed(false);
    pump(50);
    step("surfaceDestroyed");
    call_native("surfaceDestroyed", "onSurfaceDestroyedNative", [&](uint64_t f) { call(c, f, env, act, handle); });
    pump(50);
    step("onStop");
    call_native("onStop", "onStopNative", [&](uint64_t f) { call(c, f, env, act, handle); });
    pump(50);
    save_state("cierre");   // después de onStop, como Android 9 y posteriores
    step("data antes de esperar: " + save_files_snapshot());
    int waited = 0;
    for (; waited < 10000 && g_save_pending && g_save_pending(); waited += 10) pump(10);   // la partida la escribe otro hilo
    step("pending=0 tras " + std::to_string(waited) + " ms; data: " + save_files_snapshot());
    // Aunque kSaving llegue a 0, el hilo de guardado puede estar renombrando los .sav.new: se deja
    // unos frames sin cambios en DATA antes de matar el proceso (antes se salía justo aquí).
    std::string prev = save_files_snapshot();
    int quiet = 0;
    while (quiet < 250 && waited < 12000) {
        pump(10);
        waited += 10, quiet += 10;
        std::string cur = save_files_snapshot();
        if (cur != prev) {
            prev = cur, quiet = 0;
            step("data cambió: " + cur);
        }
    }
    step("fin de espera: " + std::to_string(waited) + " ms; data: " + prev + "; save_pending=" +
         (g_save_pending && g_save_pending() ? "sí" : "no"));
    if (g_save_pending && g_save_pending()) {
        std::fprintf(stderr, "[android] AVISO: la partida no se terminó de guardar en 10 s\n");
        step("AVISO: la partida no se terminó de guardar en 10 s");
    }
    step("onDestroy/terminateNativeCode");
    call_native("onDestroy", "terminateNativeCode", [&](uint64_t f) { call(c, f, env, act, handle); });
    step("fin: write_results y _Exit(0)");
    write_results(why + ", cierre ordenado completo", "", "");
    trace_flush_all("cierre");
    if (g_before_exit) g_before_exit(g_out);
    std::fflush(nullptr);
    std::_Exit(0);
}

}  // namespace rt::android

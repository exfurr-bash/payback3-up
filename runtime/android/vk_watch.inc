// vk_watch.inc — qué hace cada hilo en Vulkan y vigilante de atascos. Se incluye en vulkan.cpp.
//
// Si pasan 10 s sin presentar (y otra vez a los 30 y 60) con la ventana a la vista y el juego sin pausar, OUT/atasco.txt
// recibe la llamada en curso de cada hilo, los mutex de la capa, el fence de la copia, el último VkResult, la memoria, el equipo y
// qué hace cada hilo del juego (guest_watch.hpp); en stderr queda un resumen. También en pausa, si el hilo del juego no la atiende,
// y al cerrar si sigue ocupado. Solo lee atómicos: no toma ningún mutex de la capa ni toca el juego.

int64_t now_ns() { return std::chrono::nanoseconds(std::chrono::steady_clock::now().time_since_epoch()).count(); }

class LayerMutex;
struct ThreadState {   // lo escribe su hilo; lo lee el vigilante
    static constexpr int kDepth = 3;   // la llamada del juego y las que hace la capa dentro de ella
    std::atomic<unsigned> tid{0};      // 0: sitio libre
    std::atomic<int> depth{0};
    std::atomic<const char*> call[kDepth]{};
    std::atomic<int64_t> since[kDepth]{};
    std::atomic<const LayerMutex*> waits{nullptr};
    std::atomic<int64_t> waits_since{0};
    std::atomic<const char*> last_call{nullptr};
    std::atomic<int> last_result{0};
};
ThreadState g_threads[64];
ThreadState& this_thread() {
    // shortcut: a partir del hilo 65 a la vez, los demás no salen en atasco.txt; el juego usa unos pocos.
    struct Slot {
        ThreadState own, *state = &own;
        Slot() {
            const auto id = (unsigned)gettid();
            own.tid = id;
            for (auto& t : g_threads)
                if (unsigned free = 0; t.tid.compare_exchange_strong(free, id)) { state = &t; break; }
        }
        ~Slot() { state->last_call = nullptr, state->tid = 0; }
    };
    static thread_local Slot slot;
    return *slot.state;
}

// std::mutex que publica quién lo tiene y quién lo espera.
class LayerMutex {
public:
    explicit LayerMutex(const char* n) : name(n) {}
    void lock() {
        auto& t = this_thread();
        if (!mu_.try_lock()) {
            t.waits_since = now_ns();
            t.waits = this;
            mu_.lock();
            t.waits = nullptr;
        }
        owner.store(t.tid.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    void unlock() {
        owner.store(0, std::memory_order_relaxed);
        mu_.unlock();
    }
    const char* const name;
    std::atomic<unsigned> owner{0};

private:
    std::mutex mu_;
};
LayerMutex g_mu{"g_mu"};
LayerMutex g_tex_gpu_mu{"g_tex_gpu_mu"};   // el conversor de texturas en la GPU (vk_tex.inc)
#ifdef _WIN32
LayerMutex g_sw_mu{"g_sw_mu"};   // serializa las operaciones de cola del juego y de la swapchain virtual (antes que g_mu)
#endif

// Llamada en curso del hilo. name tiene que ser un literal.
class CallScope {
public:
    explicit CallScope(const char* name) : t_(this_thread()), depth_(t_.depth.load(std::memory_order_relaxed)) {
        if (depth_ < ThreadState::kDepth) {
            t_.since[depth_].store(now_ns(), std::memory_order_relaxed);
            t_.call[depth_].store(name, std::memory_order_relaxed);
        }
        t_.depth.store(depth_ + 1, std::memory_order_release);
    }
    ~CallScope() { t_.depth.store(depth_, std::memory_order_release); }
    CallScope(const CallScope&) = delete;

private:
    ThreadState& t_;
    const int depth_;
};

std::atomic<const char*> g_error_call{nullptr};   // el último VkResult negativo
std::atomic<int> g_error_result{0};
std::atomic<const char*> g_lost_call{nullptr};    // la primera que dio VK_ERROR_DEVICE_LOST
void note_result(const char* name, VkResult r) {
    auto& t = this_thread();
    t.last_result.store(r, std::memory_order_relaxed);
    t.last_call.store(name, std::memory_order_relaxed);
    if (r >= 0) return;
    g_error_result = r, g_error_call = name;
    const char* none = nullptr;
    if (r == VK_ERROR_DEVICE_LOST && g_lost_call.compare_exchange_strong(none, name)) {
        log(fmt("Vulkan: VK_ERROR_DEVICE_LOST en %s", name));
        vlog(fmt("ERROR: VK_ERROR_DEVICE_LOST en %s", name));
    }
}
// Llamada de la capa al driver que puede tardar o fallar: queda a la vista del vigilante y se apunta su resultado.
template <class F, class... A> VkResult driver_call(const char* name, F f, A... a) {
    CallScope scope(name);
    const VkResult r = f(a...);
    note_result(name, r);
    return r;
}

std::atomic<uint64_t> g_presented{0};       // cuadros que han llegado a la pantalla
std::atomic<uint64_t> g_guest_bytes{0};     // memoria Vulkan viva del juego
std::atomic<const char*> g_copy_fence{"sin usar"};   // el de la copia a la swapchain real; literal
std::atomic<int64_t> g_copy_fence_since{0};
void copy_fence(const char* state) { g_copy_fence_since = now_ns(), g_copy_fence = state; }

std::string budget();
std::string proc_status();
void append_stall(const std::string& s) {
    if (FILE* f = std::fopen((g_out + "/atasco.txt").c_str(), "a")) std::fputs(s.c_str(), f), std::fclose(f);
}
// memory_at: segundos que se ponen a la línea de memoria; 0, sin ella.
void report_stall(const std::string& head, int memory_at) {
    const int64_t now = now_ns();
    auto secs = [&](int64_t since) { return std::max<int64_t>(0, now - since) / 1e9; };
    std::string threads, summary;
    for (auto& t : g_threads) {
        const unsigned id = t.tid;
        if (!id) continue;
        std::string s = fmt("hilo %u:", id);
        const int depth = std::min<int>(t.depth.load(std::memory_order_acquire), ThreadState::kDepth);
        for (int i = 0; i < depth; i++) s += fmt("%s %s (%.1f s)", i ? " >" : "", t.call[i].load(), secs(t.since[i]));
        if (!depth) s += " fuera de Vulkan";
        if (const auto* m = t.waits.load()) s += fmt("; espera %s (%.1f s)", m->name, secs(t.waits_since));
        // Solo lo que lleva parado: las llamadas cortas de otros hilos no dicen nada.
        if (depth && secs(t.since[0]) >= 1) summary += "\n  " + s;
        if (const char* c = t.last_call) s += fmt("; último resultado: %s = %s", c, string_VkResult((VkResult)t.last_result.load()));
        threads += s + "\n";
    }
    std::string mutexes;
    for (const LayerMutex* m : {
#ifdef _WIN32
             &g_sw_mu,
#endif
             &g_tex_gpu_mu, &g_mu}) {
        const unsigned owner = m->owner;
        mutexes += std::string(mutexes.empty() ? "" : "; ") + m->name + (owner ? fmt(" lo tiene el hilo %u", owner) : " libre");
        for (auto& t : g_threads)
            if (t.tid && t.waits == m) mutexes += fmt(", lo espera %u", t.tid.load());
    }
    const char* error = g_error_call;
    const char* lost = g_lost_call;
    std::string s = fmt("== %s (a los %.1f s de onCreate)\n", head.c_str(), since_oncreate_ms() / 1000) + threads + mutexes + "\n";
    s += fmt("fence de la copia: %s", g_copy_fence.load());
    if (const int64_t since = g_copy_fence_since) s += fmt(" (%.1f s)", secs(since));
    s += "\núltimo error: " + (error ? fmt("%s = %s", error, string_VkResult((VkResult)g_error_result.load())) : std::string("ninguno"));
    s += std::string("\nDEVICE_LOST: ") + (lost ? lost : "no");
    s += fmt("\nmemoria Vulkan del juego: %llu MB\n", (unsigned long long)(g_guest_bytes.load() >> 20));
    append_stall(s + host_report() + "\n" + watch_report());
    std::fprintf(stderr, "[atasco] %s%s\n  %s\n  detalle: %s/atasco.txt\n", head.c_str(), summary.c_str(), mutexes.c_str(), g_out.c_str());
    std::fflush(stderr);
    // Aparte: preguntar al driver podría no volver si está atascado por dentro.
    if (g_dev && memory_at) std::thread([memory_at] { append_stall(fmt("memoria a los %d s: ", memory_at) + proc_status() + budget() + "\n"); }).detach();
}

// Cuenta el tiempo a la vista en vez de restar relojes: así no cuenta el equipo suspendido.
struct StallWatch {
    int64_t quiet_ms = 0;
    uint64_t seen = 0;
    void tick(int ms, bool idle) {
        static constexpr int kReports[]{10, 30, 60};
        const uint64_t n = g_presented;
        if (n != seen || idle) {
            if (quiet_ms >= kReports[0] * 1000) {
                const std::string s = fmt("%s tras %.0f s", n != seen ? "se volvió a presentar" : "en pausa o minimizada", quiet_ms / 1000.0);
                append_stall("== " + s + "\n");
                std::fprintf(stderr, "[atasco] %s\n", s.c_str());
            }
            seen = n, quiet_ms = 0;
            return;
        }
        const int64_t before = quiet_ms;
        quiet_ms += ms;
        if (before < 5000 && quiet_ms >= 5000) watch_cpu_mark();
        for (int s : kReports)
            if (before < s * 1000 && quiet_ms >= s * 1000)
                report_stall(fmt("%d s sin presentar, tras %llu cuadros", s, (unsigned long long)g_presented.load()), s);
    }
};
void start_stall_watch() {   // con la primera swapchain: antes no hay nada que presentar
    static std::once_flag once;
    std::call_once(once, [] {
        std::thread([] {
            constexpr int kTick = 250;
            for (StallWatch w;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(kTick));
                w.tick(kTick, (activity_paused() || (g_plat && g_plat->window_minimized && g_plat->window_minimized())) && watch_looper_alive());
            }
        }).detach();
    });
}

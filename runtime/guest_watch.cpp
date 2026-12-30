// guest_watch.cpp — ver guest_watch.hpp.
#include "guest_watch.hpp"

#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include "rt_host.hpp"
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/syscall.h>
#endif

namespace rt {
namespace {

constexpr int kEvents = 32, kFrames = 12, kHeld = 8, kHost = 6;
constexpr uint64_t kReader = 1;   // en held: rwlock tomado para leer (las direcciones son múltiplos de 4)

struct Event {
    std::atomic<const char*> name{nullptr};
    std::atomic<uint64_t> obj{0}, mutex{0};
    std::atomic<int64_t> start{0}, end{0};   // end 0: en curso
};
struct Slot {   // lo escribe su hilo; lo lee quien informa
    std::atomic<uint32_t> tid{0};   // 0: sitio libre
    std::atomic<uint64_t> fn{0}, thread{0};   // thread: su pthread_t, el que recibe pthread_join
    std::atomic<uint32_t> events{0};   // cuántas llamadas lleva: la última está en ring[(events - 1) % kEvents]
    Event ring[kEvents];
    std::atomic<uint64_t> frames[kFrames]{};   // pila de la última llamada que podía esperar
    std::atomic<uint64_t> held[kHeld]{};
    std::atomic<int> host_depth{0};
    struct { std::atomic<const char*> name{nullptr}; std::atomic<uint64_t> obj{0}; std::atomic<int64_t> start{0}; } host[kHost];
};
// El último aviso (signal, post, unlock) a cada objeto. shortcut: dos objetos con el mismo hueco se pisan; entonces sale "sin apuntar".
struct Notice {
    std::atomic<uint64_t> obj{0};
    std::atomic<uint32_t> tid{0};
    std::atomic<const char*> name{nullptr};
    std::atomic<int64_t> at{0};
};
Notice g_notices[4096];
Notice& notice(uint64_t obj) { return g_notices[(obj >> 2) * 0x9E3779B97F4A7C15ull >> 52]; }
Slot g_slots[96];
thread_local Slot* t_slot = nullptr;
std::atomic<int64_t> g_looper{0};   // última vuelta del ALooper del juego: INT64_MAX mientras espera dentro

int64_t now_ns() { return std::chrono::nanoseconds(std::chrono::steady_clock::now().time_since_epoch()).count(); }
constexpr auto kRelaxed = std::memory_order_relaxed;

uint32_t os_tid() {
#ifdef _WIN32
    return GetCurrentThreadId();
#else
    return (uint32_t)syscall(SYS_gettid);
#endif
}

Slot& slot() {
    if (t_slot) return *t_slot;
    static thread_local struct End { ~End() { watch_thread_end(); } } end;   // para los hilos del port, que no tienen ThreadState
    (void)&end;
    // shortcut: a partir del hilo 97 a la vez comparten un sitio que no sale en el informe; el juego usa unos 40.
    static Slot spare;
    const uint32_t id = os_tid();
    t_slot = &spare;
    for (auto& s : g_slots)
        if (uint32_t free = 0; s.tid.compare_exchange_strong(free, id)) { t_slot = &s; break; }
    const pthread_t self = pthread_self();
    uint64_t v = 0;
    std::memcpy(&v, &self, sizeof self);
    t_slot->thread = v;
    return *t_slot;
}

void hold(Slot& s, uint64_t obj) {
    for (auto& h : s.held)
        if (!h.load(kRelaxed)) return h.store(obj, kRelaxed);
}
// shortcut: si lo suelta otro hilo, sigue apuntado en el que lo tomó; el juego no lo hace con sus mutex.
void release(Slot& s, uint64_t obj) {
    for (auto& h : s.held)
        if ((h.load(kRelaxed) & ~kReader) == obj) return h.store(0, kRelaxed);
}

std::string fmt(const char* f, ...) {
    char b[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}
std::string where(uint64_t a) { return a - g_base < image_span() ? fmt("img+0x%llx", (unsigned long long)(a - g_base)) : fmt("0x%llx", (unsigned long long)a); }

// CPU de un hilo del proceso, o de todo el proceso con tid 0, en ms; -1 si ya no existe.
double cpu_ms(uint32_t tid) {
#ifdef _WIN32
    FILETIME made, gone, kernel, user;
    BOOL ok;
    if (!tid) ok = GetProcessTimes(GetCurrentProcess(), &made, &gone, &kernel, &user);
    else {
        HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid);
        if (!h) return -1;
        ok = GetThreadTimes(h, &made, &gone, &kernel, &user);
        CloseHandle(h);
    }
    auto ms = [](const FILETIME& t) { return (((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime) / 1e4; };
    return ok ? ms(kernel) + ms(user) : -1;
#else
    if (!tid) {
        timespec t{};
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
        return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
    }
    FILE* f = std::fopen(fmt("/proc/self/task/%u/stat", tid).c_str(), "r");
    if (!f) return -1;
    char b[512];
    b[std::fread(b, 1, sizeof b - 1, f)] = 0;
    std::fclose(f);
    unsigned long user = 0, kernel = 0;
    const char* p = std::strrchr(b, ')');   // el nombre puede llevar espacios
    if (!p || std::sscanf(p + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &user, &kernel) != 2) return -1;
    return (user + kernel) * 1e3 / sysconf(_SC_CLK_TCK);
#endif
}
std::string thread_name(uint32_t tid) {
    char b[64]{};
#ifdef _WIN32
    // Windows 10 1607 o posterior; pthread_setname_np lo pone ahí.
    using Get = HRESULT(WINAPI*)(HANDLE, PWSTR*);
    static const auto get = reinterpret_cast<Get>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("kernelbase.dll"), "GetThreadDescription")));
    HANDLE h = get ? OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid) : nullptr;
    if (!h) return b;
    PWSTR w = nullptr;
    if (get(h, &w) >= 0 && w) WideCharToMultiByte(CP_UTF8, 0, w, -1, b, sizeof b - 1, nullptr, nullptr), LocalFree(w);
    CloseHandle(h);
#else
    if (FILE* f = std::fopen(fmt("/proc/self/task/%u/comm", tid).c_str(), "r")) {
        b[std::fread(b, 1, sizeof b - 1, f)] = 0;
        b[std::strcspn(b, "\n")] = 0;
        std::fclose(f);
    }
#endif
    return b;
}
// Solo la usan los que informan. try_lock: si coinciden dos, el segundo se queda sin CPU, no esperando.
std::mutex g_cpu_mu;
std::map<uint32_t, double> g_cpu;
int64_t g_cpu_at = 0;

std::mutex g_note_mu;   // solo para copiar cadenas
std::map<std::string, std::string> g_notes;

}  // namespace

Watch watch_kind(const std::string& n) {
    static const std::map<std::string, Watch> kinds{
        {"pthread_mutex_lock", Watch::LOCK}, {"pthread_mutex_trylock", Watch::TRYLOCK}, {"pthread_mutex_unlock", Watch::UNLOCK},
        {"pthread_rwlock_rdlock", Watch::RDLOCK}, {"pthread_rwlock_wrlock", Watch::LOCK}, {"pthread_rwlock_unlock", Watch::UNLOCK},
        {"pthread_cond_signal", Watch::NOTIFY}, {"pthread_cond_broadcast", Watch::NOTIFY}, {"sem_post", Watch::NOTIFY},
        {"pthread_cond_wait", Watch::COND}, {"pthread_cond_timedwait", Watch::COND}, {"ALooper_pollOnce", Watch::LOOPER}};
    static const std::set<std::string> calls{
        "pthread_mutex_init", "pthread_mutex_destroy", "pthread_cond_init", "pthread_cond_destroy",
        "pthread_create", "pthread_join", "pthread_once", "sem_init", "sem_wait", "usleep", "nanosleep", "sleep", "sched_yield", "select",
        "open", "read", "write", "pread64", "close", "fsync", "fopen", "fread", "fwrite", "fflush", "fclose", "stat", "opendir", "rename", "remove"};
    const auto it = kinds.find(n);
    return it != kinds.end() ? it->second : calls.count(n) || n.starts_with("vk") ? Watch::CALL : Watch::NO;
}

void WatchScope::begin(const char* name) {
    Slot& s = slot();
    obj_ = c_->x[0];
    if (kind_ == Watch::COND) release(s, mutex_ = c_->x[1]);
    if (kind_ == Watch::UNLOCK) release(s, obj_);
    if (kind_ == Watch::LOOPER) g_looper = INT64_MAX;
    const int64_t now = now_ns();
    if (kind_ == Watch::UNLOCK || kind_ == Watch::NOTIFY) {
        Notice& n = notice(obj_);
        n.obj.store(obj_, kRelaxed), n.tid.store(s.tid.load(kRelaxed), kRelaxed), n.name.store(name, kRelaxed), n.at.store(now, kRelaxed);
    }
    event_ = s.events.load(kRelaxed);
    Event& e = s.ring[event_ % kEvents];
    e.name.store(name, kRelaxed), e.obj.store(obj_, kRelaxed), e.mutex.store(mutex_, kRelaxed);
    e.start.store(now, kRelaxed), e.end.store(0, kRelaxed);
    if (kind_ != Watch::UNLOCK && kind_ != Watch::NOTIFY && kind_ != Watch::TRYLOCK) {   // como guest_backtrace(): x30 y la cadena de x29, sin salir de su pila
        s.frames[0].store(c_->x[30], kRelaxed);
        uint64_t fp = c_->x[29];
        int n = 1;
        for (; n < kFrames && fp && !(fp & 15) && fp >= c_->stack_lo && fp + 16 <= c_->stack_hi; n++) {
            const uint64_t lr = ld<uint64_t>(fp + 8), next = ld<uint64_t>(fp);
            if (!lr) break;
            s.frames[n].store(lr, kRelaxed);
            fp = next > fp ? next : 0;
        }
        if (n < kFrames) s.frames[n].store(0, kRelaxed);
    }
    s.events.store(event_ + 1, std::memory_order_release);
}

void WatchScope::end() {
    Slot& s = slot();
    const bool ok = (uint32_t)c_->x[0] == 0;
    if ((kind_ == Watch::LOCK || kind_ == Watch::TRYLOCK) && ok) hold(s, obj_);
    if (kind_ == Watch::RDLOCK && ok) hold(s, obj_ | kReader);
    if (kind_ == Watch::COND) hold(s, mutex_);
    const int64_t now = now_ns();
    if (kind_ == Watch::LOOPER) g_looper = now;
    // Si dentro hubo más llamadas (pthread_once, callbacks), su sitio puede ser ya de otra.
    if (s.events.load(kRelaxed) - event_ <= (uint32_t)kEvents) s.ring[event_ % kEvents].end.store(now, kRelaxed);
}

WatchHost::WatchHost(const char* name, const void* object) {
    Slot& s = slot();
    const int d = s.host_depth.load(kRelaxed);
    if (d < kHost) {
        s.host[d].name.store(name, kRelaxed), s.host[d].obj.store(reinterpret_cast<uint64_t>(object), kRelaxed);
        s.host[d].start.store(now_ns(), kRelaxed);
    }
    s.host_depth.store(d + 1, std::memory_order_release);
}
WatchHost::~WatchHost() { slot().host_depth.fetch_sub(1, std::memory_order_release); }

bool WatchedMutex::try_lock() {
    if (!mu_.try_lock()) return false;
    hold(slot(), reinterpret_cast<uint64_t>(this));
    return true;
}
void WatchedMutex::lock() {
    if (try_lock()) return;
    WatchHost waiting(name_, this);
    mu_.lock();
    hold(slot(), reinterpret_cast<uint64_t>(this));
}
void WatchedMutex::unlock() {
    release(slot(), reinterpret_cast<uint64_t>(this));
    mu_.unlock();
}

void watch_thread_start(uint64_t fn) { slot().fn = fn; }
void watch_thread_end() {
    if (!t_slot) return;
    Slot& s = *t_slot;
    t_slot = nullptr;
    s.events = 0, s.fn = 0, s.thread = 0, s.frames[0] = 0, s.host_depth = 0;
    for (auto& h : s.held) h = 0;
    s.tid = 0;
}

bool watch_looper_alive() {
    const int64_t t = g_looper;
    return t == INT64_MAX || (t && now_ns() - t < 2'000'000'000);
}

void watch_cpu_mark() {
    std::unique_lock l(g_cpu_mu, std::try_to_lock);
    if (!l) return;
    g_cpu.clear();
    g_cpu[0] = cpu_ms(0), g_cpu_at = now_ns();
    for (auto& s : g_slots)
        if (const uint32_t id = s.tid) g_cpu[id] = cpu_ms(id);
}

std::string watch_report() {
    std::map<uint32_t, double> before;
    int64_t since = 0;
    if (std::unique_lock l(g_cpu_mu, std::try_to_lock); l) before = g_cpu, since = g_cpu_at;
    const int64_t now = now_ns();
    auto secs = [&](int64_t t) { return std::max<int64_t>(0, now - t) / 1e9; };
    auto used = [&](uint32_t id) {
        const double ms = cpu_ms(id), old = before.count(id) ? before[id] : 0;
        return ms < 0 ? 0 : std::max(0.0, ms - old);
    };
    // Quién tiene lo que se espera, y quién avisó ahí por última vez.
    auto awaited = [&](uint64_t obj, const char* call) {
        std::string t;
        if (!obj || !std::strncmp(call, "vk", 2)) return t;
        bool found = false;
        if (!std::strcmp(call, "pthread_join")) {
            for (auto& o : g_slots)
                if (o.tid && o.thread == obj) found = true, t += fmt("     espera a que termine el hilo %u\n", o.tid.load());
            return found ? t : t + "     ese hilo ya no está\n";
        }
        for (auto& o : g_slots)
            for (auto& h : o.held)
                if (const uint64_t v = h; (v & ~kReader) == obj && o.tid)
                    found = true, t += "     " + where(obj) + fmt(" lo tiene el hilo %u%s\n", o.tid.load(), v & kReader ? " (lectura)" : "");
        if (!found) t += "     " + where(obj) + ": ningún hilo lo tiene\n";
        const Notice& n = notice(obj);
        const char* name = n.name;
        return t + (name && n.obj == obj ? fmt("     último aviso: %s del hilo %u hace %.3f s\n", name, n.tid.load(), secs(n.at)) : "     último aviso: ninguno apuntado\n");
    };
    std::string out;
    double guest = 0;
    for (auto& s : g_slots) {
        const uint32_t id = s.tid;
        if (!id) continue;
        const double cpu = used(id);
        guest += cpu;
        out += fmt("-- hilo %u \"%s\"", id, thread_name(id).c_str());
        if (const uint64_t fn = s.fn) out += ", empezó en " + guest_symbol(fn);
        out += fmt("; CPU %.0f ms\n", cpu);

        const uint32_t count = s.events.load(std::memory_order_acquire);
        const uint32_t first = count > (uint32_t)kEvents ? count - kEvents : 0;
        bool waiting = false;
        const int depth = std::min(s.host_depth.load(std::memory_order_acquire), kHost);
        for (int i = 0; i < depth; i++)
            if (const char* n = s.host[i].name)
                out += fmt("   en el port: %s desde hace %.3f s\n", n, secs(s.host[i].start)) + awaited(s.host[i].obj, "");
        auto object = [&](const Event& e) {
            std::string t = " " + where(e.obj);
            if (const uint64_t m = e.mutex) t += " con mutex " + where(m);
            return t;
        };
        for (uint32_t i = first; i < count; i++) {
            const Event& e = s.ring[i % kEvents];
            const char* call = e.name;
            if (!call || e.end) continue;
            waiting = true;
            out += fmt("   en %s", call) + object(e) + fmt(" desde hace %.3f s", secs(e.start));
            out += "\n" + awaited(e.obj, call) + awaited(e.mutex, "");
        }
        if (!waiting) out += count ? "   en código del juego o en una llamada que no se apunta\n" : "   sin llamadas apuntadas\n";
        std::string held;
        for (auto& h : s.held)
            if (const uint64_t v = h) held += " " + where(v & ~kReader) + (v & kReader ? " (lectura)" : "");
        if (!held.empty()) out += "   tiene:" + held + "\n";
        if (count) out += "   pila de la última espera:\n";
        for (auto& f : s.frames) {
            const uint64_t a = f;
            if (!a || !count) break;
            out += "     " + guest_symbol(a) + "\n";
        }
        if (count) out += "   últimas llamadas (hace cuánto, cuánto duró):\n";
        for (uint32_t i = first; i < count; i++) {
            const Event& e = s.ring[i % kEvents];
            const char* call = e.name;
            if (!call) continue;
            const int64_t start = e.start, end = e.end;
            out += fmt("     %.6f s  %s", secs(start), call) + object(e) + (end ? fmt("  %.3f ms\n", std::max<int64_t>(0, end - start) / 1e6) : "  en curso\n");
        }
    }
    const double all = used(0);
    std::string head = since ? fmt("CPU en los últimos %.1f s: ", secs(since)) : "CPU desde el arranque: ";
    head += fmt("%.0f ms en total; los hilos de abajo, %.0f ms; driver y demás, %.0f ms\n", all, guest, std::max(0.0, all - guest));
    watch_cpu_mark();
    return head + out;
}

void host_note(const std::string& key, const std::string& value) {
    std::lock_guard l(g_note_mu);
    g_notes[key] = value;
}
std::string host_report() {
    auto clock = [](clockid_t id) {
        timespec t{};
        clock_gettime(id, &t);
        return (double)t.tv_sec + t.tv_nsec / 1e9;
    };
#ifdef _WIN32
    const double up = GetTickCount64() / 1e3;
#else
    const double up = clock(CLOCK_BOOTTIME);
#endif
    const char* kb = std::getenv("PB3_MEMTOTAL_KB");
    std::string s = fmt("equipo: encendido hace %.2f días; %u hilos de CPU; CLOCK_REALTIME %.3f, CLOCK_MONOTONIC %.3f, steady_clock %.3f; memoria del juego %d MB",
                        up / 86400, std::thread::hardware_concurrency(), clock(CLOCK_REALTIME), clock(CLOCK_MONOTONIC), now_ns() / 1e9,
                        kb ? std::atoi(kb) / 1024 : 0);
    std::lock_guard l(g_note_mu);
    for (auto& [k, v] : g_notes) s += "; " + k + ": " + v;
    return s;
}

}  // namespace rt

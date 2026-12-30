// test_litmus — banco de concurrencia de la tarea 4 (y del shim de pthread_create, tarea 6).
//
// Carga liblitmus.so (tests/litmus/litmus.c, AArch64) recompilado con un modo de memoria
// (plain/volatile/relaxed/hybrid: un ejecutable por modo) y ejecuta cada litmus en un proceso
// hijo con plazo: si no termina a tiempo se mata y se informa "COLGADO". Los hilos los crea el
// anfitrión (std::thread), cada uno con su Ctx, salvo en run_pthreads, donde los crea el
// invitado con el import pthread_create.
//
// Uso: test_litmus liblitmus.so [plazo_s] [repeticiones]
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "rt_host.hpp"

namespace {

const int kThreads = std::getenv("PB3_LITMUS_HILOS") ? std::atoi(std::getenv("PB3_LITMUS_HILOS")) : 4;   // par, hasta 32

uint64_t fn(const char* name) {
    uint64_t a = rt::export_addr(name);
    if (!a) { std::fprintf(stderr, "no existe %s\n", name); std::exit(3); }
    return a;
}
// Llama a una función invitada con hasta 3 argumentos enteros desde un Ctx propio del hilo.
uint64_t gcall(rt::Ctx* c, const char* name, uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0) {
    c->x[0] = a0, c->x[1] = a1, c->x[2] = a2;
    return rt::call(c, rt::g_base + fn(name));
}

// Cada litmus devuelve "" si el resultado es correcto o la descripción del error.
std::string t_spin() {
    alignas(64) static int flag = 0;
    static std::atomic<bool> set_done{false};
    bool early = false;
    std::thread a([&] {
        gcall(rt::thread_ctx(), "spin_wait", (uint64_t)&flag);
        early = !set_done.load();   // volver antes de spin_set también es un fallo (bucle eliminado)
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));   // que el otro ya esté esperando
    set_done = true;
    gcall(rt::thread_ctx(), "spin_set", (uint64_t)&flag);
    a.join();
    return early ? "spin_wait volvió sin que el flag cambiara" : "";
}
std::string t_prodcons() {
    struct Slot { int full, data; };
    alignas(64) static Slot s = {0, 0};
    constexpr int N = 200000;
    int64_t sum = 0;
    std::thread p([] { gcall(rt::thread_ctx(), "produce", (uint64_t)&s, N); });
    std::thread q([&] { sum = (int64_t)gcall(rt::thread_ctx(), "consume", (uint64_t)&s, N); });
    p.join();
    q.join();
    const int64_t want = (int64_t)N * (N + 1) / 2;
    return sum == want ? "" : "suma " + std::to_string(sum) + " (esperada " + std::to_string(want) + ")";
}
std::string t_counter(const char* f) {
    alignas(64) static long cnt;
    cnt = 0;
    const int T = kThreads, N = 4000000 / T;
    std::vector<std::thread> th;
    for (int i = 0; i < T; i++) th.emplace_back([f, N] { gcall(rt::thread_ctx(), f, (uint64_t)&cnt, N); });
    for (auto& t : th) t.join();
    return cnt == (long)T * N ? "" : "contador " + std::to_string(cnt) + " (esperado " + std::to_string((long)T * N) + ")";
}
std::string t_mp() {
    for (int round = 0; round < 20000; round++) {
        alignas(64) static int data, flag;
        data = 0, flag = 0;
        int got = -1;
        std::thread r([&] { got = (int)gcall(rt::thread_ctx(), "mp_recv", (uint64_t)&data, (uint64_t)&flag); });
        gcall(rt::thread_ctx(), "mp_send", (uint64_t)&data, (uint64_t)&flag, (uint64_t)(round + 1));
        r.join();
        if (got != round + 1) return "ronda " + std::to_string(round) + ": leído " + std::to_string(got);
    }
    return "";
}
std::string t_pthreads() {
    alignas(64) static long cnt = 0;
    long r = (long)gcall(rt::thread_ctx(), "run_pthreads", (uint64_t)&cnt, kThreads, 250000);
    if (r != kThreads * 250000L) return "run_pthreads devolvió " + std::to_string(r);
    return cnt == kThreads * 250000L ? "" : "contador " + std::to_string(cnt);
}

// Tarea 6: shims que llaman de vuelta al invitado.
std::string t_qsort() {
    std::vector<int> v(2000);
    uint32_t s = 7;
    for (int& x : v) x = (int)((s = s * 1103515245 + 12345) >> 8) % 100000;
    long bad = (long)gcall(rt::thread_ctx(), "sort_ints", (uint64_t)v.data(), v.size());
    long once = (long)gcall(rt::thread_ctx(), "once_twice");
    if (bad) return std::to_string(bad) + " pares desordenados";
    return once == 1 ? "" : "pthread_once ejecutó init " + std::to_string(once) + " veces";
}
std::string t_keys() {
    long r = (long)gcall(rt::thread_ctx(), "key_dtors", 8);
    return r == 36 ? "" : "suma de destructores " + std::to_string(r) + " (esperada 36)";
}
std::string t_atexit() {
    gcall(rt::thread_ctx(), "reg_atexit");
    rt::run_atexit(rt::thread_ctx());
    long r = (long)gcall(rt::thread_ctx(), "get_atexit_val");
    return r == 75 ? "" : "valor " + std::to_string(r) + " (esperado 75: orden inverso)";
}
// Tarea 3 de M3: mutex/cond/rwlock de bionic sobre la memoria del invitado.
std::string t_condvar() {
    constexpr int N = 100000;
    long r = (long)gcall(rt::thread_ctx(), "condvar_prodcons", N);
    return r == (long)N * (N + 1) / 2 ? "" : "suma " + std::to_string(r);
}
std::string t_reuse() {
    long r = (long)gcall(rt::thread_ctx(), "mutex_reuse", 200);
    if (r < 0) return "ronda " + std::to_string(-1 - r) + ": el mutex reinicializado seguía bloqueado";
    return r > 0 ? "" : "malloc nunca reutilizó la dirección (la prueba no prueba nada)";
}
std::string t_recursive() {
    long r = (long)gcall(rt::thread_ctx(), "mutex_recursive");
    return r == 0 ? "" : "fallo en el paso " + std::to_string(r) + " (ver litmus.c, 7c)";
}
std::string t_trylock() {
    long r = (long)gcall(rt::thread_ctx(), "mutex_trylock");
    return r == 0 ? "" : "fallo en el paso " + std::to_string(r) + " (ver litmus.c, 7d)";
}
std::string t_rwlock() {
    const int T = kThreads, N = 160000 / T / 8 * 8;
    long r = (long)gcall(rt::thread_ctx(), "rwlock_test", T, N);
    long cnt = r / 100, maxr = r % 100, want = (long)T * (N / 8);
    if (cnt != want) return "contador de escritores " + std::to_string(cnt) + " (esperado " + std::to_string(want) + ")";
    return maxr >= 2 ? "" : "nunca hubo dos lectores a la vez (máximo " + std::to_string(maxr) + ")";
}
std::string t_static_reuse() {
    return gcall(rt::thread_ctx(), "static_reuse") == 0 ? "" : "la condvar conservó el reloj del objeto anterior";
}
std::string t_condvar_many() {
    const int T = kThreads, N = 80000 / T;
    long r = (long)gcall(rt::thread_ctx(), "condvar_many", T, N), want = T / 2 * ((long)N * (N + 1) / 2);
    return r == want ? "" : "suma " + std::to_string(r) + " (esperada " + std::to_string(want) + ")";
}
// __cxa_throw debe abortar con el backtrace del invitado: thrower <- throw_outer.
std::string t_throw() {
    static int dummy;
    std::fflush(nullptr);
    if (!std::freopen("/dev/null", "w", stdout)) return "freopen";
    gcall(rt::thread_ctx(), "throw_outer", (uint64_t)&dummy);
    return "no abortó";
}

// Ejecuta f en un proceso hijo con plazo. 0 ok, 1 resultado incorrecto, 2 colgado, 3 abortó.
int run_child(const char* name, const std::function<std::string()>& f, double timeout_s) {
    auto t0 = std::chrono::steady_clock::now();
    std::fflush(stdout);   // si no, el hijo hereda y repite lo que haya en el búfer
    pid_t pid = fork();
    if (pid == 0) {
        std::string err = f();
        if (!err.empty()) std::fprintf(stderr, "    %s: %s\n", name, err.c_str());
        std::fflush(nullptr);
        _exit(err.empty() ? 0 : 1);
    }
    int st = 0;
    for (;;) {
        if (waitpid(pid, &st, WNOHANG) == pid) break;
        double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (el > timeout_s) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            std::printf("  %-12s COLGADO (más de %.0f s)\n", name, timeout_s);
            return 2;
        }
        usleep(2000);
    }
    double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : 3;
    std::printf("  %-12s %s (%.3f s)\n", name, code == 0 ? "OK" : code == 1 ? "RESULTADO INCORRECTO" : "ABORTÓ", el);
    return code;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "uso: %s liblitmus.so [plazo_s] [repeticiones]\n", argv[0]); return 2; }
    double timeout = argc > 2 ? std::atof(argv[2]) : 5;
    int reps = argc > 3 ? std::atoi(argv[3]) : 1;
    rt::load_image(argv[1]);
    struct T { const char* name; std::function<std::string()> f; };
    std::vector<T> tests = {
        {"spin_wait", t_spin}, {"prod/cons", t_prodcons}, {"cont_llsc", [] { return t_counter("count_llsc"); }},
        {"cont_lse", [] { return t_counter("count_lse"); }}, {"msg_pass", t_mp}, {"pthreads", t_pthreads},
        {"qsort+once", t_qsort}, {"key_dtors", t_keys}, {"atexit", t_atexit}, {"condvar", t_condvar},
        {"mutex_reuse", t_reuse}, {"mutex_recur", t_recursive}, {"trylock", t_trylock}, {"rwlock", t_rwlock},
        {"static_reuse", t_static_reuse}, {"condvar_many", t_condvar_many}};
    int worst = 0;
    for (int r = 0; r < reps; r++)
        for (auto& t : tests) worst = std::max(worst, run_child(t.name, t.f, timeout));
    // __cxa_throw: el hijo TIENE que abortar y dejar en stderr el backtrace con los dos marcos.
    {
        std::string log = "/tmp/test_litmus_throw." + std::to_string(getpid());
        std::fflush(nullptr);
        pid_t pid = fork();
        if (pid == 0) {
            if (!std::freopen(log.c_str(), "w", stderr)) _exit(9);
            std::setvbuf(stderr, nullptr, _IONBF, 0);   // freopen lo deja con búfer y abort() no lo vacía
            t_throw();
            _exit(0);
        }
        int st;
        waitpid(pid, &st, 0);
        std::ifstream f(log);
        std::string txt((std::istreambuf_iterator<char>(f)), {});
        std::remove(log.c_str());
        bool ok = WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT && txt.find("#0") != std::string::npos &&
                  txt.find("thrower") != std::string::npos && txt.find("throw_outer") != std::string::npos;
        std::printf("  %-12s %s\n", "cxa_throw", ok ? "OK (abortó con backtrace)" : "FALLO");
        std::printf("%s", txt.c_str());
        if (!ok) worst = std::max(worst, 1);
    }
    std::printf("resumen litmus: %s\n", worst == 0 ? "todo correcto" : worst == 2 ? "hay cuelgues" : "hay fallos");
    return worst;
}

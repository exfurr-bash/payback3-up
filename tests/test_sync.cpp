// test_sync — la rama de Windows de sync.cpp, compilada en Linux y sin juego: _WIN32 se define después de las cabeceras del sistema.
// Lo que se cuelga cuenta como fallo. tests/litmus prueba lo mismo desde código recompilado, con la rama del sistema en que corre.
#include <pthread.h>
#include <semaphore.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "rt_host.hpp"

#define _WIN32 1
#include "../runtime/sync.cpp"

static int g_bad = 0;
static void check(const char* what, const std::function<bool()>& f) {
    auto r = std::async(std::launch::async, f);
    const bool returned = r.wait_for(std::chrono::seconds(20)) == std::future_status::ready;
    const bool ok = returned && r.get();
    g_bad += !ok;
    std::printf("%s: %s\n", ok ? "bien" : returned ? "FALLA" : "FALLA (colgado)", what);
    std::fflush(stdout);
    if (!returned) std::_Exit(1);
}
static int call(const char* name, void* x0, void* x1 = nullptr, void* x2 = nullptr) {
    rt::Ctx c{};
    c.x[0] = (uint64_t)x0, c.x[1] = (uint64_t)x1, c.x[2] = (uint64_t)x2;
    rt::find_sync_shim(name)(&c);
    return (int)c.x[0];
}

int main() {
    alignas(16) static uint32_t rw[14], mu[10], cond[12], sem[4];
    check("tras escribir con un rwlock entran lectores y otro escritor", [] {
        for (int i = 0; i < 3; i++) {
            call("pthread_rwlock_wrlock", rw), call("pthread_rwlock_unlock", rw);
            std::thread([] { call("pthread_rwlock_rdlock", rw), call("pthread_rwlock_rdlock", rw); call("pthread_rwlock_unlock", rw), call("pthread_rwlock_unlock", rw); }).join();
        }
        return true;
    });
    check("un escritor excluye a todos y espera a los lectores", [] {
        long n = 0;
        std::atomic<int> readers{0};
        std::atomic<bool> bad{false};
        std::vector<std::thread> th;
        for (int t = 0; t < 16; t++)
            th.emplace_back([&] {
                for (int i = 0; i < 2000; i++) {
                    const bool writer = i % 8 == 0;
                    call(writer ? "pthread_rwlock_wrlock" : "pthread_rwlock_rdlock", rw);
                    if (writer) n++, bad = bad || readers;
                    else readers++, readers--;
                    call("pthread_rwlock_unlock", rw);
                }
            });
        for (auto& t : th) t.join();
        return n == 16 * 250 && !bad;
    });
    check("un mutex bloqueado cuya memoria se reutiliza a cero está libre", [] {
        std::thread([] { call("pthread_mutex_lock", mu); }).join();
        if (call("pthread_mutex_trylock", mu) != 16) return false;   // EBUSY
        std::memset(mu, 0, sizeof mu);
        return call("pthread_mutex_trylock", mu) == 0 && call("pthread_mutex_unlock", mu) == 0;
    });
    check("y puede pasar a ser recursivo", [] {
        std::memset(mu, 0, sizeof mu), mu[0] = 0x4000;
        const bool ok = !call("pthread_mutex_lock", mu) && !call("pthread_mutex_lock", mu) && !call("pthread_mutex_unlock", mu) && !call("pthread_mutex_unlock", mu);
        std::memset(mu, 0, sizeof mu);
        return ok;
    });
    check("un rwlock bloqueado cuya memoria se reutiliza a cero está libre", [] {
        call("pthread_rwlock_wrlock", rw);
        std::memset(rw, 0, sizeof rw);
        call("pthread_rwlock_rdlock", rw), call("pthread_rwlock_unlock", rw);
        return true;
    });
    check("una condvar reutilizada no conserva el reloj anterior", [] {
        int64_t monotonic = 2, past[2]{(int64_t)std::time(nullptr) - 1, 0};
        call("pthread_cond_init", cond, &monotonic);
        std::memset(cond, 0, sizeof cond);   // CLOCK_REALTIME
        call("pthread_mutex_lock", mu);
        const int r = call("pthread_cond_timedwait", cond, mu, past);
        call("pthread_mutex_unlock", mu);
        return r == 110;   // ETIMEDOUT
    });
    check("un semáforo reiniciado no conserva la cuenta", [] {
        rt::Ctx c{};
        for (uint64_t count : {3, 0}) c.x[0] = (uint64_t)sem, c.x[1] = 0, c.x[2] = count, rt::find_sync_shim("sem_init")(&c);
        std::atomic<bool> posted{false};
        bool ok = false;
        std::thread t([&] { call("sem_wait", sem), ok = posted; });
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        posted = true, call("sem_post", sem);
        t.join();
        return ok;
    });
    check("un sem_post anterior a todo no se pierde", [] {
        alignas(16) static uint32_t fresh[4];
        return call("sem_post", fresh) == 0 && call("sem_wait", fresh) == 0;
    });
    check("quien espera en un objeto que se reinicia recibe los avisos siguientes", [] {
        alignas(16) static uint32_t s2[4], c2[12], m2[10];
        rt::Ctx c{};
        c.x[0] = (uint64_t)s2;
        rt::find_sync_shim("sem_init")(&c);
        std::atomic<int> waiting{0};
        std::atomic<bool> go{false};
        std::thread a([&] { waiting++, call("sem_wait", s2); });
        std::thread b([&] {
            call("pthread_mutex_lock", m2), waiting++;
            while (!go) call("pthread_cond_wait", c2, m2);
            call("pthread_mutex_unlock", m2);
        });
        while (waiting < 2) std::this_thread::yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        c.x[0] = (uint64_t)s2, rt::find_sync_shim("sem_init")(&c);
        call("pthread_cond_init", c2);
        call("sem_post", s2);
        call("pthread_mutex_lock", m2), go = true, call("pthread_mutex_unlock", m2);
        call("pthread_cond_signal", c2);
        a.join(), b.join();
        return true;
    });
    check("16 hilos y una condvar: no se pierde ningún aviso", [] {
        static uint32_t full[12];
        std::memset(cond, 0, sizeof cond);
        int queued = 0;
        std::vector<std::thread> th;
        for (int t = 0; t < 16; t++)
            th.emplace_back([&, t] {
                uint32_t* mine = t & 1 ? cond : full;
                for (int i = 0; i < 4000; i++) {
                    call("pthread_mutex_lock", mu);
                    while (queued == (t & 1 ? 0 : 4)) call("pthread_cond_wait", mine, mu);
                    queued += t & 1 ? -1 : 1;
                    call("pthread_cond_signal", t & 1 ? full : cond);
                    call("pthread_mutex_unlock", mu);
                }
            });
        for (auto& t : th) t.join();
        return queued == 0;
    });
    std::printf("sync: %s\n", g_bad ? "FALLA" : "correcta");
    return g_bad != 0;
}

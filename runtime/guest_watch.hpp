// guest_watch.hpp — qué hace cada hilo del juego, para atasco.txt (vk_watch.inc).
//
// Cada hilo apunta en su propio sitio las llamadas que pueden esperar (mutex, condvars, semáforos, hilos, sueños, ficheros), las de
// Vulkan y quién las hizo; al esperar, también su pila. Las esperas del port y sus enganches, solo mientras duran (WatchHost). Quien informa solo lee esos atómicos: no toma mutex del juego, no para ningún hilo ni toca
// la pila o los registros de otro, así que no puede bloquear ni cerrar el juego. Puede ver mezcladas dos llamadas seguidas.
#pragma once

#include <cstdint>
#include <mutex>
#include <string>

#include "recomp_rt.hpp"

namespace rt {

enum class Watch : uint8_t { NO, CALL, LOCK, RDLOCK, TRYLOCK, UNLOCK, NOTIFY, COND, LOOPER };
Watch watch_kind(const std::string& import);

class WatchScope {
public:
    WatchScope(Ctx* c, const char* name, Watch kind) : c_(c), kind_(kind) { if (kind != Watch::NO) begin(name); }
    ~WatchScope() { if (kind_ != Watch::NO) end(); }
    WatchScope(const WatchScope&) = delete;

private:
    void begin(const char* name);
    void end();
    Ctx* const c_;
    const Watch kind_;
    uint32_t event_ = 0;
    uint64_t obj_ = 0, mutex_ = 0;
};

// Código del port en curso en este hilo: un enganche, una espera. name tiene que ser un literal.
class WatchHost {
public:
    explicit WatchHost(const char* name, const void* object = nullptr);
    ~WatchHost();
    WatchHost(const WatchHost&) = delete;
};
// Mutex del port que, al esperarlo, sale en el informe con su dueño.
class WatchedMutex {
public:
    explicit WatchedMutex(const char* name) : name_(name) {}
    bool try_lock();
    void lock();
    void unlock();

private:
    const char* const name_;
    std::recursive_mutex mu_;
};

void watch_thread_start(uint64_t fn);   // función del juego con la que empieza este hilo
void watch_thread_end();

bool watch_looper_alive();       // el hilo del juego está atendiendo su ALooper, o lo hizo hace menos de 2 s
void watch_cpu_mark();           // la CPU del informe siguiente se cuenta desde aquí
std::string watch_report();      // un bloque por hilo; la CPU, desde el informe o la marca anterior

// Datos del equipo para los registros ("audio", "mandos").
void host_note(const std::string& key, const std::string& value);
std::string host_report();

}  // namespace rt

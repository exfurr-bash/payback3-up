// rt_host.hpp — API del runtime para el programa anfitrión (tests, y más adelante el juego).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "recomp_rt.hpp"

namespace rt {

// Tablas que genera tools/recomp (table.cpp de cada conjunto).
struct FnEntry { uint64_t off; GuestFn fn; const char* name; };
extern const FnEntry g_fn_table[];
extern const size_t g_fn_count;
extern const char* const g_import_names[];
extern const size_t g_import_count;

// Un "shim" implementa un import (función de libc/libm/...) leyendo los argumentos del Ctx
// según el ABI AArch64 (x0..x7 enteros/punteros, v0..v7 coma flotante) y dejando el
// resultado en x0 o v0.
using Shim = void (*)(Ctx*);
Shim find_shim(const std::string& name);         // nullptr si no está implementado
void* find_data_import(const std::string& name); // objetos de datos importados (__sF, stderr...)
void set_guest_localtime_utc();                 // antes de ejecutar código invitado, conserva UTC en su localtime()

// Carga el .so: reserva memoria (alineada a 16 KB, o en fixed_base si != 0), copia los PT_LOAD,
// aplica RELR + RELA + JMPREL y resuelve imports. Deja g_base apuntando a la imagen.
void load_image(const std::string& so_path, uint64_t fixed_base = 0);

// ---------------------------------------------------------------- modo "disposición del oráculo"
// Para comparar memoria byte a byte con tools/py/oracle.py (DT_INIT_ARRAY, JNI_OnLoad): se pone a
// true ANTES de load_image(so, kOracleBase). Entonces todo lo que puede acabar guardado en .data/.bss
// cae en las mismas direcciones que en el oráculo:
//   handles de imports en 0x0E000000 (mismo orden: el de las relocaciones), heap "bump" en
//   0x10000000 (alineación 16, sin reutilizar, como oracle.alloc), pila del primer Ctx en
//   0x0F000000 (8 MB) y gettid() = 1000.
extern bool g_oracle_layout;
constexpr uint64_t kOracleBase = 0x40000000, kOracleHandles = 0x0E000000, kOracleStack = 0x0F000000,
                   kOracleHeap = 0x10000000, kOracleHeapSize = 512ull << 20;

// ---------------------------------------------------------------- hilos (runtime/threads.cpp)
// Cada hilo REAL del anfitrión que ejecuta código invitado tiene su Ctx, su pila de 8 MB y su
// bloque TLS estilo bionic (tpidr_el0 -> slot 0; slot 5 = +0x28 = canario de pila; slot 1 =
// "pthread_internal_t" falso). Se crea al primer uso y se libera al terminar el hilo (después
// de ejecutar los destructores de pthread_key_create del invitado).
Ctx* thread_ctx();
// Contexto suelto (no ligado al hilo): para tests que quieren un estado limpio.
Ctx* new_ctx();

// Llama a código invitado en la dirección ABSOLUTA guest_addr (función recompilada o handle de
// import). Los argumentos enteros/punteros van a x0..x7 (si no se pasa ninguno, se usan los que
// ya haya en c->x). Devuelve x0.
// Reentrante: se puede usar desde dentro de un shim (qsort, pthread_once, __cxa_atexit...) con
// el MISMO Ctx: la función llamada usa la pila por debajo del sp actual del invitado y respeta
// los registros callee-saved; los caller-saved (x0..x18, x30, v0..v7) los puede pisar, igual
// que la llamada original del invitado al import que estamos implementando.
uint64_t call_addr(Ctx* c, uint64_t guest_addr);
template <class... A> uint64_t call(Ctx* c, uint64_t guest_addr, A... args) {
    static_assert(sizeof...(A) <= 8, "AAPCS64: como mucho 8 argumentos en registros");
    int i = 0;
    ((c->x[i++] = (uint64_t)args), ...);
    (void)i;
    return call_addr(c, guest_addr);
}

// Destructores registrados con __cxa_atexit, en orden inverso (lo hace exit() en Android).
void run_atexit(Ctx* c);
// Lista (función, argumento) de lo registrado con __cxa_atexit, para comparar con el oráculo.
struct AtexitEntry { uint64_t fn, arg, dso; };
const std::vector<AtexitEntry>& atexit_list();

// ---------------------------------------------------------------- JNI falso (runtime/jni.cpp)
// JavaVM* para pasar a JNI_OnLoad (crea las tablas la primera vez). Ver jni.cpp.
uint64_t jni_vm();
struct JniNative { std::string cls, name, sig; uint64_t fn; };   // fn: dirección absoluta invitada
const std::vector<JniNative>& jni_natives();   // lo registrado con RegisterNatives, en orden
std::string java_calls();   // métodos Java que llamó el juego, con su resultado y cuántas veces
const std::vector<std::string>& jni_log();     // una línea por llamada JNI: "FindClass(\"...\") = 0x..."

// Duerme ns en el hilo actual. En Windows cede el turno durante el último milisegundo, que su temporizador no afina más.
void sleep_ns(int64_t ns);

// "FUN_x+0x1c" para una dirección absoluta del invitado (nombres de functions.json).
std::string guest_symbol(uint64_t addr);
// Backtrace del invitado: x30 y luego la cadena de registros de marco (x29 -> [x29], [x29+8]).
std::string guest_backtrace(const Ctx* c);

// Dirección (relativa) de un símbolo exportado por el .so; 0 si no existe.
uint64_t export_addr(const std::string& name);
uint64_t image_span();   // bytes que ocupa la imagen cargada
// El .so del juego tiene que ser el de target.hpp (sha256): si no, sale con un mensaje claro. La llaman los programas
// que cargan el juego (load_image sirve para cualquier .so).
void check_target(const std::string& so);

// ---------------------------------------------------------------- libbionic (M3, tarea 1)
// Carga la libbionic.so recompilada (libm.a del NDK + rand/qsort/strto* de libc.a). Hay que
// llamarla ANTES de load_image(): los imports del juego que libbionic define se enlazan a ella.
void load_bionic(const std::string& so_path);
uint64_t bionic_addr(const std::string& name);   // dirección absoluta de una función de libbionic (0 si no está)

// Mutex/cond/rwlock del invitado tocados por los shims (runtime/sync.cpp): dirección y tamaño.
// Sus bytes tienen formato glibc, así que se enmascaran al comparar memoria con el oráculo.
std::vector<std::pair<uint64_t, uint32_t>> sync_objects();

// Handles con shim propio (JNI y objetos Android falsos) y su nombre.
uint64_t register_handle(const std::string& name, Shim s);
const std::string* handle_name(uint64_t addr);

}  // namespace rt

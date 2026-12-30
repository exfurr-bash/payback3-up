// litmus.c — banco sintético de concurrencia (tarea 4 de M2). NO es código del juego.
//
// Se compila a un .so AArch64 sin libc:
//   clang --target=aarch64-linux-android28 -O2 -shared -nostdlib -mno-outline-atomics ...
// y se recompila con el MISMO pipeline que libpayback3.so (Ghidra -> reconcile -> recomp).
// Los hilos los crea el anfitrión (tests/test_litmus.cpp), salvo run_pthreads(), que usa el
// import pthread_create para probar el shim del runtime (tarea 6).
//
// Lo importante es cómo queda en ARM: un load atómico "relaxed" es un ldr normal y un store
// relaxed un str normal. Recompilados como memcpy (modo plain), para clang son accesos sin
// sincronización y puede sacarlos de los bucles de espera.
#include <stdint.h>

#define RELAXED_LOAD(p) __atomic_load_n((p), __ATOMIC_RELAXED)
#define RELAXED_STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELAXED)

// 1. Spin-wait sobre un flag relaxed: en ARM es "ldr w8, [x0]; cbz w8, bucle".
void spin_wait(int* flag) {
    while (RELAXED_LOAD(flag) == 0) {}
}
void spin_set(int* flag) { RELAXED_STORE(flag, 1); }

// 2. Productor/consumidor con un hueco: flag relaxed + barreras explícitas (dmb), el patrón de
//    los motores que se hicieron sus propias colas antes de C11.
struct Slot { int full; int data; };
void produce(struct Slot* s, int n) {
    for (int i = 1; i <= n; i++) {
        while (RELAXED_LOAD(&s->full)) {}                 // espera a que el consumidor lo vacíe
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        s->data = i;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        RELAXED_STORE(&s->full, 1);
    }
}
long consume(struct Slot* s, int n) {
    long sum = 0;
    for (int i = 0; i < n; i++) {
        while (!RELAXED_LOAD(&s->full)) {}
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        sum += s->data;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        RELAXED_STORE(&s->full, 0);
    }
    return sum;
}

// 3. Contador compartido: con LL/SC (LDXR/STXR, ARMv8.0) y con LSE (LDADD, ARMv8.1).
__attribute__((target("arch=armv8-a"))) void count_llsc(long* c, int n) {
    for (int i = 0; i < n; i++) __atomic_fetch_add(c, 1, __ATOMIC_RELAXED);
}
__attribute__((target("arch=armv8.1-a"))) void count_lse(long* c, int n) {
    for (int i = 0; i < n; i++) __atomic_fetch_add(c, 1, __ATOMIC_RELAXED);
}

// 4. Paso de mensaje: dato normal + flag con release/acquire (stlr / ldar).
void mp_send(int* data, int* flag, int v) {
    *data = v;
    __atomic_store_n(flag, 1, __ATOMIC_RELEASE);
}
int mp_recv(int* data, int* flag) {
    while (!__atomic_load_n(flag, __ATOMIC_ACQUIRE)) {}
    return *data;
}

// 5. Para la tarea 6: el propio invitado crea hilos con pthread_create (import de libc).
typedef unsigned long pthread_t;
int pthread_create(pthread_t*, const void*, void* (*)(void*), void*);
int pthread_join(pthread_t, void**);
struct Work { long* counter; int n; };
static void* worker(void* arg) {
    struct Work* w = arg;
    count_lse(w->counter, w->n);
    return (void*)(long)w->n;
}
long run_pthreads(long* counter, int nthreads, int n) {
    pthread_t th[32];
    struct Work w = {counter, n};
    if (nthreads > 32) nthreads = 32;
    for (int i = 0; i < nthreads; i++)
        if (pthread_create(&th[i], 0, worker, &w)) return -1;
    long joined = 0;
    for (int i = 0; i < nthreads; i++) {
        void* r;
        pthread_join(th[i], &r);
        joined += (long)r;
    }
    return joined;   // = nthreads * n si todos los hilos terminaron y devolvieron su valor
}

// 6. Runtime (tarea 6): imports cuyo shim vuelve a llamar al invitado con rt::call (reentrante,
//    mismo Ctx, pila por debajo del sp actual).
typedef unsigned long size_t;
void qsort(void*, size_t, size_t, int (*)(const void*, const void*));
typedef int pthread_once_t;
int pthread_once(pthread_once_t*, void (*)(void));
typedef unsigned pthread_key_t;
int pthread_key_create(pthread_key_t*, void (*)(void*));
int pthread_setspecific(pthread_key_t, const void*);
int __cxa_atexit(void (*)(void*), void*, void*);
void __cxa_throw(void*, void*, void (*)(void*));

static pthread_once_t g_once;
static int g_once_count;
static void once_init(void) { g_once_count++; }
int once_twice(void) {
    pthread_once(&g_once, once_init);
    pthread_once(&g_once, once_init);
    return g_once_count;   // 1
}
// El comparador llama a su vez a pthread_once: shim -> invitado -> shim -> invitado.
static int cmp_int(const void* a, const void* b) {
    once_twice();
    int x = *(const int*)a, y = *(const int*)b;
    return (x > y) - (x < y);
}
long sort_ints(int* v, int n) {
    qsort(v, (size_t)n, sizeof(int), cmp_int);
    long bad = 0;
    for (int i = 1; i < n; i++) bad += v[i - 1] > v[i];
    return bad;   // 0 si quedó ordenado
}
static long g_dtor_sum;
static pthread_key_t g_key;
static void key_dtor(void* p) { __atomic_fetch_add(&g_dtor_sum, (long)p, __ATOMIC_RELAXED); }
static void* key_worker(void* arg) {
    pthread_setspecific(g_key, arg);
    return 0;
}
long key_dtors(int n) {   // destructores de pthread_key_create al terminar cada hilo
    pthread_t th[32];
    if (n > 32) n = 32;
    pthread_key_create(&g_key, key_dtor);
    for (int i = 0; i < n; i++) pthread_create(&th[i], 0, key_worker, (void*)(long)(i + 1));
    for (int i = 0; i < n; i++) pthread_join(th[i], 0);
    return g_dtor_sum;   // n(n+1)/2
}
static long g_atexit_val;
static char g_dso;
static void atexit_fn(void* p) { g_atexit_val = g_atexit_val * 10 + (long)p; }
void reg_atexit(void) {
    __cxa_atexit(atexit_fn, (void*)5, &g_dso);
    __cxa_atexit(atexit_fn, (void*)7, &g_dso);
}
long get_atexit_val(void) { return g_atexit_val; }   // 75 tras run_atexit (orden inverso)
__attribute__((noinline)) void thrower(int* p) {
    __cxa_throw(p, 0, 0);
    *p = 1;   // que no sea una llamada de cola
}
__attribute__((noinline)) void throw_outer(int* p) {
    thrower(p);
    *p = 2;
}

// 7. Tarea 3 de M3: mutex, condvar y rwlock de bionic usados desde el invitado. El runtime los
//    implementa SOBRE LA MEMORIA DEL INVITADO (mismos tamaños en bionic arm64 y glibc x86-64).
typedef struct { int __private[10]; } pthread_mutex_t;    // 40 bytes
typedef struct { int __private[12]; } pthread_cond_t;     // 48 bytes
typedef struct { int __private[14]; } pthread_rwlock_t;   // 56 bytes
typedef long pthread_mutexattr_t;
#define MUTEX_INIT {{0}}
#define RECURSIVE_MUTEX_INIT {{1 << 14}}    // PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP de bionic
#define ERRORCHECK_MUTEX_INIT {{2 << 14}}   // PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP
int pthread_mutex_init(pthread_mutex_t*, const pthread_mutexattr_t*);
int pthread_mutex_destroy(pthread_mutex_t*);
int pthread_mutex_lock(pthread_mutex_t*);
int pthread_mutex_unlock(pthread_mutex_t*);
int pthread_mutex_trylock(pthread_mutex_t*);
int pthread_mutexattr_init(pthread_mutexattr_t*);
int pthread_mutexattr_settype(pthread_mutexattr_t*, int);
int pthread_mutexattr_destroy(pthread_mutexattr_t*);
int pthread_cond_wait(pthread_cond_t*, pthread_mutex_t*);
int pthread_cond_signal(pthread_cond_t*);
int pthread_cond_broadcast(pthread_cond_t*);
int pthread_rwlock_rdlock(pthread_rwlock_t*);
int pthread_rwlock_wrlock(pthread_rwlock_t*);
int pthread_rwlock_unlock(pthread_rwlock_t*);
void* malloc(size_t);
void free(void*);
void* memset(void*, int, size_t);
#define EBUSY 16
#define EDEADLK 35
#define EPERM 1

// 7a. Productor/consumidor con mutex + condvar (inicializadores estáticos) y cola de 4 huecos.
static pthread_mutex_t q_mu = MUTEX_INIT;
static pthread_cond_t q_not_empty, q_not_full;   // a cero = PTHREAD_COND_INITIALIZER
static int q_buf[4], q_head, q_count;
static void* cv_producer(void* arg) {
    int n = (int)(long)arg;
    for (int i = 1; i <= n; i++) {
        pthread_mutex_lock(&q_mu);
        while (q_count == 4) pthread_cond_wait(&q_not_full, &q_mu);
        q_buf[(q_head + q_count++) & 3] = i;
        pthread_cond_signal(&q_not_empty);
        pthread_mutex_unlock(&q_mu);
    }
    return 0;
}
long condvar_prodcons(int n) {
    pthread_t th;
    long sum = 0;
    pthread_create(&th, 0, cv_producer, (void*)(long)n);
    for (int i = 0; i < n; i++) {
        pthread_mutex_lock(&q_mu);
        while (q_count == 0) pthread_cond_wait(&q_not_empty, &q_mu);
        sum += q_buf[q_head];
        q_head = (q_head + 1) & 3, q_count--;
        pthread_cond_broadcast(&q_not_full);
        pthread_mutex_unlock(&q_mu);
    }
    pthread_join(th, 0);
    return sum;   // n(n+1)/2
}

// 7b. Mutex en memoria liberada y reutilizada: otro hilo deja un mutex BLOQUEADO y libera su
//     memoria; el bloque siguiente (normalmente la misma dirección) se inicializa de nuevo y
//     debe estar libre. Con una tabla de mutex del anfitrión indexada por dirección, el mutex
//     "nuevo" seguiría bloqueado por el hilo anterior.
static void* lock_and_free(void* p) {
    pthread_mutex_lock((pthread_mutex_t*)p);
    free(p);
    return 0;
}
long mutex_reuse(int rounds) {
    long same = 0;
    for (int r = 0; r < rounds; r++) {
        pthread_mutex_t* m = malloc(64);
        pthread_mutex_init(m, 0);
        pthread_t th;
        pthread_create(&th, 0, lock_and_free, m);
        pthread_join(th, 0);
        pthread_mutex_t* m2 = malloc(64);
        same += m2 == m;
        if (r & 1) pthread_mutex_init(m2, 0);
        else { pthread_mutex_t z = MUTEX_INIT; *m2 = z; }   // inicializador estático copiado
        if (pthread_mutex_trylock(m2) != 0) return -1 - r;
        pthread_mutex_unlock(m2);
        pthread_mutex_destroy(m2);
        free(m2);
    }
    return same;   // >= 0: todo bien (cuántas veces se reutilizó la dirección)
}

// 7c. Recursivo (estático y por atributo) y errorcheck. Devuelve 0 o el número del fallo.
static pthread_mutex_t rec_static = RECURSIVE_MUTEX_INIT;
static pthread_mutex_t err_static = ERRORCHECK_MUTEX_INIT;
static pthread_mutex_t rec_attr;
static int other_trylock_result;
static void* other_trylock(void* p) {
    other_trylock_result = pthread_mutex_trylock((pthread_mutex_t*)p);
    if (other_trylock_result == 0) pthread_mutex_unlock((pthread_mutex_t*)p);
    return 0;
}
static int try_from_other_thread(pthread_mutex_t* m) {
    pthread_t th;
    pthread_create(&th, 0, other_trylock, m);
    pthread_join(th, 0);
    return other_trylock_result;
}
static int unlock_result;
static void* other_unlock(void* p) { unlock_result = pthread_mutex_unlock((pthread_mutex_t*)p); return 0; }
long mutex_recursive(void) {
    for (int k = 0; k < 2; k++) {
        pthread_mutex_t* m = &rec_static;
        if (k == 1) {
            pthread_mutexattr_t a;
            pthread_mutexattr_init(&a);
            pthread_mutexattr_settype(&a, 1);   // PTHREAD_MUTEX_RECURSIVE
            pthread_mutex_init(&rec_attr, &a);
            pthread_mutexattr_destroy(&a);
            m = &rec_attr;
        }
        if (pthread_mutex_lock(m) || pthread_mutex_lock(m) || pthread_mutex_trylock(m)) return 10 + k;
        if (try_from_other_thread(m) != EBUSY) return 20 + k;   // sigue bloqueado para los demás
        if (pthread_mutex_unlock(m) || pthread_mutex_unlock(m) || pthread_mutex_unlock(m)) return 30 + k;
        if (try_from_other_thread(m) != 0) return 40 + k;       // ya libre del todo
    }
    // errorcheck: relock -> EDEADLK; unlock desde otro hilo -> EPERM.
    if (pthread_mutex_lock(&err_static)) return 50;
    if (pthread_mutex_lock(&err_static) != EDEADLK) return 51;
    pthread_t th;
    pthread_create(&th, 0, other_unlock, &err_static);
    pthread_join(th, 0);
    if (unlock_result != EPERM) return 52;
    if (pthread_mutex_unlock(&err_static)) return 53;
    return 0;
}

// 7d. trylock sobre un mutex NORMAL: bloqueado por uno mismo -> EBUSY (no es recursivo), y
//     bloqueado por otro hilo -> EBUSY.
static pthread_mutex_t normal_mu = MUTEX_INIT;
long mutex_trylock(void) {
    if (pthread_mutex_trylock(&normal_mu) != 0) return 1;
    if (pthread_mutex_trylock(&normal_mu) != EBUSY) return 2;
    if (try_from_other_thread(&normal_mu) != EBUSY) return 3;
    pthread_mutex_unlock(&normal_mu);
    if (try_from_other_thread(&normal_mu) != 0) return 4;
    return 0;
}

// 7e. rwlock: lectores a la vez (se mide el máximo simultáneo) y escritores en exclusión (un
//     contador no atómico debe quedar exacto).
static pthread_rwlock_t rw = {{0}};   // PTHREAD_RWLOCK_INITIALIZER
static long rw_counter;
static int rw_readers, rw_max_readers;
static void* rw_worker(void* arg) {
    int n = (int)(long)arg;
    for (int i = 0; i < n; i++) {
        if (i % 8 == 0) {
            pthread_rwlock_wrlock(&rw);
            long v = RELAXED_LOAD(&rw_counter);
            RELAXED_STORE(&rw_counter, v + 1);   // load + store separados: sin exclusión se pierden
            pthread_rwlock_unlock(&rw);
        } else {
            pthread_rwlock_rdlock(&rw);
            int now = __atomic_add_fetch(&rw_readers, 1, __ATOMIC_RELAXED);
            int m = RELAXED_LOAD(&rw_max_readers);
            while (now > m && !__atomic_compare_exchange_n(&rw_max_readers, &m, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
            for (volatile int s = 0; s < 50; s++) {}
            __atomic_sub_fetch(&rw_readers, 1, __ATOMIC_RELAXED);
            pthread_rwlock_unlock(&rw);
        }
    }
    return 0;
}
long rwlock_test(int nthreads, int n) {
    pthread_t th[32];
    if (nthreads > 32) nthreads = 32;
    for (int i = 0; i < nthreads; i++) pthread_create(&th[i], 0, rw_worker, (void*)(long)n);
    for (int i = 0; i < nthreads; i++) pthread_join(th[i], 0);
    // contador exacto * 100 + máximo de lectores simultáneos (>= 2 esperado)
    return rw_counter * 100 + (rw_max_readers > 99 ? 99 : rw_max_readers);
}

// 7f. Como 7b, con un rwlock tomado para escribir y con una condvar de CLOCK_MONOTONIC. 0 o el número del fallo.
typedef long pthread_condattr_t;
struct timespec { long tv_sec, tv_nsec; };
int pthread_cond_init(pthread_cond_t*, const pthread_condattr_t*);
int pthread_cond_timedwait(pthread_cond_t*, pthread_mutex_t*, const struct timespec*);
int pthread_condattr_init(pthread_condattr_t*);
int pthread_condattr_setclock(pthread_condattr_t*, int);
int clock_gettime(int, struct timespec*);
#define ETIMEDOUT 110
long static_reuse(void) {
    static union { pthread_rwlock_t rw; pthread_cond_t cond; int zero[14]; } m;
    pthread_rwlock_wrlock(&m.rw);
    memset(&m, 0, sizeof m);
    pthread_rwlock_rdlock(&m.rw);
    pthread_rwlock_unlock(&m.rw);
    memset(&m, 0, sizeof m);
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, 1);   // CLOCK_MONOTONIC
    pthread_cond_init(&m.cond, &a);
    memset(&m, 0, sizeof m);            // PTHREAD_COND_INITIALIZER: CLOCK_REALTIME
    static pthread_mutex_t mu = MUTEX_INIT;
    struct timespec t;
    clock_gettime(0, &t);
    pthread_mutex_lock(&mu);
    const int r = pthread_cond_timedwait(&m.cond, &mu, &t);   // ya vencido
    pthread_mutex_unlock(&mu);
    return r == ETIMEDOUT ? 0 : 1;
}

// 7g. Muchos productores y consumidores en la cola de 7a, con un pthread_cond_signal por elemento: un aviso perdido la cuelga.
static long many_sum;
static void* many_consumer(void* arg) {
    long sum = 0;
    for (int i = 0; i < (int)(long)arg; i++) {
        pthread_mutex_lock(&q_mu);
        while (q_count == 0) pthread_cond_wait(&q_not_empty, &q_mu);
        sum += q_buf[q_head];
        q_head = (q_head + 1) & 3, q_count--;
        pthread_cond_signal(&q_not_full);
        pthread_mutex_unlock(&q_mu);
    }
    __atomic_fetch_add(&many_sum, sum, __ATOMIC_RELAXED);
    return 0;
}
long condvar_many(int nthreads, int n) {
    pthread_t th[32];
    if (nthreads > 32) nthreads = 32;
    for (int i = 0; i < nthreads; i++) pthread_create(&th[i], 0, i & 1 ? many_consumer : cv_producer, (void*)(long)n);
    for (int i = 0; i < nthreads; i++) pthread_join(th[i], 0);
    return many_sum;   // nthreads/2 * n(n+1)/2
}

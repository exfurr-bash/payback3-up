// libc_host.cpp — imports de libc que en el PC van a la glibc del anfitrión (M3, tarea 4).
// (En el teléfono, el oráculo los reenvía a la bionic real; ver tools/oracle.)
//
// Reenvío genérico por firma (runtime/sigs.inc): los argumentos enteros/punteros salen de
// x0.., los de coma flotante de v0..; en x86-64 van a rdi.. / xmm0.. en el mismo orden, así que
// basta con una llamada con 6 enteros y 8 double (los que sobran se ignoran). Un float viaja en
// los 32 bits bajos del xmm, igual que en el v del invitado. FILE* (tipo 'F') se traduce con
// host_file. Solo se reenvían funciones cuyo ABI coincide entre bionic arm64 y glibc x86-64
// (tipos escalares, cadenas, y structs con el mismo diseño: timespec, timeval, tm, dirent);
// el resto tiene shim propio aquí abajo.
#include <dirent.h>
#include <fcntl.h>
#include <sched.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "guest_args.hpp"
#include "rt_host.hpp"
#include "trace.hpp"

namespace rt {

FILE* host_file(uint64_t f);   // shims.cpp

namespace {

struct FunFile;
FunFile* as_fun(uint64_t f);
bool fun_stdio(Ctx* c, const char* name, FunFile* f);
bool g_localtime_utc = false;

uint64_t fwd(Ctx* c, const char* name, void* fn) {
    static_assert(sizeof(double) == 8);
    const Sig* s = find_sig(name);
    if (!s) { std::fprintf(stderr, "rt: %s sin firma\n", name); std::abort(); }
    uint64_t gi[8] = {};
    double fd[8] = {};
    int ng = 0, nf = 0;
    {   // un FILE de funopen: emulación de bionic (las funciones del invitado reciben este Ctx)
        int k = 0;   // índice en x0.. (los float/double van en v0..)
        for (const char* a = s->args; *a; a++) {
            if (*a == 'f' || *a == 'd') continue;
            if (*a == 'F')
                if (FunFile* f = as_fun(c->x[k])) { fun_stdio(c, name, f); return c->x[0]; }
            k++;
        }
    }
    for (const char* a = s->args; *a; a++) {
        if (*a == 'f' || *a == 'd') {
            uint64_t bits = lane<uint64_t>(c->vr[nf], 0);
            std::memcpy(&fd[nf], &bits, 8);
            nf++;
        } else {
            uint64_t v = c->x[ng];
            gi[ng++] = *a == 'F' ? reinterpret_cast<uint64_t>(host_file(v)) : v;
        }
    }
    if (s->variadic) for (; ng < 6; ng++) gi[ng] = c->x[ng];   // fcntl/ioctl/open: el 3.º va en x2
    if (ng > 6) { std::fprintf(stderr, "rt: %s: más de 6 argumentos enteros\n", name); std::abort(); }
#define ARGS gi[0], gi[1], gi[2], gi[3], gi[4], gi[5], fd[0], fd[1], fd[2], fd[3], fd[4], fd[5], fd[6], fd[7]
    using FI = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, double, double, double, double, double,
                            double, double, double);
    using FF = float (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, double, double, double, double, double,
                         double, double, double);
    using FD = double (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, double, double, double, double, double,
                          double, double, double);
    char r = s->ret[0];
    if (r == 'f') { set_scalar<float>(c->vr[0], reinterpret_cast<FF>(fn)(ARGS)); return 0; }
    if (r == 'd') { set_scalar<double>(c->vr[0], reinterpret_cast<FD>(fn)(ARGS)); return 0; }
    uint64_t v = reinterpret_cast<FI>(fn)(ARGS);
#undef ARGS
    switch (r) {   // en x86-64 los bits altos de un retorno estrecho no están definidos
        case 'i': case 'u': v = (uint32_t)v; break;
        case 'b': v = (uint8_t)v; break;
        case 'h': v = (uint16_t)v; break;
    }
    c->x[0] = v;
    return v;
}

#define FWD(n) void sh_##n(Ctx* c) { fwd(c, #n, reinterpret_cast<void*>(&::n)); }
FWD(close) FWD(dup) FWD(fcntl) FWD(fsync) FWD(ftruncate) FWD(gettid) FWD(ioctl)
#ifndef _WIN32
FWD(gettimeofday) FWD(clock_gettime) FWD(nanosleep) FWD(usleep)
#endif
FWD(pipe) FWD(read) FWD(write) FWD(pread64) FWD(remove)
#ifdef _WIN32
// En Windows rename() no sustituye a un destino que ya existe (errno EEXIST); bionic s��. El juego
// guarda as�� (escribe "X.new" y lo renombra sobre "X") y sin esto los guardados posteriores al
// primero dejaban el .new hu��rfano y la partida antigua. Se usa MoveFileExW con REPLACE_EXISTING.
static bool win_utf8_to_wide(const char* s, std::wstring& out) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 0) return false;
    out.assign((size_t)n, L'\0');
    return MultiByteToWideChar(CP_UTF8, 0, s, -1, out.data(), n) == n;
}
void sh_rename(Ctx* c) {
    const char* from = reinterpret_cast<const char*>(c->x[0]);
    const char* to = reinterpret_cast<const char*>(c->x[1]);
    std::wstring wfrom, wto;
    if (!from || !to || !win_utf8_to_wide(from, wfrom) || !win_utf8_to_wide(to, wto)) {
        errno = EINVAL;
        c->x[0] = (uint32_t)-1;
        return;
    }
    if (MoveFileExW(wfrom.c_str(), wto.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        c->x[0] = 0;
        return;
    }
    const DWORD e = GetLastError();
    errno = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? ENOENT
          : e == ERROR_ACCESS_DENIED ? EACCES
          : e == ERROR_NOT_SAME_DEVICE ? EXDEV
          : e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS ? EEXIST
          : e == ERROR_SHARING_VIOLATION ? EBUSY
          : EINVAL;
    c->x[0] = (uint32_t)-1;
}
#else
FWD(rename)
#endif
FWD(sched_yield) FWD(sleep)
FWD(strcat) FWD(strcspn) FWD(strncat) FWD(strspn) FWD(strerror) FWD(time) FWD(truncate) FWD(unlink)
FWD(wcslen) FWD(wmemcmp) FWD(wcscmp) FWD(wcscpy) FWD(strftime) FWD(setpriority) FWD(mmap) FWD(fclose)
FWD(ferror) FWD(fgets) FWD(fileno) FWD(fputc) FWD(fread) FWD(fseek) FWD(fseeko) FWD(ftell) FWD(ftello) FWD(rewind)
FWD(fopen) FWD(opendir) FWD(closedir) FWD(open_memstream)
#ifndef _WIN32
FWD(readdir)
#endif
#undef FWD
// ---------------------------------------------------------------- reloj / esperas en Windows
// El struct timespec de mingw tiene tv_nsec de 32 bits (long) y el de bionic arm64 de 64; ademas
// timeval de mingw son dos long de 32 bits. Se traduce siempre al formato del invitado.
#ifdef _WIN32
namespace {
void win_timer_init() {
    static std::once_flag f;
    std::call_once(f, [] {
        HMODULE m = LoadLibraryA("winmm.dll");
        if (m) {
            auto p = reinterpret_cast<UINT(WINAPI*)(UINT)>(reinterpret_cast<void*>(GetProcAddress(m, "timeBeginPeriod")));
            if (p) p(1);
        }
    });
}
void win_sleep_ns(int64_t ns) {
    if (ns <= 0) return;
    win_timer_init();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(ns);
    for (;;) {
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline) break;
        auto rem = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count();
        // Dormir en bloques de ~1 ms y ceder el turno en el ultimo tramo (precision sub-ms).
        if (rem > 1500000) std::this_thread::sleep_for(std::chrono::milliseconds((rem - 1000000 + 999999) / 1000000));
        else SwitchToThread();
    }
}
}  // namespace

void sh_clock_gettime(Ctx* c) {
    int clk = (int32_t)c->x[0];
    uint64_t p = c->x[1];
    int64_t sec = 0, nsec = 0;
    bool ok = true;
    if (clk == 0 || clk == 1 || clk == 4 || clk == 5 || clk == 6 || clk == 7) {
        int hclk = (clk == 0 || clk == 5) ? CLOCK_REALTIME : CLOCK_MONOTONIC;
        struct timespec h{};
        if (::clock_gettime(hclk, &h) != 0) ok = false;
        else { sec = (int64_t)h.tv_sec; nsec = (int64_t)(uint32_t)h.tv_nsec; }
    } else if (clk == 2 || clk == 3) {
        FILETIME ct{}, et{}, kt{}, ut{};
        BOOL r = clk == 2 ? GetProcessTimes(GetCurrentProcess(), &ct, &et, &kt, &ut)
                          : GetThreadTimes(GetCurrentThread(), &ct, &et, &kt, &ut);
        if (!r) ok = false;
        else {
            uint64_t t = (((uint64_t)kt.dwHighDateTime << 32) | kt.dwLowDateTime) +
                         (((uint64_t)ut.dwHighDateTime << 32) | ut.dwLowDateTime);
            sec = (int64_t)(t / 10000000ull);
            nsec = (int64_t)((t % 10000000ull) * 100ull);
        }
    } else {
        errno = EINVAL;
        ok = false;
    }
    if (!ok) { c->x[0] = (uint64_t)(int64_t)-1; return; }
    if (p) { st<int64_t>(p, sec); st<int64_t>(p + 8, nsec); }
    c->x[0] = 0;
}

void sh_gettimeofday(Ctx* c) {
    uint64_t p = c->x[0], tz = c->x[1];
    auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    int64_t sec = us / 1000000, usec = us % 1000000;
    if (usec < 0) { usec += 1000000; sec -= 1; }
    if (p) { st<int64_t>(p, sec); st<int64_t>(p + 8, usec); }
    if (tz) { st<int32_t>(tz, 0); st<int32_t>(tz + 4, 0); }
    c->x[0] = 0;
}

void sh_nanosleep(Ctx* c) {
    uint64_t req = c->x[0], rem = c->x[1];
    int64_t sec = ld<int64_t>(req), nsec = ld<int64_t>(req + 8);
    if (sec < 0 || nsec < 0 || nsec >= 1000000000) {
        errno = EINVAL;
        c->x[0] = (uint64_t)(int64_t)-1;
        return;
    }
    win_sleep_ns(sec * 1000000000LL + nsec);
    if (rem) { st<int64_t>(rem, 0); st<int64_t>(rem + 8, 0); }
    c->x[0] = 0;
}

void sh_usleep(Ctx* c) {
    uint32_t us = (uint32_t)c->x[0];
    if (std::getenv("PB3_DIAG_USLEEP")) {
        static std::atomic<uint64_t> n{0};
        uint64_t k = n.fetch_add(1, std::memory_order_relaxed);
        if (k < 20 || us >= 1000000) {
            std::fprintf(stderr, "[usleep] #%llu us=%u thr=%s\n%s", (unsigned long long)k, us, trace_thread().c_str(),
                         guest_backtrace(c).c_str());
        }
    }
    win_sleep_ns((int64_t)us * 1000);
    c->x[0] = 0;
}
#endif

void sh_localtime(Ctx* c) {
    if (!g_localtime_utc) {
        fwd(c, "localtime", reinterpret_cast<void*>(&::localtime));
        return;
    }
    thread_local std::tm utc;
    const auto* seconds = reinterpret_cast<const std::time_t*>(c->x[0]);
#ifdef _WIN32
    // mingw no trae gmtime_r ni tm_zone: se usa gmtime_s de UCRT.
    if (seconds && ::gmtime_s(&utc, seconds) == 0) {
#else
    if (::gmtime_r(seconds, &utc)) {
        utc.tm_zone = "UTC";
#endif
        c->x[0] = reinterpret_cast<uint64_t>(&utc);
    } else {
        c->x[0] = 0;
    }
}

// Las de <cstring>/<cwchar> con sobrecargas C++ (const/no const): se elige la de C.
void sh_strpbrk(Ctx* c) { fwd(c, "strpbrk", reinterpret_cast<void*>(static_cast<char* (*)(char*, const char*)>(&::strpbrk))); }
#ifdef _WIN32
// En mingw wmemchr está sobrecargada (const y no const); se elige la de C con un wrapper.
static wchar_t* sh_wmemchr_c(const wchar_t* p, wchar_t c, size_t n) { return const_cast<wchar_t*>(::wmemchr(p, c, n)); }
#endif
void sh_wmemchr(Ctx* c) {
#ifdef _WIN32
    fwd(c, "wmemchr", reinterpret_cast<void*>(&sh_wmemchr_c));
#else
    fwd(c, "wmemchr", reinterpret_cast<void*>(static_cast<wchar_t* (*)(const wchar_t*, wchar_t, size_t)>(&::wmemchr)));
#endif
}
// GNU strerror_r (la que declaran las cabeceras de bionic con _GNU_SOURCE): devuelve char*.
void sh_strerror_r(Ctx* c) { c->x[0] = reinterpret_cast<uint64_t>(::strerror_r((int)c->x[0], reinterpret_cast<char*>(c->x[1]), c->x[2])); }

// open(path, flags, mode): O_DIRECTORY/O_NOFOLLOW/O_DIRECT/O_LARGEFILE tienen otros valores en arm64.
void sh_open(Ctx* c) {
#ifdef _WIN32
    // O_* de bionic arm64 (el invitado): 0x40 CREATE, 0x80 EXCL, 0x200 TRUNC, 0x400 APPEND,
    // 0x4000 DIRECTORY. Los de la CRT de Windows son otros y además hace falta _O_BINARY.
    uint32_t f = (uint32_t)c->x[1];
    int h = _O_BINARY | (int)(f & 3u);
    if (f & 0x40) h |= _O_CREAT;
    if (f & 0x80) h |= _O_EXCL;
    if (f & 0x200) h |= _O_TRUNC;
    if (f & 0x400) h |= _O_APPEND;
    if (f & 0x4000) { errno = EISDIR; c->x[0] = (uint32_t)-1; return; }
    int fd = ::open(reinterpret_cast<const char*>(c->x[0]), h, (int)c->x[2]);
    c->x[0] = (uint32_t)fd;
#else
    uint32_t f = (uint32_t)c->x[1], h = f & ~0x3C000u;
    if (f & 0x4000) h |= O_DIRECTORY;
    if (f & 0x8000) h |= O_NOFOLLOW;
    if (f & 0x10000) h |= O_DIRECT;
    c->x[0] = (uint32_t)::open(reinterpret_cast<const char*>(c->x[0]), (int)h, (mode_t)c->x[2]);
#endif
}
// stat(path, struct stat*): diseño de asm-generic (arm64), 128 bytes.
void sh_stat(Ctx* c) {
    struct stat sb;
    int r = ::stat(reinterpret_cast<const char*>(c->x[0]), &sb);
    if (r == 0) {
        uint64_t p = c->x[1];
        for (int i = 0; i < 128; i += 8) st<uint64_t>(p + i, 0);
        st<uint64_t>(p + 0, sb.st_dev);
        st<uint64_t>(p + 8, sb.st_ino);
        st<uint32_t>(p + 16, sb.st_mode);
        st<uint32_t>(p + 20, (uint32_t)sb.st_nlink);
        st<uint32_t>(p + 24, sb.st_uid);
        st<uint32_t>(p + 28, sb.st_gid);
        st<uint64_t>(p + 32, sb.st_rdev);
        st<int64_t>(p + 48, sb.st_size);
#ifdef _WIN32
        st<int32_t>(p + 56, 4096);
        st<int64_t>(p + 64, ((int64_t)sb.st_size + 511) / 512);
        st<int64_t>(p + 72, (int64_t)sb.st_atime); st<int64_t>(p + 80, 0);
        st<int64_t>(p + 88, (int64_t)sb.st_mtime); st<int64_t>(p + 96, 0);
        st<int64_t>(p + 104, (int64_t)sb.st_ctime); st<int64_t>(p + 112, 0);
#else
        st<int32_t>(p + 56, (int32_t)sb.st_blksize);
        st<int64_t>(p + 64, sb.st_blocks);
        st<int64_t>(p + 72, sb.st_atim.tv_sec); st<int64_t>(p + 80, sb.st_atim.tv_nsec);
        st<int64_t>(p + 88, sb.st_mtim.tv_sec); st<int64_t>(p + 96, sb.st_mtim.tv_nsec);
        st<int64_t>(p + 104, sb.st_ctim.tv_sec); st<int64_t>(p + 112, sb.st_ctim.tv_nsec);
#endif
    }
    c->x[0] = (uint32_t)r;
}
#ifdef _WIN32
// readdir con struct dirent de bionic arm64: d_ino 8, d_off 8, d_reclen 2, d_type 1,
// d_name en +19. El de mingw tiene otro diseño (d_ino 4, d_namlen 2, d_name en +4).
struct BionicDirent {
    uint64_t d_ino;
    int64_t d_off;
    uint16_t d_reclen;
    uint8_t d_type;
    char d_name[256];
};
void sh_readdir(Ctx* c) {
    thread_local BionicDirent de;
    struct dirent* e = ::readdir(reinterpret_cast<DIR*>(c->x[0]));
    if (!e) { c->x[0] = 0; return; }
    size_t n = std::strlen(e->d_name);
    if (n > 255) n = 255;
    std::memset(&de, 0, sizeof de);
    de.d_reclen = (uint16_t)(19 + n + 1);
    // d_type: se deduce del nombre solo para "." y ".." (el resto, DT_UNKNOWN: el juego hace stat).
    de.d_type = (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) ? 4 : 0;
    std::memcpy(de.d_name, e->d_name, n);
    c->x[0] = reinterpret_cast<uint64_t>(&de);
}
#endif
// vasprintf(char** out, fmt, va_list) / vfprintf(FILE*, fmt, va_list)
// shortcut: el búfer sale de malloc del anfitrión; en modo oráculo (heap "bump") no se usa.
void sh_vasprintf(Ctx* c) {
    std::string s = guest_format(reinterpret_cast<const char*>(c->x[1]), VarArgs::from_va_list(c->x[2]));
    char* p = static_cast<char*>(std::malloc(s.size() + 1));
    std::memcpy(p, s.c_str(), s.size() + 1);
    st<uint64_t>(c->x[0], reinterpret_cast<uint64_t>(p));
    c->x[0] = (uint32_t)s.size();
}
void sh_vfprintf(Ctx* c) {
    std::string s = guest_format(reinterpret_cast<const char*>(c->x[1]), VarArgs::from_va_list(c->x[2]));
    std::fputs(s.c_str(), host_file(c->x[0]));
    c->x[0] = (uint32_t)s.size();
}
// fscanf(FILE*, fmt, ...): solo punteros (el único sitio del juego no usa %f, tarea 0).
void sh_fscanf(Ctx* c) {
    VarArgs va = VarArgs::from_regs(c, 2);
    uint64_t p[10];
    for (auto& v : p) v = va.next_int();
    c->x[0] = (uint32_t)std::fscanf(host_file(c->x[0]), reinterpret_cast<const char*>(c->x[1]), p[0], p[1], p[2], p[3], p[4],
                                    p[5], p[6], p[7], p[8], p[9]);
}
// swprintf(wchar_t* buf, size_t n, const wchar_t* fmt, ...): lo usa std::to_wstring. El formato
// es ASCII; se formatea con guest_format y se ensancha.
void sh_swprintf(Ctx* c) {
    std::string fmt;
    for (auto* w = reinterpret_cast<const wchar_t*>(c->x[2]); *w; w++) fmt += (char)*w;
    std::string s = guest_format(fmt.c_str(), VarArgs::from_regs(c, 3));
    auto* buf = reinterpret_cast<wchar_t*>(c->x[0]);
    size_t n = c->x[1];
    if (s.size() >= n) { if (n) buf[0] = 0; errno = EOVERFLOW; c->x[0] = (uint32_t)-1; return; }
    for (size_t i = 0; i <= s.size(); i++) buf[i] = (unsigned char)s[i];
    c->x[0] = (uint32_t)s.size();
}
void sh___cxa_finalize(Ctx* c) { c->x[0] = 0; }   // el proceso no descarga el .so

// funopen(cookie, readfn, writefn, seekfn, closefn) de BSD/bionic. El FILE se emula como el de
// bionic (glibc fopencookie lee distinto: por bloques de 8 KB, o de byte en byte sin búfer, y las
// llamadas a readfn salen en la traza). Funciones del invitado:
//   int readfn(void*, char*, int); fpos_t seekfn(void*, fpos_t, int); int closefn(void*)
// Como bionic (stdio.cpp): búfer de BUFSIZ (1024); un fread que no cabe en él lee directamente
// en el destino; ftell = seekfn(0, SEEK_CUR) menos lo que quede en el búfer; fseek vacía el búfer.
struct FunFile {
    uint64_t magic = 0x46554e46494c4521ull;   // "FUNFILE!"
    uint64_t cookie, rd, wr, sk, cl;
    uint8_t buf[1024];
    size_t pos = 0, len = 0;
    bool err = false, eof = false;
};
std::mutex g_fun_mu;
std::vector<FunFile*> g_funs;
FunFile* as_fun(uint64_t f) {
    std::lock_guard<std::mutex> l(g_fun_mu);
    for (FunFile* x : g_funs) if (reinterpret_cast<uint64_t>(x) == f) return x;
    return nullptr;
}
int64_t fun_read(Ctx* c, FunFile* f, uint64_t dst, uint64_t n) {
    return (int32_t)call(c, f->rd, f->cookie, dst, std::min<uint64_t>(n, 0x7fffffff));
}
// Operación de stdio sobre un FILE de funopen: true si la ha hecho (resultado en c->x[0]).
bool fun_stdio(Ctx* c, const char* name, FunFile* f) {
    std::string n = name;
    if (n == "fread") {   // (ptr, size, nmemb, FILE*)
        // Los argumentos se copian YA: las llamadas al invitado (readfn) pisan x0..x18.
        uint64_t dst = c->x[0], size = c->x[1], want = c->x[1] * c->x[2], got = 0;
        uint64_t take = std::min<uint64_t>(want, f->len - f->pos);
        std::memcpy(reinterpret_cast<void*>(dst), f->buf + f->pos, take);
        f->pos += take, got += take;
        while (got < want && f->rd) {
            if (want - got >= sizeof f->buf) {
                int64_t r = fun_read(c, f, dst + got, want - got);
                if (r <= 0) { (r < 0 ? f->err : f->eof) = true; break; }
                got += r;
            } else {
                int64_t r = fun_read(c, f, reinterpret_cast<uint64_t>(f->buf), sizeof f->buf);
                if (r <= 0) { (r < 0 ? f->err : f->eof) = true; break; }
                f->pos = 0, f->len = r;
                uint64_t k = std::min<uint64_t>(want - got, f->len);
                std::memcpy(reinterpret_cast<void*>(dst + got), f->buf, k);
                f->pos = k, got += k;
            }
        }
        c->x[0] = size ? got / size : 0;
    } else if (n == "fseek" || n == "fseeko") {
        int64_t off = (int64_t)c->x[1];
        int whence = (int)c->x[2];
        int64_t ahead = (int64_t)(f->len - f->pos), r = 0;
        f->pos = f->len = 0, f->eof = false;
        // SEEK_CUR cuenta desde lo que el juego ha leído, no desde lo que ya está en el búfer: como bionic,
        // se pasa a SEEK_SET. Sin esto la radio abierta a mitad de pista decodificaba datos desplazados.
        if (whence == SEEK_CUR && f->sk) {
            r = (int64_t)call(c, f->sk, f->cookie, 0, SEEK_CUR);
            off += r - ahead, whence = SEEK_SET;
        }
        if (r >= 0) r = f->sk ? (int64_t)call(c, f->sk, f->cookie, off, whence) : -1;
        c->x[0] = r < 0 ? (uint32_t)-1 : 0;
    } else if (n == "ftell" || n == "ftello") {
        int64_t r = f->sk ? (int64_t)call(c, f->sk, f->cookie, 0, SEEK_CUR) : -1;
        c->x[0] = (uint64_t)(r < 0 ? -1 : r - (int64_t)(f->len - f->pos));
    } else if (n == "rewind") {
        f->pos = f->len = 0, f->eof = f->err = false;
        if (f->sk) call(c, f->sk, f->cookie, 0, SEEK_SET);
    } else if (n == "fgets") {   // (buf, n, FILE*): como bionic, hasta n-1 bytes o tras '\n'; NULL si no lee nada
        uint64_t dst = c->x[0];
        int64_t cap = (int32_t)c->x[1], k = 0;
        while (k < cap - 1) {
            if (f->pos == f->len) {
                int64_t r = f->rd ? fun_read(c, f, reinterpret_cast<uint64_t>(f->buf), sizeof f->buf) : 0;
                if (r <= 0) { (r < 0 ? f->err : f->eof) = true; break; }
                f->pos = 0, f->len = r;
            }
            uint8_t ch = f->buf[f->pos++];
            st<uint8_t>(dst + k++, ch);
            if (ch == '\n') break;
        }
        if (cap > 0 && (k > 0 || cap == 1)) st<uint8_t>(dst + k, 0);
        c->x[0] = (k > 0 || cap == 1) ? dst : 0;
    } else if (n == "fwrite") {   // (ptr, size, nmemb, FILE*). Sin búfer: los de las partidas ya acumulan por su cuenta
        uint64_t src = c->x[0], size = c->x[1], want = c->x[1] * c->x[2], put = 0;
        while (put < want) {
            int64_t r = f->wr ? (int32_t)call(c, f->wr, f->cookie, src + put, std::min<uint64_t>(want - put, 0x7fffffff)) : -1;
            if (r <= 0) { f->err = true; break; }
            put += r;
        }
        c->x[0] = size ? put / size : 0;
    } else if (n == "fflush") {
        c->x[0] = 0;   // fwrite no deja nada pendiente
    } else if (n == "fileno") {
        c->x[0] = (uint32_t)-1;   // no tiene descriptor; el juego lo comprueba antes de fsync
    } else if (n == "ferror") {
        c->x[0] = f->err;
    } else if (n == "fclose") {
        int r = f->cl ? (int32_t)call(c, f->cl, f->cookie) : 0;
        {
            std::lock_guard<std::mutex> l(g_fun_mu);
            g_funs.erase(std::find(g_funs.begin(), g_funs.end(), f));
        }
        delete f;
        c->x[0] = (uint32_t)r;
    } else {
        std::fprintf(stderr, "rt: %s sobre un FILE de funopen no está emulado\nbacktrace del invitado:\n%s", name,
                     guest_backtrace(c).c_str());
        std::abort();
    }
    return true;
}
void sh_funopen(Ctx* c) {
    auto* f = new FunFile;
    f->cookie = c->x[0], f->rd = c->x[1], f->wr = c->x[2], f->sk = c->x[3], f->cl = c->x[4];
    std::lock_guard<std::mutex> l(g_fun_mu);
    g_funs.push_back(f);
    c->x[0] = reinterpret_cast<uint64_t>(f);
}

}  // namespace

void sleep_ns(int64_t ns) {
#ifdef _WIN32
    win_sleep_ns(ns);
#else
    std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
#endif
}

void set_guest_localtime_utc() { g_localtime_utc = true; }

// Para los shims de shims.cpp que reciben un FILE: si es de funopen hace la operación y devuelve true.
bool funopen_stdio(Ctx* c, const char* name, uint64_t file) {
    FunFile* f = as_fun(file);
    return f && fun_stdio(c, name, f);
}

Shim find_libc_host_shim(const std::string& n) {
#define E(x) if (n == #x) return sh_##x
    E(close); E(dup); E(fcntl); E(fsync); E(ftruncate); E(gettid); E(gettimeofday); E(clock_gettime); E(ioctl); E(nanosleep);
    E(pipe); E(read); E(write); E(pread64); E(remove); E(rename); E(sched_yield); E(sleep); E(usleep); E(strcat); E(strcspn);
    E(strncat); E(strspn); E(strerror); E(time); E(truncate); E(unlink); E(wcslen); E(wmemcmp); E(wcscmp); E(wcscpy);
    E(localtime); E(strftime); E(setpriority); E(mmap); E(fclose); E(ferror); E(fgets); E(fileno); E(fputc); E(fread);
    E(fseek); E(fseeko); E(ftell); E(ftello); E(rewind); E(fopen); E(opendir); E(readdir); E(closedir); E(open_memstream);
    E(strpbrk); E(wmemchr); E(strerror_r); E(open); E(stat); E(vasprintf); E(vfprintf); E(fscanf); E(swprintf);
    E(__cxa_finalize); E(funopen);
#undef E
    return nullptr;
}

}  // namespace rt

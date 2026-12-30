// audio.cpp — la cola OpenSL del juego sonando con SDL3 (M5, tarea 2).
//
// El juego encola bloques PCM s16 estéreo a 48 kHz de 0x800 bytes (512 frames, 10,67 ms) y tiene 3 en
// vuelo. Un hilo alimentador ("reserva") va sacando bloques de la cola del juego (y con cada bloque
// despierta a su mezclador) y los guarda en una reserva de kReserveMs milisegundos; el hilo de audio de
// SDL solo lee de esa reserva. Así los tirones del juego (carga de shaders, texturas, frames lentos) no
// dejan al dispositivo sin datos hasta pasada la reserva, y el hilo de audio de SDL va con prioridad alta.
//
// PB3_AUDIO_REC=1 graba los dos lados: OUT/audio_juego.s16 (lo que el juego encola) y OUT/audio_sdl.s16
// (lo que sale de la mezcla de SDL hacia el dispositivo, tras la conversión de formato). Los huecos que
// rellena este código van en OUT/audio_huecos.tsv (posición en frames, duración).
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <mutex>
#include <thread>
#include <vector>

#include "android/android.hpp"
#include "guest_watch.hpp"
#include "host.hpp"

namespace host {
namespace {

// Reserva de audio del juego (ms) antes del dispositivo. Con los 3 bloques del juego (~32 ms) da
// ~150 ms de colchón frente a tirones, manteniendo la latencia razonable para jugar.
constexpr int kReserveMs = 120;

SDL_AudioStream* g_stream = nullptr;
FILE *g_rec_game = nullptr, *g_rec_sdl = nullptr, *g_gaps = nullptr;
int g_frame_bytes = 4;
std::atomic<uint64_t> g_given{0}, g_underruns{0}, g_silence{0};
std::atomic<bool> g_playing{false}, g_suspended{false};
std::string g_info = "sin abrir";
std::mutex g_mu;   // start (hilo del juego) y suspend (principal)

// Reserva PCM entre la cola del juego y el hilo de audio de SDL.
std::mutex g_buf_mu;
std::condition_variable g_buf_cv;
std::vector<uint8_t> g_reserve;
size_t g_target = 0;
bool g_feeder_started = false;
std::thread g_feeder;

void put_reserve(const void* pcm, uint32_t bytes) {
    std::lock_guard<std::mutex> l(g_buf_mu);
    const uint8_t* p = static_cast<const uint8_t*>(pcm);
    g_reserve.insert(g_reserve.end(), p, p + bytes);
}

// Hilo que vacía la cola del juego hacia la reserva. No es el hilo de audio: puede dormir cuando la
// cola está vacía sin afectar al dispositivo.
void feeder_main() {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#endif
    for (;;) {
        {
            std::unique_lock<std::mutex> l(g_buf_mu);
            g_buf_cv.wait(l, [] { return g_playing && !g_suspended && g_reserve.size() < g_target; });
        }
        rt::WatchHost watch("audio: alimentador");
        if (!rt::android::audio_pop(put_reserve)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void start_feeder() {
    std::lock_guard<std::mutex> l(g_buf_mu);
    if (!g_feeder_started) {
        g_feeder = std::thread(feeder_main);
        g_feeder.detach();
        g_feeder_started = true;
    }
}

// Cortes que la cola del juego no ve: el hilo de SDL llega tarde (el dispositivo ya se quedó sin datos) o la
// función del juego tarda más que un periodo. Solo se cuentan: no se escribe en stderr desde el hilo de
// audio. Hacerlo (fprintf por cada corte) bloqueaba el hilo en el cerrojo de stderr mientras el juego
// registraba en el mismo, y cada bloqueo retrasaba la llamada a la cola del juego y con ella el mezclador.
std::atomic<uint64_t> g_late{0}, g_late_max{0}, g_slow{0}, g_slow_max{0};
std::atomic<Uint64> g_last_feed{0};
struct FeedClock {
    Uint64 t0 = SDL_GetTicksNS();
    explicit FeedClock(int need) {
        Uint64 last = g_last_feed.exchange(t0), gap = last ? t0 - last : 0;
        Uint64 period = (Uint64)(need / g_frame_bytes) * 1000000000 / 48000;
        if (gap > g_late_max) g_late_max = gap;
        if (gap > 2 * period + 2000000) g_late++;
    }
    ~FeedClock() {
        Uint64 d = SDL_GetTicksNS() - t0;
        if (d > g_slow_max) g_slow_max = d;
        if (d > 8000000) g_slow++;
    }
};

#ifdef _WIN32
// Prioridad alta para el hilo que alimenta el dispositivo (MMCSS "Pro Audio" y, si no, HIGHEST).
void boost_audio_thread() {
    static std::once_flag once;
    std::call_once(once, [] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        HMODULE avrt = LoadLibraryA("avrt.dll");
        if (!avrt) return;
        using Fn = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
        Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(avrt, "AvSetMmThreadCharacteristicsW")));
        if (fn) {
            DWORD idx = 0;
            fn(L"Pro Audio", &idx);
        }
    });
}
#else
void boost_audio_thread() {}
#endif

void SDLCALL feed(void*, SDL_AudioStream*, int need, int) {
    if (need <= 0) return;
    boost_audio_thread();
    rt::WatchHost watch("audio: petición de SDL");
    FeedClock clock(need);
    uint32_t before = (uint32_t)g_given.load();

    static std::vector<uint8_t> take;
    take.clear();
    {
        std::lock_guard<std::mutex> l(g_buf_mu);
        size_t n = std::min((size_t)need, g_reserve.size());
        if (n) {
            take.assign(g_reserve.begin(), g_reserve.begin() + n);
            g_reserve.erase(g_reserve.begin(), g_reserve.begin() + n);
        }
    }
    if (!take.empty()) {
        SDL_PutAudioStreamData(g_stream, take.data(), (int)take.size());
        g_given += (uint32_t)take.size();
    }
    g_buf_cv.notify_one();   // hay sitio en la reserva: que el alimentador siga sacando de la cola

    int gap = need - (int)((uint32_t)g_given.load() - before);
    if (gap > 0) {
        // Reserva vacía: silencio. Es un underrun solo si ya había sonado algo (al arrancar no hay nada que dar).
        if (g_given && g_playing) {
            g_underruns++;
            g_silence += (uint64_t)gap;
        }
        if (g_gaps) std::fprintf(g_gaps, "%llu\t%d\n", (unsigned long long)(g_given / g_frame_bytes), gap / g_frame_bytes);
        static std::vector<uint8_t> zero;
        zero.assign((size_t)gap, 0);
        SDL_PutAudioStreamData(g_stream, zero.data(), gap);
        g_given += (uint32_t)gap;
    }
}

void SDLCALL postmix(void*, const SDL_AudioSpec* spec, float* buf, int bytes) {
    static std::vector<int16_t> s;
    size_t n = (size_t)bytes / sizeof(float);
    s.resize(n);
    for (size_t i = 0; i < n; i++) s[i] = (int16_t)std::lrintf(std::fmin(std::fmax(buf[i] * 32768.0f, -32768.0f), 32767.0f));
    if (spec->freq == 48000 && spec->channels == 2) std::fwrite(s.data(), 2, n, g_rec_sdl);
}

void apply() {   // con g_mu
    if (!g_stream) return;
    g_last_feed = 0;
    if (g_playing && !g_suspended) SDL_ResumeAudioStreamDevice(g_stream);
    else SDL_PauseAudioStreamDevice(g_stream);
    g_buf_cv.notify_one();
}

void start(int channels, int hz, bool playing) {
    rt::WatchHost watch("audio: start");
    std::lock_guard<std::mutex> l(g_mu);
    g_playing = playing;
    if (!g_stream && playing) {
        SDL_AudioSpec spec{SDL_AUDIO_S16LE, channels, hz};
        g_frame_bytes = 2 * channels;
        {
            std::lock_guard<std::mutex> bl(g_buf_mu);
            g_reserve.clear();
            g_target = (size_t)hz * g_frame_bytes * kReserveMs / 1000;
        }
        g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, feed, nullptr);
        if (!g_stream) {
            g_info = std::string("SDL_OpenAudioDeviceStream: ") + SDL_GetError();
            std::fprintf(stderr, "[audio] %s\n", g_info.c_str());
            return;
        }
        start_feeder();
        SDL_AudioDeviceID dev = SDL_GetAudioStreamDevice(g_stream);
        SDL_AudioSpec got{};
        int frames = 0;
        SDL_GetAudioDeviceFormat(dev, &got, &frames);
        char b[320];
        std::snprintf(b, sizeof b,
                      "SDL %s: el juego da s16 %d canales %d Hz; dispositivo %s %d canales %d Hz, %d frames por periodo (%.1f ms); "
                      "reserva %d ms; latencia ~%.1f ms",
                      SDL_GetCurrentAudioDriver(), channels, hz, SDL_GetAudioFormatName(got.format), got.channels, got.freq, frames,
                      1000.0 * frames / got.freq, kReserveMs, 3 * 512000.0 / hz + kReserveMs + 1000.0 * frames / got.freq);
        g_info = b;
        rt::host_note("audio", std::to_string(got.channels) + " canales a " + std::to_string(got.freq) + " Hz (" + SDL_GetCurrentAudioDriver() + ")");
        std::fprintf(stderr, "[audio] %s\n", b);
        if (g_rec_sdl) SDL_SetAudioPostmixCallback(dev, postmix, nullptr);
    }
    apply();
}

void enqueued(const void* pcm, uint32_t bytes) { std::fwrite(pcm, 1, bytes, g_rec_game); }

}  // namespace

void audio_init(const std::string& out) {
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "1024");   // periodo de ~21 ms (antes 512, ~10 ms)
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_STREAM_NAME, "Payback 3 UP");
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {   // sin audio se juega igual: el reloj de opensl.cpp
        std::fprintf(stderr, "[audio] sin audio: %s\n", SDL_GetError());
        return;
    }
    static rt::android::AudioPlatform p;
    p.start = start;
    const char* rec = std::getenv("PB3_AUDIO_REC");
    if (rec && *rec == '1') {
        g_rec_game = std::fopen((out + "/audio_juego.s16").c_str(), "wb");
        g_rec_sdl = std::fopen((out + "/audio_sdl.s16").c_str(), "wb");
        g_gaps = std::fopen((out + "/audio_huecos.tsv").c_str(), "w");
        p.enqueued = enqueued;
    }
    rt::android::set_audio_platform(&p);
}

void audio_suspend(bool on) {
    std::lock_guard<std::mutex> l(g_mu);
    g_suspended = on;
    apply();
}

std::string audio_report() {
    char b[512];
    std::snprintf(b, sizeof b, "\naudio dado al dispositivo: %.1f s; underruns: %llu (%.1f ms de silencio)\n"
                  "hilo de audio tarde: %llu veces (máximo entre peticiones %.1f ms); mezclador lento: %llu (máximo %.1f ms)\n",
                  g_given / (48000.0 * g_frame_bytes), (unsigned long long)g_underruns, g_silence / (48.0 * g_frame_bytes),
                  (unsigned long long)g_late, g_late_max / 1e6, (unsigned long long)g_slow, g_slow_max / 1e6);
    return g_info + b;
}

}  // namespace host

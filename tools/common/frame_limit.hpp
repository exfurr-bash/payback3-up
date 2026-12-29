// frame_limit.hpp — límite de FPS. El juego avanza al menos 1/60 s por cuadro: a más de 60 FPS iría acelerado.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// FPS a los que limitar. Con vsync y un monitor de casi la misma frecuencia (59.94, 60.06), manda el vsync: dos relojes que
// casi coinciden repiten u omiten un cuadro cada pocos segundos. El límite queda un 1 % por encima, por si el vsync no frena.
inline double paced_fps(double limit, bool vsync, double monitor_hz) {
    return vsync && std::abs(monitor_hz - limit) <= limit * 0.02 ? std::max(limit, monitor_hz) * 1.01 : limit;
}

// Plazos absolutos, en ns de un reloj monótono: lo que se duerme de más no se suma al cuadro siguiente.
class FrameLimit {
public:
    // Cuándo sigue el cuadro que llega en now. fps <= 0: sin límite. Un cuadro lento se recupera hasta un periodo; tras una
    // pausa más larga se empieza de nuevo, sin una ráfaga de cuadros atrasados.
    int64_t next(int64_t now, double fps) {
        const int64_t period = fps > 0 ? std::llround(1e9 / fps) : 0;
        deadline_ += period;
        if (!period || now - deadline_ > period) deadline_ = now;
        return std::max(now, deadline_);
    }

private:
    int64_t deadline_ = INT64_MIN / 2;
};

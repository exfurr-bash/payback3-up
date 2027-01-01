// Local F7 controls. This file has no dependency on a window or a loaded game.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <istream>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace host::f7 {
enum Option {
    health,
    heal,
    protection,
    speed,
    ammo,
    refill,
    arsenal,
    recover,
    lethal,
    cooldown,
    anti_ragdoll,
    coins,
    repair,
    engine,
    brake,
    keep_angle,
    center,
    sensitivity,
    invert,
    quality,
    shadows,
    reflections,
    lamps,
    fog,
    tracing,
    hdr,
    radio_source,
    radio_folder,
    radio_refresh,
    radio_volume,
    radio_previous,
    radio_next,
    radio_toggle,
    weather,
    daylight,
    event,
    start_event,
    tornado,
    natural,
    diagnostics,
    language,
    reset,
    close,
    auto_backups,
    profile_slot,
    profile_save,
    profile_load,
    profile_undo,
    count
};
struct Entry {
    const char *en, *pt;
    int last;
};
inline constexpr Entry entries[] = {{"Health", "Vida", 2},
                                    {"Heal now", "Curar agora", 0},
                                    {"God mode", "Invencibilidade", 3},
                                    {"Move speed", "Velocidade a pe", 3},
                                    {"Keep ammo full", "Manter municao", 1},
                                    {"Refill owned weapons", "Repor municao", 0},
                                    {"Give all weapons", "Dar todas as armas", 0},
                                    {"Restore after death", "Recuperar ao renascer", 1},
                                    {"One-hit projectiles", "Disparos letais", 1},
                                    {"No weapon delay", "Sem espera para atirar", 1},
                                    {"Anti-ragdoll", "Anti-ragdoll", 1},
                                    {"Infinite coins", "Moedas infinitas", 1},
                                    {"Auto repair", "Reparo automatico", 3},
                                    {"Vehicle boost", "Potencia do motor", 3},
                                    {"Stop vehicle", "Frear agora", 0},
                                    {"Hold camera angle", "Manter angulo da camera", 1},
                                    {"Center camera", "Centralizar camera", 0},
                                    {"Stick sensitivity", "Sensibilidade do controle", 3},
                                    {"Invert stick Y", "Inverter eixo Y", 1},
                                    {"Graphics preset", "Perfil grafico", 3},
                                    {"Shadows", "Sombras", 3},
                                    {"Reflections", "Reflexos", 3},
                                    {"Street lights", "Iluminacao das ruas", 2},
                                    {"Volumetric fog", "Neblina volumetrica", 2},
                                    {"Path tracing", "Path tracing", 2},
                                    {"HDR", "HDR", 2},
                                    {"Radio source", "Fonte do radio", 0},
                                    {"Open F7 folder", "Abrir pasta do F7", 0},
                                    {"Rescan music", "Atualizar musicas", 0},
                                    {"Music volume", "Volume da musica", 0},
                                    {"Previous track", "Faixa anterior", 0},
                                    {"Next track", "Proxima faixa", 0},
                                    {"Play / pause", "Tocar / pausar", 0},
                                    {"Weather", "Clima", 7},
                                    {"Time of day", "Hora do dia", 6},
                                    {"Timed event", "Evento", 6},
                                    {"Start / stop event", "Iniciar / parar evento", 0},
                                    {"Start tornado", "Iniciar tornado", 0},
                                    {"Natural sky", "Restaurar ceu", 0},
                                    {"Terminal debug", "Diagnostico no terminal", 1},
                                    {"Language / Idioma", "Language / Idioma", 1},
                                    {"Reset F7 settings", "Restaurar ajustes F7", 0},
                                    {"Close", "Fechar", 0},
                                    {"Auto backups", "Backups automaticos", 0},
                                    {"Profile", "Perfil", 0},
                                    {"Save as...", "Salvar como...", 0},
                                    {"Load profile", "Carregar perfil", 0},
                                    {"Undo last load", "Desfazer carga", 0}};
static_assert(std::size(entries) == count);
inline constexpr bool radio_row(int row) { return row >= radio_source && row < weather; }
struct Page {
    Option first, end;
    const char *en, *pt;
};
inline constexpr Page pages[] = {{health, repair, "Player", "Jogador"},
                                 {repair, quality, "Vehicle & camera", "Veiculo e camera"},
                                 {quality, radio_source, "Graphics", "Graficos"},
                                 {radio_source, weather, "Radio", "Radio"},
                                 {weather, diagnostics, "Weather & time", "Clima e hora"},
                                 {count, count, "Favorites", "Favoritos"},
                                 {profile_slot, count, "Profiles", "Perfis"},
                                 {diagnostics, profile_slot, "Preferences", "Preferencias"}};
inline constexpr int page_count = (int)std::size(pages);
inline constexpr int favorites_page = 5;
inline constexpr size_t max_pins = 8;
inline constexpr int backup_limits[] = {0, 3, 5, 10};
inline constexpr int capacities[] = {250, 100, 500, 100, 500, 50, 5, 4800, 100, 50, 400};
// Slot order is the game's fnAmmo order, distinct from both weapon IDs and HUD order.
inline constexpr int slots[] = {2, 6, 3, 4, 5, 7, 8, 9, 1, 10, 11};
inline constexpr float sticks[] = {1.f, 1.4f, 1.9f, .6f};
inline constexpr float walking[] = {1.f, 1.5f, 2.f, .5f};
inline constexpr float engines[] = {0.f, .5f, 1.f, 1.5f};

// The first three profile formats are positional. Preserve their order even
// when moving a menu row. UP owns the radio settings in port.toml.
inline constexpr std::array profile_v3{
    health, heal, protection, speed, ammo, refill, arsenal, recover, lethal, cooldown, anti_ragdoll, coins,
    repair, engine, brake, keep_angle, center, sensitivity, invert,
    quality, shadows, reflections, lamps, fog, tracing, hdr,
    weather, daylight, event, start_event, tornado, natural, diagnostics, language, reset, close
};
static_assert([] {
    std::array<bool, count> seen{};
    for (Option row : profile_v3) {
        if (seen[row] || radio_row(row)) return false;
        seen[row] = true;
    }
    for (int i = 0; i < count; ++i)
        if (entries[i].last && !seen[i]) return false;
    return true;
}(), "Add a new profile version for new persistent options. Keep the V3 layout intact.");

struct State {
    static constexpr std::array<int, count> defaults() {
        std::array<int, count> values{};
        values[coins] = 1;
        return values;
    }
    std::array<int, count> settings = defaults();
    std::vector<Option> pins;
    int backup_index = 0; // Global launcher policy, never part of a gameplay profile.
    int page = 0, row = 0;
    bool open = false;
    int value(Option o) const { return settings[o]; }
    const char* tr(const char* en, const char* pt) const { return settings[language] ? pt : en; }
    int rows() const {
        return page == favorites_page ? int(pins.size()) : pages[page].end - pages[page].first;
    }
    Option at(int index) const {
        if (index >= rows()) return count;
        return page == favorites_page ? pins[index] : Option(pages[page].first + index);
    }
    bool pinned(int option) const { return std::find(pins.begin(), pins.end(), option) != pins.end(); }
    bool toggle_pin() {
        if (row < 0 || row >= diagnostics) return false;
        auto pos = std::find(pins.begin(), pins.end(), row);
        if (pos == pins.end()) {
            if (pins.size() >= max_pins) return false;
            pins.push_back(Option(row));
        } else {
            const int index = int(pos - pins.begin());
            pins.erase(pos);
            if (page == favorites_page) row = at(index < rows() ? index : 0);
        }
        return true;
    }
    void next_page(int step) {
        page = (page + step + page_count) % page_count;
        row = at(0);
    }
    void next_row(int step) {
        const int n = rows();
        if (!n) return;
        int index = 0;
        while (index < n && at(index) != row) ++index;
        row = at((index + step + n) % n);
    }
    void change(Option o, int delta) {
        if (o == natural) {
            settings[weather] = settings[daylight] = settings[event] = 0;
            return;
        }
        if (o == reset) {
            settings = defaults();
            return;
        }
        int n = entries[o].last + 1;
        settings[o] = (settings[o] + delta + n) % n;
        if (o == quality)
            for (int i = shadows; i <= hdr; i++)
                settings[i] = 0;
    }
    const char* label(Option o) const {
        const int v = value(o);
        if (o == auto_backups)
            return std::array{tr("Off", "Nao"), tr("Keep 3", "Manter 3"), tr("Keep 5", "Manter 5"), tr("Keep 10", "Manter 10")}[backup_index];
        if (!entries[o].last) return tr("Apply", "Aplicar");
        if (o == weather)
            return std::array{tr("Game", "Jogo"),      tr("Clear", "Limpo"),
                              tr("Cloudy", "Nublado"), tr("Drizzle", "Garoa"),
                              tr("Rain", "Chuva"),     tr("Thunderstorm", "Tempestade"),
                              tr("Fog", "Neblina"),    tr("Partly cloudy", "Poucas nuvens")}[v];
        if (o == daylight) return std::array{tr("Game", "Jogo"), "06:00", "09:00", "12:00", "17:45", "19:00", "00:00"}[v];
        if (o == event)
            return std::array{tr("None", "Nenhum"),
                              tr("Summer rain", "Chuva de verao"),
                              tr("Midnight storm", "Tempestade noturna"),
                              tr("Sunrise", "Amanhecer"),
                              tr("One day", "Um dia"),
                              tr("Sunset", "Entardecer"),
                              tr("Foggy morning", "Manha com neblina")}[v];
        if (o == protection)
            return std::array{tr("Off", "Nao"), tr("Both", "Ambos"), tr("Player", "Jogador"), tr("Vehicle", "Veiculo")}[v];
        if (o == language) return tr("English", "Portugues");
        if (o == health || o == repair)
            return std::array{tr("Off", "Nao"), tr("Full", "Cheia"), tr("Gradual", "Gradual"), tr("On entry", "Ao entrar")}[v];
        if (o == speed) return std::array{"1x", "1.5x", "2x", "0.5x"}[v];
        if (o == engine) return std::array{tr("Off", "Nao"), "+50%", "+100%", "+150%"}[v];
        if (o == sensitivity) return std::array{"100%", "140%", "190%", "60%"}[v];
        if (o >= quality && o <= hdr) {
            if (!v) return tr("Game", "Jogo");
            if (o == quality) return v == 1 ? tr("Balanced", "Equilibrado") : v == 2 ? tr("High", "Alta") : tr("Cinematic", "Cinema");
            if (o == shadows || o == reflections)
                return v == 1 ? tr("Low", "Baixa") : v == 2 ? tr("Medium", "Media") : tr("High", "Alta");
            return v == 1 ? tr("Off", "Nao") : tr("On", "Sim");
        }
        return v ? tr("On", "Sim") : tr("Off", "Nao");
    }
    bool load(std::istream& in) {
        std::string tag;
        if (!(in >> tag) || (tag != "F7-UP-1" && tag != "F7-UP-2" && tag != "F7-UP-3")) return false;
        auto values = defaults();
        for (Option i : profile_v3) {
            if (tag == "F7-UP-1" && i == coins) continue;
            if (tag != "F7-UP-3" && i == anti_ragdoll) continue;
            if (!(in >> values[i]) || values[i] < 0 || values[i] > entries[i].last) return false;
        }
        std::vector<Option> loaded_pins;
        in >> std::ws;
        if (!in.eof()) {
            int n;
            if (!(in >> tag >> n) || tag != "F7-PINS-1" || n < 0 || n > int(max_pins)) return false;
            for (int i = 0, id; i < n; ++i) {
                if (!(in >> id) || id < 0 || id >= diagnostics ||
                    std::find(loaded_pins.begin(), loaded_pins.end(), id) != loaded_pins.end()) return false;
                loaded_pins.push_back(Option(id));
            }
            in >> std::ws;
            if (!in.eof()) return false;
        }
        settings = values;
        pins = std::move(loaded_pins);
        if (page == favorites_page) row = at(0);
        return true;
    }
    void save(std::ostream& out) const {
        out << "F7-UP-3";
        for (Option i : profile_v3) out << " " << settings[i];
        out << "\n";
        if (!pins.empty()) {
            out << "F7-PINS-1 " << pins.size();
            for (auto option : pins) out << " " << int(option);
            out << "\n";
        }
    }
};

// Each setting overrides a snapshot of the port options, so reset can restore it.
using Graphics = std::array<int, 8>;
inline Graphics graphics(const State& s, Graphics base) {
    // auto, screen, shadows, reflections, lamps, fog, path, HDR
    constexpr Graphics presets[] = {{0, 0, 1, 1, 0, 0, 1, 0}, {0, 0, 2, 0, 0, 1, 1, 1}, {0, 0, 2, 0, 0, 1, 0, 1}};
    if (int preset = s.value(quality)) base = presets[preset - 1];
    for (int i = shadows; i <= hdr; i++)
        if (int v = s.settings[i]) {
            base[0] = 0;
            base[2 + i - shadows] = (i == reflections ? 3 - v : (i == lamps || i == tracing) ? 2 - v : v - 1);
        }
    return base;
}
inline bool custom_graphics(const State& s) {
    for (int i = quality; i <= hdr; i++)
        if (s.settings[i]) return true;
    return false;
}

// Weather presets from the F7 mod. The sky's local clock is separate from mission time.
inline constexpr float forecasts[][8] = {{},
                                         {0, 0, 0, .45f, .015f, .015f, 0, .28f},
                                         {.14f, 0, 0, .65f, .44f, .44f, 0, .58f},
                                         {.20f, .06f, .85f, .80f, .43f, .77f, .85f, .25f},
                                         {.27f, .44f, 1, .93f, .45f, .92f, 1, .25f},
                                         {.40f, .88f, 1, .96f, .45f, 1, 1, .18f},
                                         {.57f, 0, 0, .66f, .55f, .55f, 0, .58f},
                                         {.04f, 0, 0, .50f, .19f, .19f, 0, .28f}};
inline constexpr uint32_t hour = 432000, day = 24 * hour;
inline constexpr uint32_t durations[] = {0, 90000, 180000, 120000, 180000, 120000, 150000};
struct Sky {
    int preset;
    uint32_t clock;
};
struct Events {
    int active = 0;
    uint64_t since = 0;
    Sky sample(const State& state, uint32_t current, uint64_t now) {
        constexpr uint32_t clocks[] = {0, 6 * hour, 9 * hour, 12 * hour, 17 * hour + hour * 3 / 4, 19 * hour, 0};
        const auto t = state.value(daylight);
        Sky out{state.value(weather), t ? clocks[t] : current};
        const auto ms = now - since;
        if (ms >= durations[active]) active = 0;
        switch (active) {
        case 1:
            out.preset = ms < 10000 ? 2 : ms >= 80000 ? 1 : (ms < 20000 || ms >= 65000) ? 3 : 4;
            break;
        case 2:
            out.clock = 0;
            out.preset = (ms < 15000 || ms >= 165000) ? 2 : (ms < 35000 || ms >= 145000) ? 4 : 5;
            break;
        case 3:
            return {1, uint32_t(5 * hour + ms * 3 * hour / 120000)};
        case 4:
            out.clock = uint32_t((6 * hour + ms * day / 180000) % day);
            break;
        case 5:
            return {7, uint32_t(16 * hour + ms * 4 * hour / 120000)};
        case 6:
            return {ms < 105000 ? 6 : 7, uint32_t(4 * hour + ms * 4 * hour / 150000)};
        }
        return out;
    }
};

using Rounds = std::array<int16_t, std::size(slots)>;
static_assert(std::size(capacities) == std::size(slots));
struct Inventory {
    Rounds saved{};
    uint64_t actor = 0, deadline = 0;
    uint32_t owner = 0;
    void remember(uint64_t obj, uint32_t player, const Rounds& ammo) {
        actor = obj;
        owner = player;
        deadline = 0;
        for (size_t i = 0; i < saved.size(); i++)
            saved[i] = (int16_t)std::min<int>(ammo[i], capacities[i]);
    }
    void died(uint64_t obj, uint32_t player, uint64_t now) {
        if (actor == obj && owner == player && !deadline) deadline = now + 45000;
    }
    bool restore(uint32_t player, uint64_t now, Rounds& ammo) {
        if (!deadline || owner != player || now > deadline) return false;
        deadline = 0;
        for (size_t i = 0; i < saved.size(); i++)
            ammo[i] = std::max(ammo[i], saved[i]);
        return true;
    }
};

struct Boost {
    float previous = -1;
    void reset() { previous = -1; }
    // Amplify positive acceleration only. Preserve altitude, direction, coasting
    // and collisions. Units match the engine's 60 simulation steps per second.
    bool apply(float& x, float& z, float throttle, float dt, int level) {
        float speed = std::hypot(x, z) * 60.f;
        if (!std::isfinite(speed) || speed >= 80.f || dt <= 0 || dt > .15f) {
            reset();
            return false;
        }
        float old = previous;
        previous = speed;
        if (!level || throttle <= 0 || old < 0 || speed < .12f || speed <= old) return false;
        float extra = std::min((speed - old) * engines[level], 35.f * std::min(dt, .05f));
        float next = std::min(80.f, speed + extra);
        x *= next / speed;
        z *= next / speed;
        previous = next;
        return true;
    }
};

inline int foot_axis(int current, int level) { return current <= 256 && current >= -256 ? (int)(current * walking[level]) : current; }
} // namespace host::f7

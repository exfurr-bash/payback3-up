// Configuración del port y modelo que publica el motor del lanzador.
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "gpu_limit.hpp"
#include "host.hpp"

namespace host {
const char* const kScreenNames[3] = {"ventana", "completa", "sin_bordes"};
namespace {

enum class Form { bare, string, list };
struct Value {
    size_t begin, end;
    Form form = Form::bare;
    std::vector<std::string> items;
    double number = 0;
};

struct Entry {
    std::string section, key;
    size_t end;
    std::optional<std::pair<size_t, size_t>> value;
};

struct Parser {
    std::string_view text;
    size_t pos = 0;
    int line = 1;
    std::string section;

    explicit Parser(std::string_view s) : text(s) {
        if (text.starts_with("\xef\xbb\xbf")) pos = 3;
    }
    [[noreturn]] void fail(const std::string& m) const { throw std::runtime_error("línea " + std::to_string(line) + ": " + m); }
    char peek() const { return pos < text.size() ? text[pos] : '\0'; }
    void ws() { while (peek() == ' ' || peek() == '\t' || peek() == '\r') pos++; }
    void next_line() {
        size_t end = text.find('\n', pos);
        pos = end == std::string_view::npos ? text.size() : end + 1;
        line++;
    }
    void array_ws() {
        ws();
        while (peek() == '#' || peek() == '\n') {
            next_line();
            ws();
        }
    }
    std::string string() {
        const char quote = text[pos++];
        std::string out;
        while (pos < text.size() && peek() != quote && peek() != '\n' && peek() != '\r') {
            char c = text[pos++];
            if (quote == '"' && c == '\\') {
                if (pos == text.size()) fail("escape incompleto");
                c = text[pos++];
                switch (c) {
                case '"': case '\\': break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case 'n': c = '\n'; break;
                case 'r': c = '\r'; break;
                case 't': c = '\t'; break;
                case 'u': case 'U': {
                    const auto digits = c == 'u' ? 4u : 8u;
                    uint32_t code = 0;
                    if (text.size() - pos < digits) fail("escape Unicode incompleto");
                    auto end = text.data() + pos + digits;
                    auto result = std::from_chars(text.data() + pos, end, code, 16);
                    if (result.ec != std::errc{} || result.ptr != end || code > 0x10ffff ||
                        (code >= 0xd800 && code <= 0xdfff)) fail("escape Unicode inválido");
                    pos += digits;
                    if (code < 0x80) out += char(code);
                    else {
                        if (code >= 0x10000) {
                            out += char(0xf0 | (code >> 18));
                            out += char(0x80 | ((code >> 12) & 63));
                        } else if (code >= 0x800) out += char(0xe0 | (code >> 12));
                        else out += char(0xc0 | (code >> 6));
                        if (code >= 0x800) out += char(0x80 | ((code >> 6) & 63));
                        out += char(0x80 | (code & 63));
                    }
                    continue;
                }
                default: fail("escape de texto inválido");
                }
            } else if (static_cast<unsigned char>(c) < 32 && c != '\t') fail("carácter de control en el texto");
            out += c;
        }
        if (peek() != quote) fail("falta la comilla final");
        pos++;
        return out;
    }
    std::string path() {
        std::string result;
        do {
            ws();
            if (peek() == '"' || peek() == '\'') {
                auto component = string();
                // Un punto entre comillas forma parte del nombre, no de la ruta.
                if (component.find_first_of(".[]") != std::string::npos) result += '\0';
                result += component;
            } else {
                const auto start = pos;
                while (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_' || peek() == '-') pos++;
                if (pos == start) fail("se esperaba una clave");
                result += text.substr(start, pos - start);
            }
            ws();
            if (peek() != '.') return result;
            result += text[pos++];
        } while (true);
    }
    Value read_value() {
        ws();
        Value value{pos, pos};
        if (peek() == '[') {
            value.form = Form::list;
            pos++;
            array_ws();
            while (peek() != ']') {
                if (peek() != '"' && peek() != '\'') fail("se esperaba texto entre comillas en la lista");
                value.items.push_back(string());
                array_ws();
                if (peek() == ']') break;
                if (peek() != ',') fail("se esperaba , o ]");
                pos++;
                array_ws();
            }
            pos++;
        } else if (peek() == '"' || peek() == '\'') {
            value.form = Form::string;
            value.items.push_back(string());
        } else {
            const auto start = pos;
            while (pos < text.size() && peek() != '#' && !std::isspace(static_cast<unsigned char>(peek()))) pos++;
            if (pos == start) fail("falta el valor");
            value.items.emplace_back(text.substr(start, pos - start));
        }
        value.end = pos;
        ws();
        if (pos < text.size() && peek() != '#' && peek() != '\n') fail("sobra texto tras el valor");
        return value;
    }
    // Localiza los límites sin interpretar valores de opciones que este port no conoce.
    std::pair<size_t, size_t> raw_value(std::vector<std::string_view>* comments = nullptr) {
        ws();
        const size_t start = pos;
        std::string closes;
        while (pos < text.size()) {
            const char c = peek();
            if (c == '#' || c == '\n') {
                if (closes.empty()) break;
                const auto start = pos;
                next_line();
                if (comments && c == '#') {
                    auto end = pos;
                    while (text[end - 1] == '\n' || text[end - 1] == '\r') end--;
                    comments->push_back(text.substr(start, end - start));
                }
                continue;
            }
            if (c == '"' || c == '\'') {
                const std::string delimiter(3, c);
                if (!text.substr(pos).starts_with(delimiter)) { string(); continue; }
                pos += 3;
                while (pos < text.size() && !text.substr(pos).starts_with(delimiter)) {
                    if (c == '"' && peek() == '\\') pos++;
                    if (peek() == '\n') line++;
                    if (pos < text.size()) pos++;
                }
                if (pos == text.size()) fail("falta el cierre del texto");
                pos += 3;
                for (int i = 0; i < 2 && peek() == c; i++) pos++;
                continue;
            }
            if (c == '[' || c == '{') closes += c == '[' ? ']' : '}';
            if (c == ']' || c == '}') {
                if (closes.empty() || closes.back() != c) fail("cierre de valor inesperado");
                closes.pop_back();
            }
            pos++;
        }
        if (!closes.empty()) fail(std::string("falta ") + closes.back());
        size_t end = pos;
        while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) end--;
        if (end == start) fail("falta el valor");
        return {start, end};
    }
    bool next(Entry& entry) {
        ws();
        while (peek() == '#' || peek() == '\n') {
            next_line();
            ws();
        }
        if (pos == text.size()) return false;
        if (peek() == '[') {
            pos++;
            const bool array = peek() == '[';
            if (array) pos++;
            section = path();
            if (peek() != ']') fail("falta ]");
            pos++;
            if (array) {
                if (peek() != ']') fail("falta ]");
                pos++;
                section = "[" + section + "]";
            }
            ws();
            if (pos < text.size() && peek() != '#' && peek() != '\n') fail("sobra texto tras la sección");
            entry = {section, {}, 0, std::nullopt};
        } else {
            auto key = path();
            if (peek() != '=') fail("se esperaba clave = valor");
            pos++;
            entry = {section, std::move(key), 0, raw_value()};
        }
        next_line();
        entry.end = pos;
        return true;
    }
};

std::string full_id(const Entry& e) {
    return e.section.empty() ? e.key : e.section + "." + e.key;
}

enum class Kind { boolean, integer, decimal, string, choice, list };
struct Choice { std::string value; const char *es, *en; };
struct Spec {
    std::string section, key;
    Kind kind;
    std::string initial;
    const char *es, *en, *detail_es, *detail_en;
    double min = 0, max = 0;
    std::vector<Choice> choices;
    std::function<void(Config&, const Value&)> apply;
    bool visible = true;
    bool clamp = false;
};

bool is_binding(std::string_view section) {
    return section == "teclas" || section == "mando" || section.starts_with("teclas.") || section.starts_with("mando.");
}

}  // namespace

std::string toml_string(std::string_view value) {
    std::string out = "\"";
    for (unsigned char c : value) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 32 || c == 127) {
                constexpr char hex[] = "0123456789abcdef";
                out += "\\u00";
                out += hex[c >> 4];
                out += hex[c & 15];
            } else out += static_cast<char>(c);
        }
    }
    return out + '"';
}

namespace {
std::string id(const Spec& s) { return s.section + "." + s.key; }
const auto enabled = [](const Value& v) { return v.items.front() == "true"; };
const auto number = [](const Value& v) { return v.number; };

const std::vector<Spec>& schema() {
    static const auto all = [] {
        using enum Kind;
        std::vector<Spec> options;
        auto add = [&](const char* section, const char* key, Kind kind, const char* initial,
                       const char* es, const char* en, const char* des, const char* den,
                       auto member, double min = 0, double max = 0,
                       std::vector<Choice> choices = {}, bool clamp = false) {
            options.push_back({section, key, kind, initial, es, en, des, den, min, max, std::move(choices),
                [member, min, max, clamp](Config& c, const Value& v) {
                    using T = std::remove_cvref_t<decltype(c.*member)>;
                    if constexpr (std::is_same_v<T, std::string>) c.*member = v.items.front();
                    else if constexpr (std::is_same_v<T, bool>) c.*member = enabled(v);
                    else c.*member = static_cast<T>(clamp ? std::clamp(number(v), min, max) : number(v));
                }, true, clamp});
        };
        auto special = [&](const char* section, const char* key, Kind kind, const char* initial,
                           const char* es, const char* en, const char* des, const char* den,
                           std::vector<Choice> choices, auto apply) {
            options.push_back({section, key, kind, initial, es, en, des, den, 0, 0, std::move(choices), apply});
        };
        add("ventana", "ancho", integer, "1280", "Ancho", "Width", "Ancho de la ventana en píxeles.", "Window width in pixels.", &Config::width, 640, 7680);
        add("ventana", "alto", integer, "720", "Alto", "Height", "Alto de la ventana en píxeles.", "Window height in pixels.", &Config::height, 360, 4320);
        std::vector<Choice> renders{{"auto", "Automática", "Automatic"}};
        for (auto height : kRenderHeights) renders.push_back({std::to_string(height) + "p", nullptr, nullptr});
        renders.push_back({"personalizada", "Personalizada", "Custom"});
        special("ventana", "resolucion_render", choice, R"("auto")", "Resolución de render", "Render resolution",
                "Ajuste que puedes activar en Opciones > Gráficos. El ancho sigue la proporción de la ventana.",
                "Preset you can enable under Options > Graphics. Width follows the window aspect ratio.",
                std::move(renders), [](Config&, const Value&) {});
        add("ventana", "escala_render", decimal, "1.0", "Escala personalizada", "Custom scale",
            "Este ajuste se usa al personalizar el render. 1,0 usa la resolución dinámica del juego.",
            "Applies in Custom mode. 1.0 uses the game's dynamic resolution.", &Config::render_scale, 0.5, 2.0);
        add("ventana", "render_configurada", boolean, "true", "Aplicar el ajuste de render al iniciar", "Apply the render preset at launch",
            "Si está desactivado, el juego inicia con resolución automática y conserva el ajuste elegido.",
            "When disabled, the game starts with automatic resolution and keeps the selected preset.",
            &Config::render_configured);
        special("ventana", "modo", choice, R"("ventana")", "Modo de ventana", "Window mode",
                "La pantalla completa respeta el tamaño configurado. Sin bordes usa el tamaño del monitor.",
                "Fullscreen uses the configured size. Borderless uses the monitor size.",
                {{kScreenNames[0], "Ventana", "Windowed"}, {kScreenNames[1], "Pantalla completa", "Fullscreen"},
                 {kScreenNames[2], "Sin bordes", "Borderless"}},
                [](Config& c, const Value& v) { c.screen = std::find(std::begin(kScreenNames), std::end(kScreenNames), v.items.front()) - kScreenNames; });
        add("ventana", "dpi", integer, "0", "Densidad de la interfaz (DPI)", "Interface density (DPI)",
            "En Automática, toda la interfaz se adapta a la resolución. La pestaña Interfaz permite ajustar solo el HUD.",
            "Automatic scales the whole interface with resolution. The Interface tab can adjust the HUD on its own.", &Config::dpi, 0, 960);
        add("ventana", "pausa_sin_foco", boolean, "true", "Pausar al perder el foco", "Pause on focus loss",
            "Pausa el juego y silencia el audio al cambiar de ventana.", "Pauses the game and mutes audio when switching windows.", &Config::pause_on_focus_loss);
        special("juego", "version", choice, R"("auto")", "Versión del juego", "Game version",
                "Automática abre la versión preparada más reciente.", "Automatic opens the newest prepared version.",
                {{"auto", "Automática", "Automatic"}, {PB3_CONFIG_VERSION, nullptr, nullptr}}, [](Config&, const Value&) {});
        add("juego", "idioma", string, R"("en_US")", "Idioma del juego", "Game language",
            "Idioma de la interfaz dentro del juego.", "Language of the in-game interface.", &Config::locale, 0, 0,
            {{"de_DE", "Alemán", "German"}, {"es_MX", "Español", "Spanish"}, {"fr_FR", "Francés", "French"},
             {"id_ID", "Indonesio", "Indonesian"}, {"en_US", "Inglés", "English"}, {"it_IT", "Italiano", "Italian"},
             {"pt_BR", "Portugués", "Portuguese"}});
        add("juego", "calidad", choice, R"("menu")", "Calidad gráfica", "Graphics quality",
            "Desde el juego conserva la elección en Opciones > Gráficos.", "In-game setting keeps the choice under Options > Graphics.", &Config::quality, 0, 0,
            {{"menu", "Desde el juego", "In-game setting"}, {"auto", "Automática", "Automatic"}, {"alta", "Alta", "High"}, {"baja", "Baja", "Low"}});
        add("juego", "memoria_mb", integer, "3906", "Memoria del juego (MB)", "Game memory (MB)",
            "3906 es el valor automático. Con 4096 o más, el juego reserva cerca de 1 GB más de GPU para texturas HD que el port no incluye.",
            "3906 is the automatic value. At 4096 or more, the game reserves about 1 GB more GPU memory for HD textures that the port does not include.",
            &Config::mem_mb, 3235, 65536);
        add("gpu", "dispositivo", string, R"("auto")", "Dispositivo", "Device",
            "En Linux: auto prefiere la GPU dedicada. También admite el nombre exacto, UUID o software.",
            "On Linux: auto prefers a discrete GPU. Also accepts an exact name, UUID or software.", &Config::gpu_device);
        add("gpu", "texturas", choice, R"("bc7")", "Formato de texturas", "Texture format",
            "BC7 convierte y guarda las texturas en caché. ASTC emulado usa más memoria. RGBA8 es para depuración.",
            "BC7 converts and caches textures. Emulated ASTC uses more memory. RGBA8 is for debugging.", &Config::textures, 0, 0,
            {{"bc7", "BC7", "BC7"}, {"astc_emulado", "ASTC emulado", "Emulated ASTC"}, {"rgba8", "RGBA8", "RGBA8"}});
        add("gpu", "limite_mb", integer, "2600", "Límite de memoria (MB)", "Memory limit (MB)",
            "Limita la memoria de vídeo que puede reservar el juego. 2600 es el valor automático: con una GPU dedicada y más de 8 GB de RAM, "
            "el 75 % de la VRAM, de 2600 a 12288; en los demás equipos, 2600.",
            "Limits how much video memory the game can allocate. 2600 is the automatic value: with a discrete GPU and more than 8 GB of RAM, "
            "75% of VRAM, from 2600 to 12288; on other computers, 2600.", &Config::gpu_mb, 512, 65536);
        add("gpu", "memoria_cpu", choice, R"("all")", "Caché de memoria visible a CPU", "CPU-visible memory caching",
            "Controla qué memoria visible a la CPU se asigna con caché.", "Controls which CPU-visible allocations are cached.", &Config::cached, 0, 0,
            {{"0", "Desde el juego", "In-game setting"}, {"read", "Lecturas", "Reads"}, {"all", "Toda", "All"}});
        add("audio", "activado", boolean, "true", "Activar audio", "Enable audio",
            "Activa la salida de sonido del port.", "Enables sound output from the port.", &Config::audio);
        add("raton", "sensibilidad", decimal, "1.0", "Sensibilidad", "Sensitivity",
            "A 1,0 la cámara gira 360 grados por cada 5760 puntos del ratón.",
            "At 1.0, the camera turns 360 degrees per 5760 mouse counts.", &Config::mouse_speed, 0.05, 20);
        add("raton", "invertir_y", boolean, "false", "Invertir eje vertical", "Invert vertical axis",
            "Invierte el movimiento vertical de la cámara.", "Reverses vertical camera movement.", &Config::mouse_invert);
        add("raton", "rueda", integer, "40", "Desplazamiento de rueda", "Scroll wheel step",
            "Distancia que mueve una lista en el juego cada paso de la rueda, en puntos de interfaz.",
            "Distance a game list scrolls per wheel step, in interface points.", &Config::wheel_step, 10, 400);
        add("interfaz", "hud_escala", integer, "70", "Escala del HUD (%)", "HUD scale (%)",
            "Ajusta la interfaz de la partida y las etiquetas de sus controles.",
            "Size of the in-game HUD, including control labels.", &Config::hud_scale, kMinScale, kMaxScale, {}, true);
        add("interfaz", "ayuda_escala", integer, "70", "Escala de la ayuda (%)", "Controls help scale (%)",
            "Tamaño del panel de controles (F1 por defecto).", "Size of the controls overlay (F1 by default).", &Config::help_scale, kMinScale, kMaxScale, {}, true);
        add("interfaz", "minimapa_escala", integer, "70", "Escala del minimapa (%)", "Minimap scale (%)",
            "Tamaño del minimapa, independiente del resto del HUD.", "Size of the minimap, independent of the rest of the HUD.",
            &Config::minimap_scale, kMinScale, kMaxScale, {}, true);
        add("interfaz", "hud_minimo", boolean, "false", "HUD mínimo", "Minimal HUD",
            "Oculta botones de pausa y del vehículo. Las asignaciones siguen activas.",
            "Hides pause and vehicle buttons. Bindings still work.", &Config::minimal_hud);
        auto radio = [&](const char* key, Kind kind, const char* initial, const char* es, const char* en,
                         const char* des, const char* den, auto apply,
                         double min = 0, double max = 0, std::vector<Choice> choices = {}) {
            options.push_back({"radio", key, kind, initial, es, en, des, den, min, max, std::move(choices), apply});
        };
        radio("fuente", choice, R"("juego")", "Fuente de radio", "Radio source",
              "Elige qué radio se oye en los vehículos.", "Choose which radio plays in vehicles.", [](Config& c, const Value& v) {
            c.radio.source = static_cast<radio::Source>(std::find(std::begin(radio::source_names), std::end(radio::source_names),
                                                                 v.items.front()) - radio::source_names);
        }, 0, 0, {{radio::source_names[0], "Radio del juego", "Game radio"}, {radio::source_names[1], "Música local", "Local music"},
                  {radio::source_names[2], "Estaciones propias", "Custom stations"}, {radio::source_names[3], "Carpeta F7", "F7 folder"}});
        radio("volumen", integer, "100", "Volumen de radio (%)", "Radio volume (%)",
              "Volumen de la música local y de las estaciones propias.", "Volume for local music and custom stations.",
              [](Config& c, const Value& v) { c.radio.volume = number(v); }, 0, 100);
        radio("carpeta", string, "\"\"", "Carpeta de música", "Music folder",
              "Si está vacía, se usa la carpeta Música del sistema.", "Leave empty to use the system Music folder.",
              [](Config& c, const Value& v) { c.radio.folder = v.items.front(); });
        radio("incluir_subcarpetas", boolean, "true", "Incluir subcarpetas", "Include subfolders",
              "Busca música local también dentro de las subcarpetas.", "Search for local music in subfolders as well.",
              [](Config& c, const Value& v) { c.radio.recursive = enabled(v); });
        radio("orden", choice, R"("alfabetico")", "Orden de reproducción", "Playback order",
              "Se aplica a la lista de música local.", "Applies to the local music playlist.",
              [](Config& c, const Value& v) { c.radio.shuffle = v.items.front() == "aleatorio"; }, 0, 0,
              {{"alfabetico", "Alfabético", "Alphabetical"}, {"aleatorio", "Aleatorio", "Shuffle"}});
        radio("carpetas_estaciones", list, "[]", "Carpetas de estaciones", "Station folders",
              "Cada estación busca música en su carpeta y sus subcarpetas.", "Each station searches its folder and subfolders.",
              [](Config& c, const Value& v) { c.radio.station_folders = v.items; });
        radio("nombres_estaciones", list, "[]", "Nombres en el orden de las carpetas", "Names in folder order",
              "Un nombre vacío usa el nombre de la carpeta.", "An empty name uses the folder name.",
              [](Config& c, const Value& v) { c.radio.station_names = v.items; });
        for (bool key : {true, false}) {
            for (const auto& action : kActions) {
                const char* initial = key ? action.keys : action.pad;
                if (initial)
                    options.push_back({key ? "teclas" : "mando", action.name, list, initial,
                        action.es, action.en, action.es, action.en, 0, 0, {},
                        [key, name = action.name](Config& c, const Value& v) { (key ? c.keys : c.pad)[name] = v.items; }, false});
            }
            for (int i = 0; i < kContextCount; i++) {
                const auto context = static_cast<ControlContext>(i);
                for (const auto& action : kActions) {
                    if (!(action.when & context_bit(context))) continue;
                    options.push_back({binding_section(context, key), action.name, list, {},
                        action.es, action.en, action.es, action.en, 0, 0, {},
                        [key, i, name = action.name](Config& c, const Value& v) { c.controls[i][key ? 0 : 1][name] = v.items; },
                        context != ControlContext::pause});
                }
            }
        }
        return options;
    }();
    return all;
}

const Spec* find_spec(const std::string& section, const std::string& key) {
    const auto& specs = schema();
    const auto it = std::ranges::find_if(specs, [&](const Spec& s) { return s.section == section && s.key == key; });
    return it == specs.end() ? nullptr : &*it;
}

const std::vector<std::string>& mouse_names() {
    static const std::vector<std::string> names{"Mouse Left", "Mouse Right", "Mouse Middle", "Mouse X1", "Mouse X2", "Wheel Up", "Wheel Down"};
    return names;
}

std::string canonical_binding(std::string_view name, bool key) {
    const std::string text(name);
    if (key) {
        if (std::ranges::find(mouse_names(), text) != mouse_names().end()) return text;
        return SDL_GetScancodeName(SDL_GetScancodeFromName(text.c_str()));
    }
    const bool half = !text.empty() && (text.back() == '+' || text.back() == '-');
    const auto axis = SDL_GetGamepadAxisFromString((half ? text.substr(0, text.size() - 1) : text).c_str());
    if (axis != SDL_GAMEPAD_AXIS_INVALID)
        return std::string(SDL_GetGamepadStringForAxis(axis)) + (half ? text.substr(text.size() - 1) : "");
    const char* button = SDL_GetGamepadStringForButton(SDL_GetGamepadButtonFromString(text.c_str()));
    return !half && button ? button : "";
}

void validate(const Spec& s, Value& v, bool strict) {
    const auto fail = [&](const char* reason) { throw std::runtime_error(id(s) + ": " + reason); };
    if (s.kind == Kind::list) {
        if (v.form != Form::list) fail("se esperaba una lista de textos");
        if (is_binding(s.section)) {
            for (auto& item : v.items) {
                const auto name = canonical_binding(item, s.section.starts_with("teclas"));
                if (name.empty()) throw std::runtime_error(id(s) + ": no existe " + toml_string(item));
                item = name;
            }
        }
        return;
    }
    if (v.form == Form::list) fail("se esperaba un valor único");
    const auto& item = v.items.front();
    if (s.kind == Kind::boolean) {
        if (v.form != Form::bare || (item != "true" && item != "false")) fail("se esperaba true o false");
    } else if (s.kind == Kind::integer || s.kind == Kind::decimal) {
        size_t end = 0;
        const bool integer = s.kind == Kind::integer;
        double n = 0;
        if (v.form != Form::bare) fail("se esperaba un número");
        {
            // from_chars no depende de LC_NUMERIC y no cambia la interpretación en la ventana.
            const char* start = item.data() + item.starts_with('+');
            const char* finish = item.data() + item.size();
            if (integer) {
                int value;
                const auto result = std::from_chars(start, finish, value);
                if (result.ec != std::errc{}) fail("se esperaba un entero");
                n = value;
                end = result.ptr - item.data();
            } else {
                const auto result = std::from_chars(start, finish, n, std::chars_format::general);
                if (result.ec != std::errc{}) fail("se esperaba un número");
                end = result.ptr - item.data();
            }
        }
        if (end != item.size() || !std::isfinite(n)) fail(integer ? "se esperaba un entero" : "se esperaba un número");
        v.number = n;
        if (n < s.min || n > s.max) {
            if (strict || !s.clamp) throw std::runtime_error(id(s) + ": fuera del intervalo " +
                std::to_string(s.min) + "–" + std::to_string(s.max));
            if (!strict) std::fprintf(stderr, "[config] %s: %s fuera del intervalo; se ajusta al límite\n", id(s).c_str(), item.c_str());
        }
    } else {
        if (v.form != Form::string) fail("se esperaba texto entre comillas");
        if (s.kind == Kind::choice && std::ranges::find(s.choices, item, &Choice::value) == s.choices.end())
            fail("valor fuera de la lista");
        if (s.key == "idioma" && (item.size() != 5 || item[2] != '_')) fail("se esperaba algo como \"es_MX\"");
        if (s.key == "dispositivo" && item.empty()) fail("se esperaba auto, software, un nombre o un UUID");
    }
}

}  // namespace

int dpi_for(int w, int h) {
    int s = std::min(w, h);
    return s >= 1440 ? 640 : s >= 1080 ? 480 : s >= 720 ? 320 : 240;   // xxxhdpi, xxhdpi, xhdpi, hdpi
}

RenderPlan render_plan(uint32_t width, uint32_t height, uint32_t fixed_height, float scale) {
    if (fixed_height) {
        if (fixed_height == height) return {width, height, 1.0f, false};
        const uint32_t scaled_width = std::max<uint64_t>(2, 2 * ((uint64_t(width) * fixed_height + height) / (2ull * height)));
        const bool blit = fixed_height > height;
        return {scaled_width, fixed_height, blit ? 1.0f : static_cast<float>(fixed_height) / height, blit};
    }
    if (scale > 1.0f) {
        const auto even = [scale](uint32_t n) { return 2 * static_cast<uint32_t>(std::lround(n * static_cast<double>(scale) / 2)); };
        return {even(width), even(height), 1.0f, true};
    }
    return {width, height, scale < 1.0f ? scale : 0.0f, false};
}

std::string binding_section(ControlContext context, bool key) {
    return std::string(key ? "teclas." : "mando.") + kContextSections[static_cast<int>(context)];
}

const std::vector<std::string>& Config::bindings(ControlContext context, bool key, std::string_view action) const {
    const auto& map = controls[static_cast<int>(context)][key ? 0 : 1];
    const auto it = map.find(action);
    static const std::vector<std::string> empty;
    return it == map.end() ? empty : it->second;
}

namespace {
void inherit_controls(Config& c) {
    for (int i = 0; i < kContextCount; ++i) {
        const auto context = static_cast<ControlContext>(i);
        for (const auto& action : kActions) {
            if (!(action.when & context_bit(context))) continue;
            const std::string_view name = action.name;
            const char* legacy = name == "subir" ? "saltar" : action.name;
            c.controls[i][0].try_emplace(action.name, c.keys.at(legacy));
            auto values = c.pad.at(legacy);
            if (context == ControlContext::foot && (name == "disparar" || name == "apuntar")) {
                for (const auto& binding : c.pad.at(name == "disparar" ? "acelerar" : "frenar"))
                    if (std::ranges::find(values, binding) == values.end()) values.push_back(binding);
            }
            c.controls[i][1].try_emplace(action.name, std::move(values));
        }
    }
}
using Values = std::map<std::string, Value, std::less<>>;
struct ReadConfig {
    Config config;
    Values values;
    std::map<std::string, std::string, std::less<>> errors;
};

Value read_spec(const Spec& spec, std::string_view text, bool strict = false) {
    auto value = Parser(text).read_value();
    validate(spec, value, strict);
    return value;
}

ReadConfig read_config(const std::string& text, bool editable = false) {
    ReadConfig result;
    for (const auto& spec : schema()) {
        if (!spec.initial.empty()) spec.apply(result.config, read_spec(spec, spec.initial));
    }
    Parser parser(text);
    for (Entry entry; parser.next(entry);) {
        if (!entry.value) continue;
        auto key = full_id(entry);
        const auto dot = key.rfind('.');
        if (dot == key.npos) continue;
        const auto* spec = find_spec(key.substr(0, dot), key.substr(dot + 1));
        if (!spec) continue;
        const auto [begin, end] = *entry.value;
        try {
            auto value = read_spec(*spec, std::string_view(text).substr(begin, end - begin));
            spec->apply(result.config, value);
            result.values.insert_or_assign(key, std::move(value));
        } catch (const std::runtime_error& err) {
            if (!editable) throw;
            result.errors[key] = err.what();
        }
    }
    inherit_controls(result.config);
    if (const auto preset = result.values.find("ventana.resolucion_render"); preset != result.values.end()) {
        const auto& name = preset->second.items.front();
        if (name == "auto") result.config.render_scale = 1.0f;
        else if (name != "personalizada") result.config.render_height = static_cast<uint32_t>(std::stoi(name));
    }
    return result;
}

std::string json_value(const Spec& spec, const Value& value) {
    using enum Kind;
    switch (spec.kind) {
    case list: return toml_list(value.items);
    case integer: return std::to_string(static_cast<int>(std::clamp(value.number, spec.min, spec.max)));
    case decimal: {
        char buf[64];
        const auto written = std::to_chars(std::begin(buf), std::end(buf), value.number);
        return {buf, written.ptr};
    }
    case boolean: return value.items.front();
    case string: case choice: return toml_string(value.items.front());
    }
    return {};
}

std::string binding_value(const Spec& spec, const Config& config) {
    const auto dot = spec.section.find('.');
    const auto context = std::find(std::begin(kContextSections), std::end(kContextSections), spec.section.substr(dot + 1));
    return toml_list(config.bindings(static_cast<ControlContext>(context - kContextSections),
                                     spec.section.starts_with("teclas"), spec.key));
}

std::string string_map(const std::map<std::string, std::string, std::less<>>& values) {
    std::string out = "{";
    for (const auto& [k, v] : values) {
        if (out.size() > 1) out += ',';
        out += toml_string(k) + ":" + toml_string(v);
    }
    return out + "}";
}
}  // namespace

Config parse_config(const std::string& text) { return read_config(text).config; }

std::string config_defaults() {
    std::string out = "# Payback 3 UP. Las opciones que falten usan los valores por defecto.\n";
    std::string last;
    for (const auto& s : schema()) {
        if (s.initial.empty()) continue;
        if (s.section != last) {
            out += "\n[" + s.section + "]\n";
            last = s.section;
        }
        out += "# ";
        out += s.detail_es;
        out += '\n';
        if (s.key == "resolucion_render") out += "# ";   // conserva escala_render si no se elige un preset
        out += s.key + " = " + s.initial + "\n";
    }
    return out;
}

std::string config_model(const std::string& text) {
    const auto defaults = read_config("");
    const auto actual = read_config(text, true);
    std::string out = "{\"opciones\":[";
    bool first = true;
    for (const auto& s : schema()) {
        if (!s.visible) continue;
        const auto key = id(s);
        const auto it = actual.values.find(key);
        const auto def = s.initial.empty() ? binding_value(s, defaults.config) : json_value(s, read_spec(s, s.initial));
        auto current = s.initial.empty() ? binding_value(s, actual.config) :
                       it != actual.values.end() ? json_value(s, it->second) : def;
        if (s.key == "resolucion_render" && it == actual.values.end() && actual.config.render_scale != 1.0f)
            current = "\"personalizada\"";
        static constexpr const char* tipos[] = {"booleano", "entero", "decimal", "texto", "seleccion", "lista"};
        if (!std::exchange(first, false)) out += ',';
        out += "{\"id\":" + toml_string(key) + ",\"pestana\":" + toml_string(s.section.substr(0, s.section.find('.'))) +
            ",\"contexto\":" + toml_string(s.section.find('.') != std::string::npos ? s.section.substr(s.section.find('.') + 1) : "") +
            ",\"tipo\":" + toml_string(tipos[static_cast<int>(s.kind)]) + ",\"defecto\":" + def + ",\"valor\":" + current +
            ",\"es\":" + toml_string(s.es) + ",\"en\":" + toml_string(s.en) + ",\"descripcion_es\":" + toml_string(s.detail_es) +
            ",\"descripcion_en\":" + toml_string(s.detail_en) + ",\"min\":" + std::to_string(s.min) +
            ",\"max\":" + std::to_string(s.max) + ",\"selecciones\":[";
        bool first_choice = true;
        for (const auto& choice : s.choices) {
            if (!std::exchange(first_choice, false)) out += ',';
            out += "{\"valor\":" + toml_string(choice.value) + ",\"es\":" + toml_string(choice.es ? choice.es : choice.value) +
                   ",\"en\":" + toml_string(choice.en ? choice.en : choice.value) + "}";
        }
        out += "]}";
    }
    std::vector<std::string> buttons;
    for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; i++)
        if (const auto* name = SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(i))) buttons.push_back(name);
    for (int i = 0; i < SDL_GAMEPAD_AXIS_COUNT; i++) {
        const std::string name = SDL_GetGamepadStringForAxis(static_cast<SDL_GamepadAxis>(i));
        if (name.ends_with("trigger")) buttons.push_back(name);
        else for (char direction : {'-', '+'}) buttons.push_back(name + direction);
    }
    std::vector<std::string> scancodes;
    for (int i = 0; i < SDL_SCANCODE_COUNT; i++)
        scancodes.emplace_back(SDL_GetScancodeName(static_cast<SDL_Scancode>(i)));
    return out + "],\"radio_minimo\":" + std::to_string(radio::minimum_tracks) +
           ",\"errores\":" + string_map(actual.errors) + ",\"mando\":" + toml_list(buttons) +
           ",\"raton\":" + toml_list(mouse_names()) + ",\"scancodes\":" + toml_list(scancodes) + "}";
}

std::string config_edit(const std::string& text, const std::string& patch) {
    std::string updated = text;
    bool edited_stations = false;
    Parser parser(patch);
    for (Entry entry; parser.next(entry);) {
        if (!entry.value) continue;
        const auto* spec = find_spec(entry.section, entry.key);
        if (!spec || !spec->visible) throw std::runtime_error("opción no editable: " + full_id(entry));
        const auto [begin, end] = *entry.value;
        const auto value = patch.substr(begin, end - begin);
        read_spec(*spec, value, true);
        updated = set_option(updated, {entry.section, entry.key, value});
        edited_stations |= entry.section == "radio" && (entry.key == "carpetas_estaciones" || entry.key == "nombres_estaciones");
    }
    if (updated != text) {
        const auto config = parse_config(updated);
        if (edited_stations && config.radio.station_folders.size() != config.radio.station_names.size())
            throw std::runtime_error("Las listas de carpetas y nombres de estaciones deben tener la misma cantidad de entradas.");
    }
    return updated;
}

struct ConfigLock::File {
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
    ~File() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
#else
    int fd = -1;
    ~File() { if (fd >= 0) close(fd); }
#endif
};

ConfigLock::ConfigLock(const std::string& path) {
    if (path.empty() || path == "/dev/null") return;
    auto lock = std::filesystem::path(std::u8string(path.begin(), path.end()));
    if (lock.has_parent_path()) std::filesystem::create_directories(lock.parent_path());
    lock += ".lock";
    file = std::make_unique<File>();
#ifdef _WIN32
    file->handle = CreateFileW(lock.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file->handle == INVALID_HANDLE_VALUE) throw std::runtime_error("no se puede abrir el bloqueo de " + path);
    OVERLAPPED range{};
    const bool acquired = LockFileEx(file->handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &range);
#else
    file->fd = open(lock.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (file->fd < 0) throw std::runtime_error("no se puede abrir el bloqueo de " + path);
    const bool acquired = flock(file->fd, LOCK_EX | LOCK_NB) == 0;
#endif
    if (!acquired) throw std::runtime_error("otro proceso usa la configuración de " + path);
}

ConfigLock::~ConfigLock() = default;

Config load_config(const std::string& path) {
    std::string text;   // vacío: los valores por defecto
    if (!path.empty() && path != "/dev/null") {
        const auto file = std::filesystem::path(std::u8string(path.begin(), path.end()));
        std::ifstream in(file, std::ios::binary);
        if (in) {
            std::ostringstream contents;
            contents << in.rdbuf();
            if (in.bad()) throw std::runtime_error("no se puede leer " + path);
            text = contents.str();
        } else if (!std::filesystem::exists(file)) {
            if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path());
            std::ofstream(file, std::ios::binary) << config_defaults();
        } else throw std::runtime_error("no se puede leer " + path);
    }
    Config c = parse_config(text);
    if (path != "/dev/null") c.path = path;
    // El entorno manda sobre el fichero: los guiones de medida fijan así sus condiciones.
    setenv("PB3_MEMTOTAL_KB", std::to_string(c.mem_mb * 1024).c_str(), 0);
    if (c.gpu_mb != kAutoGpuMb) setenv("PB3_VRAM_MB", std::to_string(c.gpu_mb).c_str(), 0);   // sin ella, automático (vk_scale.inc)
    setenv("PB3_VK_CACHED", c.cached.c_str(), 0);
    setenv("PB3_TEXTURAS", c.textures.c_str(), 0);
    if (const char* r = std::getenv("PB3_RES"); r && std::sscanf(r, "%dx%d", &c.width, &c.height) != 2) throw std::runtime_error("PB3_RES: ANCHOxALTO");
    if (const char* q = std::getenv("PB3_CALIDAD")) c.quality = q;
    if (const char* l = std::getenv("PB3_LOCALE")) c.locale = l;
    if (const char* p = std::getenv("PB3_PAUSE")) c.pause_on_focus_loss = *p == '1';
    if (const char* a = std::getenv("PB3_AUDIO")) c.audio = *a == '1';
    return c;
}

std::string toml_list(const std::vector<std::string>& v) {
    std::string out = "[";
    for (const auto& item : v) {
        if (out.size() > 1) out += ", ";
        out += toml_string(item);
    }
    return out + "]";
}

std::string set_option(const std::string& text, const Option& o) {
    Parser parser(text);
    std::optional<std::pair<size_t, size_t>> current;
    size_t section_end = std::string::npos, dotted_end = std::string::npos;
    std::string dotted_prefix;
    const std::string id = o.section + "." + o.key;
    for (Entry entry; parser.next(entry);) {
        if (entry.section == o.section) section_end = entry.end;
        if (!entry.value) continue;
        const auto path = full_id(entry);
        if (path == id) current = entry.value;
        if (entry.section != o.section && path.starts_with(o.section + ".")) {
            const auto skip = entry.section.empty() ? 0 : entry.section.size() + 1;
            if (entry.section.empty() || o.section.starts_with(entry.section + ".")) {
                dotted_end = entry.end;
                dotted_prefix = o.section.substr(skip) + ".";
            }
        }
    }
    const size_t lf = text.find('\n');
    const std::string newline = lf != std::string::npos && lf > 0 && text[lf - 1] == '\r' ? "\r\n" : "\n";
    std::string out = text;
    if (current) {
        const Value updated = Parser(o.value).read_value();
        const auto [begin, end] = *current;
        const auto previous = std::string_view(text).substr(begin, end - begin);
        if (previous == o.value) return out;
        std::string replacement = o.value;
        if (previous.front() == '[' && updated.form == Form::list) {
            try {
                // El menú vuelve a enviar incluso las asignaciones que no cambiaron.
                if (Parser(previous).read_value().items == updated.items) return out;
            } catch (const std::runtime_error&) {
                // También se puede reemplazar una lista TOML con elementos de tipo inválido.
            }
            if (previous.find('\n') != std::string_view::npos) {
                std::vector<std::string_view> comments;
                Parser(previous).raw_value(&comments);
                replacement = "[" + newline;
                for (std::string_view comment : comments) {
                    replacement += "    ";
                    replacement += comment;
                    replacement += newline;
                }
                if (!updated.items.empty())
                    replacement += "    " + o.value.substr(updated.begin + 1, updated.end - updated.begin - 2) + newline;
                replacement += ']';
            }
        }
        out.replace(begin, previous.size(), replacement);
        return out;
    }

    std::string added = o.key + " = " + o.value + newline;
    if (section_end == std::string::npos && dotted_end != std::string::npos) {
        section_end = dotted_end;
        added.insert(0, dotted_prefix);
    }
    if (section_end == std::string::npos) {
        section_end = text.size();
        added = newline + "[" + o.section + "]" + newline + added;
    }
    if (section_end > 0 && text[section_end - 1] != '\n') added.insert(0, newline);
    out.insert(section_end, added);
    return out;
}

std::string save_options(const std::string& path, const std::vector<Option>& o) {
    if (path.empty()) return "";
    const auto file = std::filesystem::path(std::u8string(path.begin(), path.end()));
    std::string text;
    {
        std::ifstream in(file, std::ios::binary);
        if (!in) return "no se puede leer " + path;
        std::stringstream ss;
        ss << in.rdbuf();
        text = ss.str();
    }
    const auto previous = text;
    try {
        for (auto& x : o) text = set_option(text, x);
        if (text == previous) return "";
        parse_config(text);
    } catch (const std::runtime_error& err) {
        return err.what();
    }
    auto tmp = file;
    tmp += ".nuevo";   // si algo falla a medias, el fichero del usuario sigue entero
    std::ofstream out(tmp, std::ios::binary);
    out << text;
    out.close();
    if (!out) return "no se puede escribir " + path;
#ifdef _WIN32
    // El rename de C no pisa un fichero existente en Windows (falla con EEXIST): el .nuevo se quedaba
    // huérfano y port.toml no se actualizaba nunca.
    if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return "no se puede escribir " + path;
    }
#else
    if (std::rename(tmp.c_str(), file.c_str())) {
        std::remove(tmp.c_str());
        return "no se puede escribir " + path;
    }
#endif
    return "";
}

}  // namespace host

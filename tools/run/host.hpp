// host.hpp — lo que pone el PC alrededor del juego (M5): configuración, entrada y audio con SDL3.
// Va fuera de runtime/android porque el oráculo del teléfono compila aquello sin SDL.
#pragma once

#include <SDL3/SDL.h>

#include "controls.hpp"
#include "radio/settings.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace rt { struct Ctx; }

namespace host {

// ---------------------------------------------------------------- config.cpp: F7/port.toml
enum Screen { WINDOWED, FULLSCREEN, BORDERLESS };   // ventana.modo: "ventana", "completa", "sin_bordes"
extern const char* const kScreenNames[3];
constexpr int kMinScale = 20, kMaxScale = 250;      // [interfaz], en %
inline constexpr std::array<uint32_t, 8> kRenderHeights{480, 540, 720, 900, 1080, 1440, 1800, 2160};
struct Config {
    using Bindings = std::map<std::string, std::vector<std::string>, std::less<>>;
    int width{}, height{}, dpi{};   // dpi 0: el del perfil de la resolución
    float render_scale{};
    uint32_t render_height = 0;
    bool render_configured{};
    int screen{};
    bool pause_on_focus_loss{};
    bool audio{};
    radio::Settings radio;
    float mouse_speed{};
    bool mouse_invert{};
    int wheel_step{};                       // [raton] rueda: desplazamiento de una lista por paso de rueda, en dp
    int hud_scale{}, help_scale{}, minimap_scale{};   // [interfaz], en % del tamaño que elige el juego
    bool minimal_hud{};
    std::string locale;
    std::string quality;              // ajustes gráficos al arrancar
    int mem_mb{}, gpu_mb{};
    std::string cached;                // PB3_VK_CACHED (vk_mem.inc)
    std::string textures;              // PB3_TEXTURAS (vk_tex.inc)
    std::string gpu_device;
    Bindings keys, pad;                         // secciones originales de port.toml
    std::array<std::array<Bindings, 2>, kContextCount> controls;   // por contexto: teclado y ratón, mando
    const std::vector<std::string>& bindings(ControlContext context, bool key, std::string_view action) const;
    std::string path;                          // de dónde se leyó; vacío: los cambios no se guardan
    bool fixed_render() const { return render_height || render_scale != 1.0f; }
};
struct RenderPlan {
    uint32_t width, height;   // tamaño objetivo, antes de la cuantización interna del juego
    float scene_scale;        // 0: automática; 1: escena fija a tamaño completo
    bool blit;
};
RenderPlan render_plan(uint32_t width, uint32_t height, uint32_t fixed_height, float scale);
// Subconjunto de TOML: [sección], clave = "texto" | entero | true/false | ["a", "b"], y #. Lanza
// std::runtime_error si hay valores inválidos. Las claves desconocidas se conservan. Las escalas de [interfaz] fuera de
// kMinScale..kMaxScale se recortan, con un aviso en el registro.
Config parse_config(const std::string& text);
std::string config_defaults();
std::string config_model(const std::string& text);   // JSON: esquema y valores efectivos
std::string config_edit(const std::string& text, const std::string& patch);   // cambios TOML, validados
class ConfigLock {
public:
    explicit ConfigLock(const std::string& path);
    ~ConfigLock();
    ConfigLock(const ConfigLock&) = delete;
    ConfigLock& operator=(const ConfigLock&) = delete;

private:
    struct File;
    std::unique_ptr<File> file;
};

// Lee el fichero (lo crea con los valores por defecto, comentados, si no existe) y pone las variables
// PB3_* que correspondan sin pisar las que ya estén en el entorno. path vacío o /dev/null: valores por defecto.
Config load_config(const std::string& path);
// Cambia opciones del texto de un port.toml sin tocar el resto (orden, comentarios). value ya va en TOML.
struct Option { std::string section, key, value; };
std::string set_option(const std::string& text, const Option& o);
std::string toml_list(const std::vector<std::string>& v);   // ["a", "b"]
std::string toml_string(std::string_view value);             // "texto" (compatible con JSON)
std::string binding_section(ControlContext context, bool key);
std::string save_options(const std::string& path, const std::vector<Option>& o);   // devuelve el error, o ""
int dpi_for(int width, int height);            // perfil coherente: el lado corto son ~360 dp

// ---------------------------------------------------------------- input.cpp
void input_init(const Config& cfg, SDL_Window* win, const std::string& out);
void render_changed(bool configured, const char* reason);
// Un evento de SDL; true si era de entrada.
bool input_event(const SDL_Event& e);
// Una vez por vuelta del hilo principal: guion y captura del ratón. Devuelve un HostEvent.
int input_tick();
void set_screen(SDL_Window* win, const Config& cfg);   // aplica cfg.screen; hilo principal
void input_focus(bool on, bool scripted);      // suelta todo al perder el foco (los KEY_UP no llegan)

// ---------------------------------------------------------------- photo.cpp
void photo_init();
bool photo_writing_share();
void photo_complete(rt::Ctx* c);                // en el hilo del juego
void photo_wait();                             // al cerrar, antes de _Exit

// ---------------------------------------------------------------- audio.cpp
void audio_init(const std::string& out);       // OpenSL falso -> SDL_AudioStream
void audio_suspend(bool on);                   // silencio y pausa (pérdida de foco, cierre)
std::string audio_report();

}  // namespace host

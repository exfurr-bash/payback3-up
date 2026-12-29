// test_config — el lector de port.toml: valores por defecto, cambios sueltos y errores que deben rechazarse.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>

#include "host.hpp"

static int g_bad = 0;
static void expect(bool ok, const char* what) { if (!ok) g_bad++, std::printf("FALLA: %s\n", what); }
static void rejects(const char* text) {
    try { host::parse_config(text); } catch (const std::runtime_error&) { return; }
    g_bad++, std::printf("FALLA: se aceptó\n%s\n", text);
}

static void test_multiline() {
    const std::string text = R"toml([radio]
carpetas_estaciones = [ # carpetas locales
    "a[#],b", # ] no cierra la lista

    # [mando]
    "ruta\\con\"comillas",
] # emisoras
nombres_estaciones = [
    # sin nombres personalizados
]
[teclas]
saltar = [
    "J", # nota de J
    "Space",
] # salto
[mando]
entrar = ["y",
    "x"] # entrar
)toml";
    const auto c = host::parse_config(text);
    const auto folder = host::parse_config(host::set_option(text, {"radio", "fuente", "\"f7\""}));
    expect(folder.radio.source == host::radio::Source::folder && folder.radio.station_folders == c.radio.station_folders,
           "F7 playlist preserves station folders");
    expect(c.radio.station_folders == std::vector<std::string>{"a[#],b", "ruta\\con\"comillas"} &&
           c.radio.station_names.empty(), "listas de radio con comentarios y caracteres entre comillas");
    expect(c.keys.at("saltar") == std::vector<std::string>{"J", "Space"} &&
           c.pad.at("entrar") == std::vector<std::string>{"y", "x"}, "listas de teclas y mando en varias líneas");

    const host::Option same{"teclas", "saltar", host::toml_list({"J", "Space"})};
    const host::Option radio{"radio", "volumen", "65"};
    expect(host::set_option(text, same) == text, "conserva la lista si el menú reenvía el mismo valor");
    const std::string inserted = host::set_option(text, radio);
    std::string expected = text;
    expected.insert(expected.find("[teclas]"), "volumen = 65\n");
    expect(inserted == expected, "añade una opción después del cierre de la lista");

    const auto crlf = host::set_option("[teclas]\r\nsaltar = [\r\n    \"J\",\r\n] # salto",
                                       {"teclas", "saltar", "[]"});
    expect(crlf == "[teclas]\r\nsaltar = [\r\n] # salto" && host::parse_config(crlf).keys.at("saltar").empty(),
           "vacía una lista sin cambiar los saltos de línea");

    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "pb3-test-config-tmp";
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "port.toml").string();
    std::ofstream(path) << text;
    const host::Option changed{"mando", "entrar", host::toml_list({"a"})};
    expect(host::save_options(path, {same, radio, changed}).empty(), "guarda opciones en el archivo");
    std::ifstream in(path);
    const std::string saved{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    in.close();
    const std::string old_list = "[\"y\",\n    \"x\"]";
    expected.replace(expected.find(old_list), old_list.size(), "[\n    \"a\"\n]");
    expect(saved == expected, "el guardado sólo cambia las opciones editadas");
    const auto reloaded = host::parse_config(saved);
    expect(reloaded.radio.volume == 65 && reloaded.pad.at("entrar") == std::vector<std::string>{"a"},
           "vuelve a leer la configuración guardada");
    const auto commented = host::set_option(saved, {"teclas", "saltar", "[\"K\", \"L\"]"});
    expect(commented.find("saltar = [\n    # nota de J\n    \"K\", \"L\"\n] # salto") != std::string::npos &&
           host::parse_config(commented).keys.at("saltar") == std::vector<std::string>{"K", "L"},
           "conserva comentarios al reemplazar una lista");
    std::filesystem::remove_all(dir);

    rejects("[teclas]\nsaltar = [\n    \"J\", # falta cerrar ]\n");
    rejects("[teclas]\nsaltar = [\n    \"J\"\n    \"Space\"\n]\n");
    rejects("[teclas]\nsaltar = [\n    \"J\",\n] sobra\n");
}

static void test_control_contexts() {
    using host::ControlContext;
    using Keys = std::vector<std::string>;
    const auto defaults = host::parse_config("");
    expect(defaults.bindings(ControlContext::foot, false, "disparar") == Keys{"rightshoulder", "righttrigger"} &&
           defaults.bindings(ControlContext::foot, false, "apuntar") == Keys{"lefttrigger"} &&
           defaults.bindings(ControlContext::air, true, "subir") == Keys{"Space"}, "gatillos y subida por defecto");

    const std::string legacy = "[teclas]\nsaltar = [\"J\", \"Space\"] # salto\nfrenar = [\"Space\"]\n"
                               "[mando]\nfrenar = [\"leftshoulder\"]\nacelerar = []\n";
    const auto old = host::parse_config(legacy);
    expect(old.bindings(ControlContext::foot, true, "saltar") == Keys{"J", "Space"} &&
           old.bindings(ControlContext::foot, true, "apuntar") == Keys{"Mouse Right"} &&
           old.bindings(ControlContext::ground, true, "frenar") == Keys{"Space"} &&
           old.bindings(ControlContext::air, true, "subir") == Keys{"J", "Space"}, "salto, freno y subida heredados de port.toml");
    expect(old.bindings(ControlContext::foot, false, "apuntar") == Keys{"leftshoulder"} &&
           old.bindings(ControlContext::foot, false, "disparar") == Keys{"rightshoulder"}, "hereda los gatillos del mando y sus cambios");

    auto saved = host::set_option(legacy, {"teclas.aeronave", "subir", R"(["K"])"});
    saved = host::set_option(saved, {"teclas.terrestre", "frenar", R"(["Z"])"});
    saved = host::set_option(saved, {"mando.a_pie", "apuntar", "[]"});
    const auto cfg = host::parse_config(saved);
    expect(saved.starts_with(legacy) && cfg.bindings(ControlContext::foot, true, "saltar") == Keys{"J", "Space"} &&
           cfg.bindings(ControlContext::ground, true, "frenar") == Keys{"Z"} &&
           cfg.bindings(ControlContext::air, true, "subir") == Keys{"K"}, "guarda por contexto y conserva las secciones originales");
    expect(cfg.bindings(ControlContext::foot, false, "apuntar").empty() &&
           cfg.bindings(ControlContext::ground, false, "frenar") == Keys{"leftshoulder"}, "lista vacía explícita sólo a pie");
}

int main() {
    test_control_contexts();
    host::Config d = host::parse_config("");
    expect(d.width == 1280 && d.height == 720 && d.audio && d.screen == host::WINDOWED && d.textures == "bc7" && d.keys.at("adelante") == std::vector<std::string>{"W"}, "valores por defecto");
    host::Config c = host::parse_config("[ventana]\nancho = 1920 # nota\nalto = 1080\nmodo = \"sin_bordes\"\n[juego]\nidioma = \"es_MX\"\n"
                                        "[teclas]\nentrar = [\"G\", \"Return\"]\npausa = []\n[mando]\nsaltar = [\"righty-\"]\n");
    expect(c.width == 1920 && c.height == 1080 && c.screen == host::BORDERLESS && c.locale == "es_MX", "ventana e idioma");
    expect(c.keys.at("entrar").size() == 2 && c.keys.at("pausa").empty() && c.keys.at("adelante").size() == 1 && c.pad.at("saltar")[0] == "righty-", "teclas y mando");
    expect(d.render_scale == 1.0f, "escala de render por defecto");
    c = host::parse_config("[ventana]\nescala_render = 1.4\n" +
                           host::set_option("[interfaz]\n", {"interfaz", "hud_escala", "40"}));
    expect(c.render_scale == 1.4f && c.hud_scale == 40, "escalas de render e interfaz independientes");
    expect(host::parse_config("[ventana]\nescala_render = 0.5\n").render_scale == 0.5f &&
           host::parse_config("[ventana]\nescala_render = 2.0\n").render_scale == 2.0f, "extremos de escala de render");
    rejects("[ventana]\nescala_render = 0.49\n");
    rejects("[ventana]\nescala_render = 2.01\n");
    rejects("[ventana]\nescala_render = nan\n");
    auto plan = [](uint32_t w, uint32_t h, const std::string& options) {
        const auto cfg = host::parse_config("[ventana]\n" + options);
        return host::render_plan(w, h, cfg.render_height, cfg.render_scale);
    };
    rejects("[ventana]\nresolucion_render = \"810p\"\n");
    rejects("[ventana]\nresolucion_render = [\"720p\"]\n");
    const std::string preset = "[ventana]\nresolucion_render = \"1080p\" # preset\nescala_render = 1.5\n";
    const auto normal = host::set_option(preset, {"ventana", "render_configurada", "false"});
    const auto saved_render = host::parse_config(normal);
    expect(d.render_configured && !saved_render.render_configured && saved_render.render_height == 1080 &&
           saved_render.render_scale == 1.5f && normal.find("resolucion_render = \"1080p\" # preset") != normal.npos,
           "la selección normal conserva el preset y la escala");
    expect(plan(1920, 1080, "escala_render = 1.5\nresolucion_render = \"auto\"\n").scene_scale == 0.0f &&
           plan(1920, 1080, "resolucion_render = \"personalizada\"\nescala_render = 0.75\n").scene_scale == 0.75f &&
           plan(1920, 1080, "escala_render = 0.75\n").scene_scale == 0.75f, "precedencia de las opciones de render");
    const std::array<std::array<uint32_t, 8>, 2> widths{{
        {854, 960, 1280, 1600, 1920, 2562, 3202, 3842},
        {854, 960, 1280, 1600, 1920, 2560, 3200, 3840},
    }};
    for (size_t window = 0; window < widths.size(); ++window) {
        const uint32_t w = window == 0 ? 1366 : 1920, h = window == 0 ? 768 : 1080;
        for (size_t i = 0; i < host::kRenderHeights.size(); ++i) {
            const uint32_t height = host::kRenderHeights[i];
            const auto fixed = plan(w, h, "resolucion_render = \"" + std::to_string(height) + "p\"\nescala_render = 1.4\n");
            expect(fixed.width == widths[window][i] && fixed.height == height &&
                   fixed.scene_scale == (height < h ? static_cast<float>(height) / h : 1.0f) &&
                   fixed.blit == (height > h), "presets de render a 768p y 1080p");
        }
    }
    expect(plan(1280, 720, "resolucion_render = \"540p\"\n").scene_scale == 0.75f, "540p conserva la escala 0.75 a 720p");
    expect(d.gpu_device == "auto" &&
           host::parse_config("[gpu]\ndispositivo = \"GPU dedicada\"\n").gpu_device == "GPU dedicada" &&
           host::parse_config("[gpu]\ndispositivo = \"software\"\n").gpu_device == "software", "selección de GPU");
    rejects("[gpu]\ndispositivo = \"\"\n");
    rejects("[gpu]\ndispositivo = [\"auto\"]\n");
    c = host::parse_config("[raton]\nsensibilidad = 2.5\ninvertir_y = true\n[teclas]\ndisparar = [\"Mouse Right\", \"Wheel Up\"]\n");
    expect(c.mouse_speed == 2.5f && c.mouse_invert && c.keys.at("disparar").size() == 2, "ratón");
    expect(d.hud_scale == 70 && d.help_scale == 70 && d.minimap_scale == 70 && !d.minimal_hud, "interfaz por defecto");
    c = host::parse_config("[interfaz]\nhud_escala = 5\nayuda_escala = 999\nminimapa_escala = 135\nhud_minimo = true\n");
    expect(c.hud_scale == 20 && c.help_scale == 250 && c.minimap_scale == 135 && c.minimal_hud, "interfaz: recorta lo que se sale");
    c = host::parse_config(host::set_option("[interfaz]\nhud_escala = 100  # grande\n", {"interfaz", "hud_escala", "40"}));
    expect(c.hud_scale == 40, "interfaz: guardar");
    const std::string t = "# mía\n[teclas]\nsaltar = [\"#\"]  # salto\nmapa = [\"M\"]\n\n[raton]\ninvertir_y = false\n";
    std::string u = host::set_option(t, {"teclas", "saltar", host::toml_list({"\\", "J"})});
    expect(u.find("# mía\n") == 0 && u.find("# salto") != std::string::npos && u.find("[\"#\"]") == std::string::npos, "conserva los comentarios");
    expect(host::parse_config(u).keys.at("saltar") == std::vector<std::string>{"\\", "J"}, "cambia una tecla");
    u = host::set_option(host::set_option(u, {"teclas", "radio", "[\"Y\"]"}), {"mando", "radio", "[]"});
    c = host::parse_config(u);
    expect(c.keys.at("radio")[0] == "Y" && c.pad.at("radio").empty() && c.keys.at("mapa")[0] == "M" && !c.mouse_invert, "añade opciones y secciones");
    expect(host::set_option(u, {"mando", "radio", "[]"}) == u, "repetir no cambia nada");
    rejects("[juego]\nversion = \"0.0\"\n");
    rejects("[juego]\ncalidad = \"ultra\"\n");
    rejects("[raton]\ninvertir_y = 1\n");
    rejects("[raton]\nsensibilidad = 0\n");
    rejects("[raton]\nrueda = 5\n");
    expect(host::parse_config("[raton]\nrueda = 120\n").wheel_step == 120 && host::parse_config("").wheel_step == 40, "rueda");
    rejects("[ventana]\nancho = 12\n");
    rejects("[ventana]\nmodo = \"grande\"\n");
    rejects("[ventana]\nancho = \"mil\"\n");
    rejects("[juego]\nidioma = \"español\"\n");
    rejects("[interfaz]\nhud_escala = \"grande\"\n");
    rejects("[interfaz]\nhud_minimo = 1\n");
    rejects("[gpu]\nmemoria_cpu = \"mucha\"\n");
    rejects("[gpu]\ntexturas = \"dxt\"\n");
    rejects("[teclas]\nentrar = [\"NoExiste\"]\n");
    rejects("[mando]\nsaltar = [\"boton9\"]\n");
    // Una versión anterior del port puede convivir con claves y secciones de una más nueva.
    const std::string future = R"toml(# café
[ventana]
anchura = 12
futura = { fecha = 2026-12-26, lista = [1, 2] }
[teclas.a_pie]
frenar = ["Space"]
[teclas]
bailar = ["B"]
[[desconocida]]
nota = """
Los comentarios y [corchetes] son texto.
"""
)toml";
    expect(host::parse_config(future).width == 1280 &&
           host::config_edit(future, "[ventana]\nancho = 1100\n") ==
               host::set_option(future, {"ventana", "ancho", "1100"}),
           "el port ignora opciones futuras que el editor conserva");
    rejects("[ventana]\nancho = [\"1280\"]\n");
    rejects("[teclas]\nsaltar = \"Space\"\n");
    test_multiline();
    // Guardar sobre un port.toml que ya existe: en Windows el rename de C no pisa el destino y el modo de
    // ventana elegido en el menú se quedaba en port.toml.nuevo.
    const std::string tmp = "test_config_tmp.toml";
    { std::ofstream f(tmp); f << "[ventana]\nmodo = \"ventana\"\n"; }
    std::string err = host::save_options(tmp, {{"ventana", "modo", "\"sin_bordes\""}});
    host::Config saved = host::load_config(tmp);
    expect(err.empty() && saved.screen == host::BORDERLESS, "guardar sobre un fichero existente");
    std::remove(tmp.c_str());
    std::printf("config: %s\n", g_bad ? "con fallos" : "correcta");
    return g_bad != 0;
}

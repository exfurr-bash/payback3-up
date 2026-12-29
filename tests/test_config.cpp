// test_config — el lector de port.toml: valores por defecto, cambios sueltos y errores que deben rechazarse.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>

#include "frame_limit.hpp"
#include "gpu_limit.hpp"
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

static void test_frame_limit() {
    constexpr double ms = 1e6;
    // Un equipo simulado: cada cuadro cuesta cost(i) ns y el sistema despierta late ns tarde. Devuelve cuándo sigue cada cuadro.
    const auto run = [](int frames, double fps, auto cost, int64_t late = 0) {
        FrameLimit limit;
        std::vector<int64_t> at;
        int64_t now = 1'000'000'000;
        for (int i = 0; i < frames; ++i) {
            const int64_t due = limit.next(now, fps);
            if (due > now) now = due + late;
            at.push_back(now);
            now += static_cast<int64_t>(cost(i));
        }
        return at;
    };
    const auto rate = [](const std::vector<int64_t>& at) { return (at.size() - 1) * 1e9 / (at.back() - at.front()); };
    const auto near = [](double value, double want) { return std::abs(value - want) <= want * 1e-3; };
    for (const double fps : {30.0, 60.0, 90.0, 120.0})
        expect(near(rate(run(6000, fps, [=](int) { return 1 * ms; })), fps) &&
               near(rate(run(6000, fps, [=](int) { return 1 * ms; }, 900'000)), fps), "el límite no se desvía aunque el sistema despierte tarde");
    expect(near(rate(run(600, 60, [=](int) { return 25 * ms; })), 40), "un equipo lento no espera");
    expect(near(rate(run(600, 0, [=](int) { return 1 * ms; })), 1000), "0 quita el límite");
    expect(near(rate(run(6000, 60, [=](int i) { return i % 10 ? 5 * ms : 25 * ms; })), 60), "recupera un cuadro lento");
    const auto paused = run(200, 60, [=](int i) { return i == 100 ? 5000 * ms : 5 * ms; });
    int rushed = 0;
    for (size_t i = 102; i < paused.size(); ++i) rushed += paused[i] - paused[i - 1] < 16 * ms;
    expect(!rushed, "tras una pausa no hay una ráfaga de cuadros");

    // Cola FIFO de tres imágenes: cada una se ve en el primer refresco libre. Cuenta los refrescos que repiten imagen.
    const auto repeated = [](double hz) {
        const double refresh = 1e9 / hz;
        FrameLimit limit;
        double now = 0;
        std::vector<int64_t> shown;
        for (int i = 0; i < 20000; ++i) {
            if (shown.size() >= 3) now = std::max(now, shown[shown.size() - 3] * refresh);   // espera una imagen libre
            now = static_cast<double>(std::max(static_cast<int64_t>(now), limit.next(static_cast<int64_t>(now), paced_fps(60, true, hz))));
            now += 4e6 + i * 7919 % 5 * 1e6;   // de 4 a 8 ms por cuadro
            shown.push_back(std::max(shown.empty() ? 0 : shown.back() + 1, static_cast<int64_t>(std::ceil(now / refresh))));
        }
        return shown.back() - shown[100] - static_cast<int64_t>(shown.size() - 101);
    };
    for (const double hz : {59.94, 60.0, 60.056}) expect(repeated(hz) == 0, "a 60 Hz no se repite ni un cuadro");
    expect(paced_fps(60, false, 60.056) == 60 && paced_fps(60, true, 144) == 60 && paced_fps(60, true, 0) == 60 &&
           paced_fps(0, true, 60) == 0, "sin vsync o con otro monitor manda el límite");
}

static void test_gpu_limit() {
    constexpr auto dedicated = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, integrated = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    // Un equipo simulado: su RAM, y los montones de su GPU en MiB (los locales, y el de la RAM del sistema).
    const auto limit = [](int ram_mb, VkPhysicalDeviceType type, std::vector<VkDeviceSize> local) {
        VkPhysicalDeviceMemoryProperties memory{};
        memory.memoryHeaps[memory.memoryHeapCount++] = {VkDeviceSize(ram_mb) << 20, 0};
        for (auto mb : local) memory.memoryHeaps[memory.memoryHeapCount++] = {mb << 20, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
        return auto_gpu_mb(ram_mb, type, memory);
    };
    struct { const char* name; int ram_mb; VkPhysicalDeviceType type; std::vector<VkDeviceSize> local; int expected; } const cases[]{
        {"integrada", 31900, integrated, {16000}, 2600},
        {"2 GB", 15900, dedicated, {2048}, 2600},
        {"4 GB", 15900, dedicated, {4096}, 3072},
        {"4 GB sin ReBAR", 15900, dedicated, {3840, 256}, 3072},
        {"6 GB", 15900, dedicated, {6144}, 4608},
        {"8 GB", 15900, dedicated, {8176}, 6144},
        {"12 GB", 15900, dedicated, {12115}, 9216},
        {"16 GB", 31900, dedicated, {16368}, 12288},
        {"24 GB", 63900, dedicated, {24564}, 12288},
        {"8 GB de RAM", 8192, dedicated, {8192}, 2600},
        {"RAM desconocida", 0, dedicated, {8192}, 2600},
        {"VRAM desconocida", 15900, dedicated, {}, 2600},
        {"VRAM cero", 15900, dedicated, {0}, 2600},
        {"tipo desconocido", 15900, VK_PHYSICAL_DEVICE_TYPE_OTHER, {8192}, 2600},
        {"GPU virtual", 15900, VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU, {8192}, 2600},
    };
    for (const auto& c : cases) {
        const int mb = limit(c.ram_mb, c.type, c.local);
        if (mb != c.expected) g_bad++, std::printf("FALLA: límite de GPU, %s: %d en lugar de %d\n", c.name, mb, c.expected);
    }

    // En port.toml, 2600 y la opción ausente dejan el límite al runtime; cualquier otro valor se respeta.
    const auto clear = [] {
#ifdef _WIN32
        _putenv_s("PB3_VRAM_MB", "");
#else
        unsetenv("PB3_VRAM_MB");
#endif
    };
    clear();
    const std::string path = "test_config_limite.toml";
    const auto variable = [&](const char* text) -> std::string {
        std::ofstream(path) << text;
        host::load_config(path);
        const char* v = std::getenv("PB3_VRAM_MB");
        return v ? v : "";
    };
    expect(variable("").empty() && variable("[gpu]\nlimite_mb = 2600\n").empty(), "2600 es automático");
    expect(variable("[gpu]\nlimite_mb = 2601\n") == "2601", "respeta el límite elegido");
    clear();
    std::remove(path.c_str());
    expect(host::parse_config("").mem_mb == 3906 && host::parse_config("[juego]\nmemoria_mb = 8192\n").mem_mb == 8192, "memoria del juego");
}

int main() {
    test_control_contexts();
    test_frame_limit();
    test_gpu_limit();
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

// input.cpp — entrada del PC -> el juego (M5, tareas 3 y 4).
//
// El juego solo entiende toques (GameActivityMotionEvent) y la tecla BACK, pero por debajo conserva la lectura
// de un mando: FUN_003576cc pide los controles a FUN_0034b91c (que los saca de los toques) y los reparte en
// botones. El port se engancha ahí ([enganches] de targets/<versión>.toml) y pone los valores él mismo, sin toques de por medio:
//   * jugando: teclado, ratón capturado (cámara) y mando -> movimiento, cámara, disparo y botones del HUD;
//   * en los menús: flechas o WASD, Enter y Escape, o la cruceta y A/B, mueven la selección que el juego conserva de
//     cuando se usaba con mando; el ratón selecciona al pasar y su botón entra como un toque;
//   * texto -> el teclado propio del juego (HW_ShowKeyboardEx).
// Los toques entran como en Android: GameActivity.onTouchEvent -> onTouchEventNative(MotionEvent), y el
// glue lee el MotionEvent por JNI (getPointerId, getAxisValue...), que responde set_java_method.
//
// Guion (PB3_INPUT_PLAY=fichero, o un FIFO para dirigirlo en vivo) y grabación (PB3_INPUT_REC=fichero):
// una línea por evento, "segundos evento argumentos", con el tiempo desde el primer frame o desde el
// último "espera" cumplido. Formato en docs/GUION.md.
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include "f7_menu.hpp"
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "android/android.hpp"
#include "guest_args.hpp"
#include "guest_watch.hpp"
#include "host.hpp"
#include "radio/guest.hpp"
#include "radio/player.hpp"
#include "target.hpp"
#include "rt_host.hpp"

// Puntos de enganche en el código del juego ([enganches] de targets/<versión>.toml); los define recomp/all/table.cpp, en generated/<versión>/.
#define F7_HOOK(name, ...) extern bool (*hook_##name)(rt::Ctx*);
#include "f7_bindings.inc"
#undef F7_HOOK
extern bool (*hook_ctl_begin)(rt::Ctx*), (*hook_ctl_look)(rt::Ctx*), (*hook_ctl_camera)(rt::Ctx*), (*hook_ctl_walk)(rt::Ctx*),
    (*hook_ctl_end)(rt::Ctx*), (*hook_ctl_tap)(rt::Ctx*), (*hook_ctl_hold)(rt::Ctx*), (*hook_ctl_seat)(rt::Ctx*), (*hook_ctl_hud)(rt::Ctx*),
    (*hook_ctl_siren_a)(rt::Ctx*), (*hook_ctl_siren_b)(rt::Ctx*),
    (*hook_weapon_next)(rt::Ctx*), (*hook_weapon_prev)(rt::Ctx*), (*hook_ctl_hud_end)(rt::Ctx*), (*hook_ctl_trade)(rt::Ctx*),
    (*hook_menu_item)(rt::Ctx*), (*hook_phrase)(rt::Ctx*), (*hook_ctl_popup)(rt::Ctx*), (*hook_shop_popup)(rt::Ctx*), (*hook_ad_break)(rt::Ctx*), (*hook_ad_countdown)(rt::Ctx*), (*hook_popup_buttons)(rt::Ctx*),
    (*hook_load)(rt::Ctx*), (*hook_menu_graphics)(rt::Ctx*),
    (*hook_hud_a)(rt::Ctx*), (*hook_hud_b)(rt::Ctx*), (*hook_minimap)(rt::Ctx*), (*hook_minimap_hit)(rt::Ctx*), (*hook_vehicle)(rt::Ctx*),
    (*hook_row_width)(rt::Ctx*), (*hook_row_begin)(rt::Ctx*), (*hook_menu_draw)(rt::Ctx*), (*hook_touch_limit)(rt::Ctx*), (*hook_pause_flat)(rt::Ctx*), (*hook_pause_tilted)(rt::Ctx*),
    (*hook_list_row_a)(rt::Ctx*), (*hook_list_row_b)(rt::Ctx*), (*hook_list_end)(rt::Ctx*), (*hook_map_icons)(rt::Ctx*), (*hook_map_icon_tap)(rt::Ctx*);
extern bool (*hook_scene_scale)(rt::Ctx*), (*hook_scene_base)(rt::Ctx*), (*hook_swap_extent)(rt::Ctx*);
extern bool (*hook_view_foot)(rt::Ctx*), (*hook_view_seat)(rt::Ctx*), (*hook_view_vehicle)(rt::Ctx*);
extern bool (*hook_photo_begin)(rt::Ctx*), (*hook_photo_look)(rt::Ctx*), (*hook_photo_move)(rt::Ctx*),
    (*hook_photo_height)(rt::Ctx*), (*hook_photo_ui)(rt::Ctx*), (*hook_photo_help)(rt::Ctx*), (*hook_photo_capture_tap)(rt::Ctx*);
extern bool (*hook_photo_share_wait)(rt::Ctx*);
extern bool (*hook_terrain_updated)(rt::Ctx*);
extern bool (*hook_radio_mode)(rt::Ctx*), (*hook_radio_select)(rt::Ctx*), (*hook_radio_pcm)(rt::Ctx*);

namespace host {
namespace {

using namespace rt::android;

Config g_cfg;
SDL_Window* g_win = nullptr;
bool g_playing = false;    // la entrada la pone un guion
bool g_captured = false;   // ratón capturado: mueve la cámara
std::string g_out;

bool photo_mode();
std::pair<float, float> photo_extent() {
    const auto width = rt::ld<uint32_t, rt::M_RELAXED>(rt::g_base + g::kSwapchainExtent);
    const auto height = rt::ld<uint32_t, rt::M_RELAXED>(rt::g_base + g::kSwapchainExtent + sizeof(width));
    if (width && height) return {(float)width, (float)height};
    return {(float)device().width, (float)device().height};
}

// ---------------------------------------------------------------- toques -> onTouchEventNative
struct Finger { int id; float x, y; };          // píxeles del juego
std::vector<Finger> g_fingers;                  // los que están abajo, en el orden de Android
int64_t g_down_ms = 0;
enum { ACT_DOWN = 0, ACT_UP = 1, ACT_MOVE = 2, ACT_POINTER_DOWN = 5, ACT_POINTER_UP = 6 };
struct KeyState { int code = 0, action = 0; } g_key;
struct { std::mutex mu; float x = 0, y = 0; bool active = false; } g_hover;   // puntero sobre un menú

void send_motion(int action) {
    static const uint64_t ev = java_object("android/view/MotionEvent");
    uint64_t f = activity_native("onTouchEventNative");
    if (!f) return;
    const Activity& a = activity();
    rt::Ctx* c = rt::thread_ctx();
    // boolean onTouchEventNative(long handle, MotionEvent, int pointerCount, int historySize, int deviceId,
    //   int source, | int action, long eventTime, long downTime, int flags, int metaState, int actionButton,
    //   int buttonState, int classification, int edgeFlags, float precisionX, float precisionY)
    const int64_t now = (int64_t)SDL_GetTicks();
    if (action == ACT_DOWN) g_down_ms = now;
    const uint64_t stack[] = {(uint64_t)action, (uint64_t)now, (uint64_t)g_down_ms, 0, 0, 0, 0, 0, 0, 0};
    c->sp -= sizeof stack;
    std::memcpy(reinterpret_cast<void*>(c->sp), stack, sizeof stack);
    rt::set_scalar<float>(c->vr[0], 1.0f);
    rt::set_scalar<float>(c->vr[1], 1.0f);
    rt::call(c, f, a.env, a.object, a.handle, ev, g_fingers.size(), 0, 1 /* deviceId */, 0x1002 /* SOURCE_TOUCHSCREEN */);
    c->sp += sizeof stack;
}
// down: 1 abajo, 0 arriba, -1 mueve. Coordenadas 0..1.
void touch(int id, int down, float nx, float ny) {
    const auto [width, height] = photo_mode() ? photo_extent() : std::pair((float)device().width, (float)device().height);
    float x = std::clamp(nx, 0.0f, 1.0f) * (width - 1), y = std::clamp(ny, 0.0f, 1.0f) * (height - 1);
    auto it = std::find_if(g_fingers.begin(), g_fingers.end(), [&](auto& f) { return f.id == id; });
    if (down == 1 && it == g_fingers.end()) {
        g_fingers.push_back({id, x, y});
        int i = (int)g_fingers.size() - 1;
        send_motion(i ? ACT_POINTER_DOWN | i << 8 : ACT_DOWN);
    } else if (it != g_fingers.end()) {
        it->x = x, it->y = y;
        if (down == 0) {
            int i = (int)(it - g_fingers.begin());
            send_motion(g_fingers.size() > 1 ? ACT_POINTER_UP | i << 8 : ACT_UP);
            g_fingers.erase(it);
        } else send_motion(ACT_MOVE);
    } else if (down == -1 && id == 0) {   // el ratón pasa por encima sin pulsar
        std::lock_guard<std::mutex> l(g_hover.mu);
        g_hover.x = x, g_hover.y = y, g_hover.active = true;
    }
}
void cancel_foot_shot();
void back() {
    cancel_foot_shot();
    static const uint64_t ev = java_object("android/view/KeyEvent");
    const Activity& a = activity();
    for (int action = 0; action < 2; action++) {
        g_key = {4 /* KEYCODE_BACK */, action};
        if (uint64_t f = activity_native(action ? "onKeyUpNative" : "onKeyDownNative")) rt::call(rt::thread_ctx(), f, a.env, a.object, a.handle, ev);
    }
}
void motion_methods() {
    auto finger = [](int64_t i) { return i >= 0 && i < (int64_t)g_fingers.size() ? g_fingers[(size_t)i] : Finger{0, 0, 0}; };
    auto num = [](double v) { return JavaResult{v, ""}; };
    set_java_method("getPointerId (I)I", [=](auto& a) { return num(finger(a[0].i).id); });
    set_java_method("getToolType (I)I", [=](auto&) { return num(1 /* TOOL_TYPE_FINGER */); });
    set_java_method("getRawX (I)F", [=](auto& a) { return num(finger(a[0].i).x); });
    set_java_method("getRawY (I)F", [=](auto& a) { return num(finger(a[0].i).y); });
    set_java_method("getAxisValue (II)F", [=](auto& a) { return num(a[0].i == 0 ? finger(a[1].i).x : a[0].i == 1 ? finger(a[1].i).y : 0); });
    set_java_method("getKeyCode ()I", [=](auto&) { return num(g_key.code); });
    set_java_method("getAction ()I", [=](auto&) { return num(g_key.action); });
    set_java_method("getSource ()I", [=](auto&) { return num(0x101 /* SOURCE_KEYBOARD */); });
}

// ---------------------------------------------------------------- texto: el teclado del juego
// Las mismas reglas que PaybackActivity (appendKeyboardText, keyboardTakes, dispatchKeyEvent).
struct Keyboard {
    std::mutex mu;   // lo tocan el hilo del juego (JNI) y el principal
    bool visible = false, send = false, capitals = false;
    size_t max = 255;
    std::u32string text, allowed;
} g_kb;
std::u32string from_utf8(const std::string& s) {
    std::u32string o;
    const char* p = s.c_str();
    while (Uint32 c = SDL_StepUTF8(&p, nullptr)) o += (char32_t)c;
    return o;
}
std::string to_utf8(const std::u32string& s) {
    std::string o;
    for (char32_t c : s) { char b[4]; o.append(b, (size_t)(SDL_UCS4ToUTF8(c, b) - b)); }
    return o;
}
void kb_append(const std::string& utf8) {   // con g_kb.mu
    for (char32_t c : from_utf8(utf8)) {
        if (g_kb.text.size() >= g_kb.max) break;
        if (g_kb.capitals && ((c >= U'a' && c <= U'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7))) c -= 0x20;
        if (c >= U' ' && (g_kb.allowed.empty() || g_kb.allowed.find(c) != std::u32string::npos)) g_kb.text += c;
    }
}
void keyboard_methods() {
    auto show = [](bool number, const std::string& allowed, int64_t max, bool capitals) {
        std::lock_guard<std::mutex> l(g_kb.mu);
        g_kb.allowed = from_utf8(allowed);
        g_kb.max = max > 0 && max < 255 ? (size_t)max : 255;
        g_kb.capitals = capitals;
        g_kb.visible = true;
        log("teclado de texto: permitido \"" + allowed + "\", máximo " + std::to_string(g_kb.max) + (number ? ", numérico" : "") + (capitals ? ", mayúsculas" : ""));
        return JavaResult{};
    };
    set_java_method("HW_ShowKeyboard ()V", [=](auto&) { return show(false, "", 0, false); });
    set_java_method("HW_ShowKeyboardEx (ZLjava/lang/String;IZ)V", [=](auto& a) { return show(a[0].i & 1, a[1].s, (int32_t)a[2].i, a[3].i & 1); });
    set_java_method("HW_HideKeyboard ()V", [](auto&) { std::lock_guard<std::mutex> l(g_kb.mu); g_kb.visible = false; return JavaResult{}; });
    set_java_method("HW_IsKeyboardVisible ()Z", [](auto&) { std::lock_guard<std::mutex> l(g_kb.mu); return JavaResult{(double)g_kb.visible, ""}; });
    set_java_method("HW_ClearKeyboardText ()V", [](auto&) { std::lock_guard<std::mutex> l(g_kb.mu); g_kb.text.clear(); return JavaResult{}; });
    set_java_method("HW_SetKeyboardText (Ljava/lang/String;)V", [](auto& a) { std::lock_guard<std::mutex> l(g_kb.mu); g_kb.text = from_utf8(a[0].s); return JavaResult{}; });
    set_java_method("HW_ReadKeyboardText ()Ljava/lang/String;", [](auto&) { std::lock_guard<std::mutex> l(g_kb.mu); return JavaResult{0, to_utf8(g_kb.text)}; });
    set_java_method("HW_GetSendKeyboardText ()Z", [](auto&) { std::lock_guard<std::mutex> l(g_kb.mu); bool s = g_kb.send; g_kb.send = false; return JavaResult{(double)s, ""}; });
}

// ---------------------------------------------------------------- eventos (reales, grabados o de guion)
struct Ev {
    enum Type { TOUCH, KEY, BACK, TEXT, AXIS, PAD, MOUSE } type;
    int id = 0, down = 0;       // TOUCH: dedo y 1/0/-1;  KEY, PAD: 1/0;  KEY: id, la tecla según la distribución (SDL_Keycode)
    float x = 0, y = 0;         // TOUCH: 0..1;  AXIS: x = valor -1..1;  MOUSE: desplazamiento
    std::string name;           // tecla, botón o eje (nombres de SDL; ratón: ver config.cpp); TEXT: el texto
};
bool kb_visible() { std::lock_guard<std::mutex> l(g_kb.mu); return g_kb.visible; }
void action_event(const Ev& e);
bool tap_to_continue(const Ev& e);
bool map_button(float x, float y);
bool binding_prompt_touch(int down, float x, float y);
bool photo_touch_allowed(int down);

bool f7_event(const Ev& e);
void apply(const Ev& e) {
    if (!activity().handle || f7_event(e)) return;
    switch (e.type) {
        case Ev::TOUCH:
            if (photo_mode() && !photo_touch_allowed(e.down)) break;
            if (binding_prompt_touch(e.down, e.x, e.y)) break;
            if (e.id == 0 && e.down == 1 && map_button(e.x, e.y)) break;
            touch(e.id, e.down, e.x, e.y);
            break;
        case Ev::BACK:
            if (photo_mode()) {
                action_event({Ev::KEY, 0, 1, 0, 0, "Escape"});
                action_event({Ev::KEY, 0, 0, 0, 0, "Escape"});
            } else back();
            break;
        case Ev::TEXT: { std::lock_guard<std::mutex> l(g_kb.mu); kb_append(e.name); break; }
        case Ev::KEY:
            if (e.down && kb_visible()) {
                std::lock_guard<std::mutex> l(g_kb.mu);
                if (e.name == "Return" || e.name == "Keypad Enter") g_kb.send = true, g_kb.visible = false;
                else if (e.name == "Escape") g_kb.visible = false;
                else if (e.name == "Backspace" && !g_kb.text.empty()) g_kb.text.pop_back();
                break;
            }
            if (!tap_to_continue(e)) action_event(e);
            break;
        case Ev::PAD: if (!tap_to_continue(e)) action_event(e); break;
        default: action_event(e);
    }
}

// ---------------------------------------------------------------- controles de la partida
// Las direcciones, los offsets de campos y las constantes del juego (g::) salen de targets/<versión>.toml: target.hpp.
template <class T> T rd(uint64_t off) { return rt::ld<T>(rt::g_base + off); }
template <class T> void wr(uint64_t off, T v) { rt::st<T>(rt::g_base + off, v); }

enum Mode { NONE, FOOT, STICK, FLY, DRIVE };
const char* const kModeName[] = {"sin control", "a pie", "vehículo con stick", "aeronave", "vehículo"};
uint64_t player_object() {
    int pl = rd<int32_t>(g::kPlayer);
    if (pl < 0 || pl > 15) return 0;
    int obj = rd<int16_t>(g::kPlayers + g::pStride * (uint64_t)pl + g::pObject);
    return obj < 0 ? 0 : rd<uint64_t>(g::kObjects + 8 * (uint64_t)obj);
}
// Un aviso del juego con botones (los atiende popup_buttons). La tienda de monedas se abre por encima.
bool popup_open() { return rt::g_base && rd<uint8_t>(g::kPausePopup) && !rd<uint8_t>(g::kCoinShop); }
bool g_popup_cancel = false;   // con g_in_mu: Escape o B con uno abierto
// El panel "How to play" del principio de un evento: sin menú ni control ni pausa, se cierra con un toque en cualquier
// sitio. Enter y la A del mando dan ese toque (en el centro); el de soltar, al soltar la misma tecla.
bool tap_to_continue(const Ev& e) {
    static std::string held;   // la tecla que dio el toque, mientras sigue abajo
    const std::string name = (e.type == Ev::KEY ? "K:" : "P:") + e.name;
    if (!e.down) {
        if (name != held) return false;
        held.clear(), touch(0, 0, 0.5f, 0.5f);
        return true;
    }
    if (name != "K:Return" && name != "K:Keypad Enter" && name != "P:a") return false;
    if (!rt::g_base || photo_mode() || rd<uint8_t>(g::kMenu) || rd<uint8_t>(g::kRunning) || rd<int32_t>(g::kPaused) > 0 || popup_open()) return false;
    held = name, touch(0, 1, 0.5f, 0.5f);
    log("toque para seguir con " + e.name);
    return true;
}
bool photo_mode() { return rt::g_base && rt::ld<uint8_t, rt::M_RELAXED>(rt::g_base + g::kPhotoActive); }
bool no_control() { return !rd<uint8_t>(g::kRunning) || rd<uint8_t>(g::kMenu) || rd<int32_t>(g::kPaused) > 0 || rd<int32_t>(g::kCine) > 0 || photo_mode(); }

std::atomic<radio::Fill> g_radio_fill{nullptr};
std::atomic<bool> g_radio_focused{true};

bool is_radio_music(uint32_t kind) { return (kind >= 4 && kind <= 8) || kind == 16; }

bool radio_mode(rt::Ctx* c) {
    // En Continuo también se consulta si el vehículo tiene radio. Apagado sigue siendo 0.
    if (g_radio_fill.load() && c->x[8] == 2) c->x[8] = 1;
    return false;
}

bool radio_select(rt::Ctx* c) {
    // El juego sigue calculando si corresponde escuchar radio. El módulo lleva su propia selección.
    if (g_radio_fill.load()) c->x[8] = 0;
    return false;
}

bool radio_pcm(rt::Ctx* c) {
    auto fill = g_radio_fill.load();
    if (!fill || !is_radio_music(static_cast<uint32_t>(c->x[8]))) return false;
    auto* pcm = reinterpret_cast<int16_t*>(rt::ld<uint64_t>(c->x[25] + g::radioPcmBuffer));
    const std::span samples(pcm, static_cast<uint32_t>(c->x[19]) * 2u);
    if (radio::vehicle_radio_active()) fill(samples);
    else std::ranges::fill(samples, 0);
    return false;
}
// Paneles encima de la pausa (sus iconos de arriba a la izquierda): la lista (AIR DROP, BUY AMMO), el chat, la tienda de monedas y
// otro aviso. Mientras hay uno, las flechas, Enter, Escape, el mando y la rueda son suyos y no del menú de debajo. El chat se
// queda marcado al cerrar la pausa: solo cuenta con un menú abierto.
bool list_open() { return rt::g_base && rd<uint8_t>(g::kMenu) && rd<uint8_t>(g::kListOpen) == 1; }
bool pause_panel() {
    return list_open() || (rt::g_base && rd<uint8_t>(g::kMenu) && (rd<uint8_t>(g::kChatOpen) || rd<uint8_t>(g::kCoinShop) || rd<uint8_t>(g::kPausePopup)));
}
std::atomic<bool> g_close_panel{false};   // Escape o B con uno de ellos: lo cierra el hilo del juego (fnClosePanels)
// Panel de colocación del AIR DROP (en la partida, tras elegir el vehículo): sus botones se pulsan con teclas fijas, como los menús.
std::atomic<Uint64> g_drop_seen{0};       // la última vez que el juego preguntó por su botón CANCEL, que siempre está activo
bool drop_panel() { return SDL_GetTicks() - g_drop_seen < 250 && !rd<uint8_t>(g::kMenu); }
const char* drop_button(const std::string& k) {   // "K:E", "P:b"...: qué botón pulsa, o nullptr
    for (const char* ok : {"K:E", "K:Return", "K:Keypad Enter", "K:Mouse Left", "P:a"}) if (k == ok) return "drop_ok";
    for (const char* no : {"K:Escape", "K:Mouse Right", "P:b"}) if (k == no) return "drop_no";
    return nullptr;
}
// Solo desde el hilo del juego (los enganches): mientras carga, oType es un número de tipo y no un puntero.
bool g_preview = false;   // dibujando el HUD detrás de Opciones > Controles (hilo del juego)
Mode game_mode() {
    if (no_control() && !g_preview) return NONE;
    uint64_t o = player_object(), type = o ? rt::ld<uint64_t>(o + g::oType) : 0;
    if (!type) return NONE;
    if (rt::ld<uint8_t>(type + g::tKind) == g::kPerson) return FOOT;
    uint8_t cls = rt::ld<uint8_t>(type + g::tClass);
    if (cls == g::kClassStick || type == rd<uint64_t>(g::kTypes) + g::kTypeStick) return STICK;
    return cls == g::kClassFlyA || cls == g::kClassFlyB ? FLY : DRIVE;
}
std::atomic<Mode> g_mode{NONE};   // el del último frame (ctl_begin)
Mode last_mode() { return no_control() ? NONE : g_mode.load(); }   // para el hilo principal: no toca los objetos
ControlContext game_context(Mode mode, uint64_t object) {
    if (mode == FOOT) {
        const uint64_t vehicle = rt::ld<uint64_t>(object + g::oVehicle);
        if (!vehicle) return ControlContext::foot;
        const uint64_t type = rt::ld<uint64_t>(vehicle + g::oType);
        const uint8_t cls = type ? rt::ld<uint8_t>(type + g::tClass) : 0;
        return cls == g::kClassFlyA || cls == g::kClassFlyB ? ControlContext::air : ControlContext::ground;
    }
    return mode == FLY ? ControlContext::air : ControlContext::ground;
}

// Lo pulsado: lo escribe el hilo principal (SDL) y lo lee el del juego (los enganches).
rt::WatchedMutex g_in_mu{"g_in_mu"};
ControlContext g_context = ControlContext::foot;   // último contexto activo de partida
std::map<std::string, float> g_src;        // "K:W" y "P:a" = 0/1; "leftx" = -1..1
std::set<std::string> g_wait_release;      // entradas retenidas al cambiar de contexto
std::map<std::string, Uint64> g_press;     // acciones recién pulsadas, hasta que el juego las atienda o caduquen
uint64_t g_claxon_vehicle = 0;             // vehículo del último ctl_begin, para descartar pulsaciones al cambiar de vehículo
float g_mouse_x = 0, g_mouse_y = 0;        // movimiento del ratón sin gastar
int g_weapon_steps = 0;                    // cambios de arma sin gastar; negativos, hacia atrás
unsigned g_view_steps = 0;
Uint64 g_view_until = 0;
bool g_input_focused = true;               // con g_in_mu; sirve también para el foco simulado de los guiones
struct {
    uint64_t object = 0;
    int32_t weapon = -1;
    unsigned pending = 0;
    bool blocked = false;   // la pulsación cancelada se descarta hasta que vuelva a subir
    int aim_ticks = 0;
    bool cancelled = false; // también puede cancelarse entre ctl_look y ctl_end
    std::map<std::string, char> held_axes;
} g_release;
int g_trade_scroll = 0;                    // pasos de rueda en el panel de munición
std::atomic<bool> g_trade{false};          // ese panel está abierto: el ratón es el puntero
std::atomic<int> g_list_wheel{0};          // pasos de rueda sobre la lista abierta, sin gastar; positivo, hacia abajo
// La lista abierta, vista en el último frame (hilo del juego): primera fila visible, su rectángulo y la separación entre filas.
struct ListView { int first = -1; float x0 = 0, y0 = 0, x1 = 0, y1 = 0, next = 0, bottom = 0; };
struct { int sel = -1; size_t frame = 0; ListView now; SDL_FRect area{}; } g_list;   // con g_in_mu; area: lo que se ve de la lista
// Solo mapa (hud.inc): lo decide el hilo del juego (menu_draw); el principal pide entrar o salir y el zoom.
std::atomic<bool> g_map{false}, g_map_req{false};
float g_map_zoom = 0;                      // con g_in_mu: zoom pedido y sin hacer, en logaritmo (más: más cerca)
SDL_FPoint g_map_anchor{-1, -1};           // con g_in_mu: punto fijo de ese zoom, en píxeles; -1: el centro
SDL_FRect g_map_button{};                  // con g_in_mu: el botón "Mapa" de la pausa, donde se dibujó en g_map_button_frame
size_t g_map_button_frame = 0;

bool half_axis(char end) { return end == '+' || end == '-'; }
float pad_value(float v, char end) {
    if (end == '-') v = -v;
    return v > 0.15f ? std::min(1.0f, half_axis(end) ? (v - 0.15f) / 0.8f : v) : 0.0f;
}
float value(ControlContext context, const char* action) {   // con g_in_mu
    float v = 0;
    for (auto& k : g_cfg.bindings(context, true, action)) if (auto it = g_src.find("K:" + k); it != g_src.end()) v = std::max(v, it->second);
    for (auto& b : g_cfg.bindings(context, false, action)) {
        char last = b.empty() ? 0 : b.back();
        bool half = half_axis(last);
        auto it = g_src.find(half ? b.substr(0, b.size() - 1) : "P:" + b);
        if (!half && it == g_src.end()) it = g_src.find(b);   // gatillo
        if (it != g_src.end()) v = std::max(v, pad_value(it->second, last));
    }
    return v;
}
float value(const char* action) { return value(g_context, action); }
bool foot_fire_down() { return value(ControlContext::foot, "disparar") > 0.3f; }
bool ready_source(const std::string& source, float v) {
    if (auto it = g_wait_release.find(source); it != g_wait_release.end()) {
        if (std::fabs(v) > 0.15f) return false;
        g_wait_release.erase(it);
    }
    if (g_input_focused) return true;
    if (std::fabs(v) > 0.15f) g_wait_release.insert(source);
    return false;
}
void clear_context_input() {
    for (const auto& [source, v] : g_src)
        if (std::fabs(v) > 0.15f) g_wait_release.insert(source);
    g_src.clear();
    g_press.clear();
    g_weapon_steps = 0;
    g_view_steps = 0;
    g_mouse_x = g_mouse_y = 0;
    g_release = {};
}
void cancel_release(bool down) {
    g_release.pending = 0;
    g_release.blocked = down;
    g_release.aim_ticks = 0;
    g_release.cancelled = true;
}
void cancel_foot_shot() {
    std::lock_guard l(g_in_mu);
    if (g_release.object) cancel_release(foot_fire_down());
}
void input_source(const std::string& source, float v) {   // con g_in_mu
    if (auto it = g_release.held_axes.find(source); it != g_release.held_axes.end()) {
        if (pad_value(v, it->second) > 0.3f) return;
        g_release.held_axes.erase(it);
    }
    const bool claxon_up = g_claxon_vehicle && !no_control() && value("claxon") == 0;
    const bool track_release = g_release.object || g_release.blocked;
    const bool was_down = track_release && foot_fire_down();
    g_src[source] = v;
    if (claxon_up && value("claxon") != 0) g_press["claxon"] = SDL_GetTicks() + 250;
    if (track_release && !foot_fire_down()) {
        if (g_release.object && was_down && !g_release.blocked && !no_control()) ++g_release.pending;
        g_release.blocked = false;
    } else if (g_release.object && !was_down && no_control()) {
        cancel_release(true);
    }
}
bool pressed(const char* action) {   // con g_in_mu; la pulsación se gasta
    auto it = g_press.find(action);
    if (it == g_press.end()) return false;
    bool ok = SDL_GetTicks() < it->second;
    g_press.erase(it);
    return ok;
}
// Valor que devuelve una función del juego llamada en mitad de otra, sin tocar los registros de esta.
uint64_t ask(rt::Ctx* c, uint64_t fn, uint64_t arg, uint64_t arg2 = 0) {
    rt::Ctx saved = *c;
    rt::call(c, rt::g_base + fn, arg, arg2);
    uint64_t r = c->x[0];
    *c = saved;
    return r;
}
std::map<std::string, SDL_FRect> g_seen;   // dónde espera el juego el toque de cada botón (con g_in_mu), para los guiones
#include "hud.inc"

bool bound(ControlContext context, bool key, const char* action, const std::string& name) {   // con g_in_mu
    const auto& v = g_cfg.bindings(context, key, action);
    return std::find(v.begin(), v.end(), name) != v.end();
}
bool f7_bound(const std::string& key) {
    for (const auto& [name, keys] : g_cfg.controls[static_cast<int>(g_context)][0])
        if (std::find(keys.begin(), keys.end(), key) != keys.end()) return true;
    return false;
}
#include "f7.inc"
#include "f7_hooks.inc"

bool can_request_view() {
    return g_input_focused && !no_control() && !kb_visible() && !g_trade && !drop_panel();
}
void update_source(const std::string& source, float v) {   // con g_in_mu
    const bool view_down = value("perspectiva") > 0.5f;
    input_source(source, v);
    if (!view_down && value("perspectiva") > 0.5f && can_request_view()) {
        const Uint64 now = SDL_GetTicks();
        if (now >= g_view_until) g_view_steps = 0;
        ++g_view_steps;
        g_view_until = now + 250;
    }
}
// Solo mapa: todas las teclas y botones son del mapa. A es un dedo en el centro (mantenido, marca); la rueda y + - piden zoom.
constexpr int kPinchA = 10, kPinchB = 11, kTapFinger = 12;   // dedos propios: el ratón es el 0, los reales del 1 al 8, la rueda el 9
constexpr float kZoomStep = 0.2231f;                          // ln 1,25: un paso de rueda
void map_event(const Ev& e, bool key) {   // con g_in_mu
    const std::string& n = e.name;
    if (!key && n == "a") { touch(kTapFinger, e.down ? 1 : 0, 0.5f, 0.5f); return; }
    if (!e.down) return;
    if (n == (key ? "Escape" : "b") || bound(ControlContext::pause, key, "solo_mapa", n)) { g_map_req = true; return; }
    const int k = e.id;   // + y - según la distribución: en un teclado español, "+" está donde el "]" de uno US
    const int z = n == "Wheel Up" || (key && (k == SDLK_PLUS || k == SDLK_EQUALS || k == SDLK_KP_PLUS)) ? 1
                : n == "Wheel Down" || (key && (k == SDLK_MINUS || k == SDLK_KP_MINUS)) ? -1 : 0;
    if (!z) return;
    g_map_zoom += (float)z * kZoomStep, g_map_anchor = {-1, -1};
    if (n.rfind("Wheel ", 0) == 0) {   // hacia el puntero
        std::lock_guard<std::mutex> h(g_hover.mu);
        if (g_hover.active) g_map_anchor = {g_hover.x, g_hover.y};
    }
}
bool map_button(float x, float y) {   // clic en el botón "Mapa" de la pausa
    std::lock_guard l(g_in_mu);
    const SDL_FRect& r = g_map_button;
    x *= (float)device().width, y *= (float)device().height;
    if (g_map || vk_frames() - g_map_button_frame > 2 || x < r.x || y < r.y || x > r.x + r.w || y > r.y + r.h) return false;
    g_map_req = true;
    return true;
}

#include "photo_input.inc"

void action_event(const Ev& e) {
    std::unique_lock l(g_in_mu);
    sync_photo_mode();
    if (!g_photo.active && capture_event(e)) return;
    if (e.type != Ev::AXIS || std::fabs(e.x) > 0.5f) g_pad_last = e.type == Ev::PAD || e.type == Ev::AXIS;
    if (e.type == Ev::MOUSE) {
        if (g_input_focused && (!g_photo.active || !photo_value("foto_cursor")))
            g_mouse_x += e.x, g_mouse_y += e.y;
        return;
    }
    const bool key = e.type == Ev::KEY;
    const bool axis = e.type == Ev::AXIS;
    const std::string source = axis ? e.name : (key ? "K:" : "P:") + e.name;
    const float intensity = axis ? e.x : (float)e.down;
    if (!ready_source(source, intensity)) return;
    if (g_photo.active) { photo_source(source, intensity); return; }
    if (axis) { update_source(source, intensity); return; }
    if (const char* b = e.down && drop_panel() ? drop_button((key ? "K:" : "P:") + e.name) : nullptr) {   // ni dispara, ni pausa, ni sube
        g_press[b] = SDL_GetTicks() + 250;
        log(std::string("AIR DROP: ") + (std::strcmp(b, "drop_ok") ? "cancelar" : "pedir") + " con " + e.name);
        return;
    }
    update_source(source, intensity);
    if (g_map) { map_event(e, key); return; }
    if (!e.down) return;
    const bool wheel = key && e.name.rfind("Wheel ", 0) == 0, esc = e.name == (key ? "Escape" : "b");
    if (esc && popup_open()) { g_popup_cancel = true; return; }
    if (rd<uint8_t>(g::kMenu)) {   // en los menús, volver y la rueda no dependen de las teclas elegidas
        if (bound(ControlContext::pause, key, "solo_mapa", e.name)) { g_map_req = true; return; }   // menu_draw lo hace si se ve el mapa
        if (esc && pause_panel()) { g_close_panel = true; return; }   // primero el panel; la pausa, con la siguiente
        if (wheel && list_open()) { g_list_wheel += e.name == "Wheel Up" ? -1 : 1; return; }
        if (esc) { l.unlock(); back(); return; }
        if (wheel) { g_wheel += e.name == "Wheel Up" ? 1 : -1; return; }
    }
    if (g_trade && (esc || bound(g_context, key, "especial", e.name) || bound(g_context, key, "interactuar", e.name))) {
        g_press["cerrar_intercambio"] = SDL_GetTicks() + 250;
        return;
    }
    if (wheel && g_trade) { g_trade_scroll += e.name == "Wheel Up" ? -1 : 1; return; }
    if (bound(g_context, key, "pausa", e.name)) { g_view_steps = 0; l.unlock(); back(); return; }
    if (no_control()) return;
    for (const auto& [a, v] : g_cfg.controls[static_cast<int>(g_context)][key ? 0 : 1]) {
        if (std::find(v.begin(), v.end(), e.name) == v.end()) continue;
        if (a == "arma") g_weapon_steps++;
        else if (a == "arma_anterior") g_weapon_steps--;
        else if (a != "claxon" && a != "perspectiva") g_press[a] = SDL_GetTicks() + 250;
    }
}

// Cada rama lee el mismo ajuste que muestra Opciones > Cámara.
bool change_view(rt::Ctx* c, uint64_t setting) {
    std::lock_guard l(g_in_mu);
    const unsigned steps = std::exchange(g_view_steps, 0);
    if (!steps || SDL_GetTicks() >= g_view_until || !can_request_view()) return false;
    const Mode mode = game_mode();
    const bool foot = setting == g::kViewFoot;
    if (mode == NONE || (foot && mode != FOOT) || (ask(c, g::fnScoped, 0) & 0xff)) return false;
    const unsigned count = foot ? 2 : 3;
    wr<uint32_t>(setting, (rd<uint32_t>(setting) % count + steps % count) % count);
    return false;
}

// Los controles de este frame del juego.
struct Controls {
    Mode mode = NONE;
    float x = 0, y = 0, pedal = 0, up = 0;   // y: -1 adelante;  pedal: 1 acelera
    bool fire = false, aim = false;          // aim: además orienta al jugador hacia la cámara
    bool vehicle_fire = false;
    float yaw = 0, pitch = 0;                // giro de la cámara, en 1/16 de grado
    bool foot_release = false, released = false;
} g_c;
constexpr int kNoFinger = g::kFingers - 1;   // el último hueco de los dedos del juego: los toques reales no llegan ahí

float ask_f(rt::Ctx* c, uint64_t fn) {
    rt::Ctx saved = *c;
    rt::call(c, rt::g_base + fn);
    float r = rt::lane<float>(c->vr[0], 0);
    *c = saved;
    return r;
}
bool foot_release_weapon(int32_t w) {
    return w == g::kReleaseA || w == g::kReleaseB || w == g::kReleaseC;
}
bool vehicle_release_weapon(uint64_t o) {
    return rt::ld<uint64_t>(o + g::oType) == rd<uint64_t>(g::kTypes) + g::kTypeStick
        || rt::ld<int32_t>(o + g::oWeapon) == g::kReleaseC;
}

// Al cargar una partida, el terreno cercano se genera sin carreteras y por eso sin los árboles de sus bordes; cada
// bloque hereda esos datos del que lo contiene, así que el juego no lo corrige hasta la siguiente pausa.
// Se rehacen de mayor a menor (niveles 4 a 0): con una marca de más, TERRAIN_UpdateNode pide el bloque otra vez.
int g_redo_level = -1;
Uint64 g_redo_started = 0, g_redo_elapsed = 0;
bool g_redo_marked = false;
bool load(rt::Ctx*) {
    g_redo_level = 4;
    g_redo_started = g_redo_elapsed = 0;
    g_redo_marked = false;
    return false;
}
void pause_terrain_recovery() {
    if (g_redo_started) g_redo_elapsed += SDL_GetTicks() - std::exchange(g_redo_started, 0);
}
int redo_blocks(uint64_t node, int level, bool mark) {   // devuelve los que aún no se han rehecho
    const uint32_t kRedo = 16;   // garantias.terreno
    int n = 0;
    for (; node; node = rt::ld<uint64_t>(node + g::nChild + 24)) {
        const uint64_t block = rt::ld<uint64_t>(node + g::nBlock);
        if (block && rt::ld<int32_t>(block + g::bLevel) == level) {
            const uint32_t flags = rt::ld<uint32_t>(block + g::bFlags);
            if (mark) rt::st<uint32_t>(block + g::bFlags, flags | kRedo);
            n += mark || (flags & kRedo);
        }
        for (int i = 0; i < 3; i++) n += redo_blocks(rt::ld<uint64_t>(node + g::nChild + 8 * i), level, mark);
    }
    return n;
}
bool terrain_updated(rt::Ctx* c) {
    if (g_redo_level < 0) return false;
    if (no_control()) {
        pause_terrain_recovery();
        return false;
    }
    const Uint64 now = SDL_GetTicks();
    if (!g_redo_started) g_redo_started = now;
    const double elapsed = (g_redo_elapsed + now - g_redo_started) / 1000.0;
    constexpr int kTerrainTimeoutSeconds = 20;
    if (elapsed >= kTerrainTimeoutSeconds) {
        std::fprintf(stderr, "[terreno] aviso: espera agotada tras %d s (nivel %d%s)\n",
                     kTerrainTimeoutSeconds, g_redo_level, g_redo_marked ? "" : ", sin marcar");
        g_redo_level = -1;
        g_redo_started = 0;
        return false;
    }
    if (!(ask(c, g::fnTerrainReady, 0) & 0xff)) return false;
    const uint64_t root = rt::g_base + g::kTerrain;
    if (!g_redo_marked) {
        if (!redo_blocks(root, g_redo_level, true)) return false;
        g_redo_marked = true;
        std::fprintf(stderr, "[terreno] carga inicial lista a los %.3f s; regenerando\n", elapsed);
    } else if (!redo_blocks(root, g_redo_level, false)) {
        if (--g_redo_level >= 0) redo_blocks(root, g_redo_level, true);
        else {
            std::fprintf(stderr, "[terreno] regeneración lista a los %.3f s\n", elapsed);
            g_redo_started = 0;
        }
    }
    return false;
}

// FUN_0034b91c, entrada: se toma una foto de lo pulsado para todo el frame.
bool ctl_begin(rt::Ctx* c) {
    photo_complete(c);
    static Uint64 last = SDL_GetTicksNS();
    const float dt = std::min(0.05f, (float)(SDL_GetTicksNS() - last) / 1e9f);
    last = SDL_GetTicksNS();
    std::lock_guard l(g_in_mu);
    sync_photo_mode();
    Controls n;
    g_mode = n.mode = game_mode();
    const uint64_t o = n.mode != NONE ? player_object() : 0;
    f7_begin(c,n.mode,o);
    const auto context = o ? game_context(n.mode, o) : g_context;
    const bool changed_context = context != g_context;
    if (changed_context) {
        clear_context_input();
        g_context = context;
    }
    static Uint64 radio_down = 0;
    if (changed_context) radio_down = 0;
    const auto source = g_cfg.radio.source;
    if (source == radio::Source::game || g_preview || n.mode == NONE || !radio::vehicle_radio_active()) radio_down = 0;
    else if (source == radio::Source::stations) {
        radio_down = 0;
        if (pressed("radio")) radio::control(radio::Command::next);
    } else if (value("radio") != 0) {
        if (!radio_down) radio_down = SDL_GetTicks();
    } else if (radio_down) {
        const Uint64 held = SDL_GetTicks() - std::exchange(radio_down, 0);
        radio::control(held >= 1100 ? radio::Command::toggle : held >= 350 ? radio::Command::previous : radio::Command::next);
    }
    if (n.mode == NONE) g_view_steps = 0;
    const bool foot = n.mode == FOOT;
    const int32_t weapon = foot ? rt::ld<int32_t>(o + g::oWeapon) : -1;
    n.foot_release = foot && foot_release_weapon(weapon) && !rt::ld<uint64_t>(o + g::oVehicle);
    const uint64_t release_object = n.foot_release ? o : 0;
    if (g_release.object != release_object || (release_object && g_release.weapon != weapon)) {
        cancel_release(foot_fire_down());
        g_release.object = release_object;
        g_release.weapon = weapon;
    }
    const uint64_t vehicle = n.mode != FOOT ? o : 0;
    if (vehicle != g_claxon_vehicle) g_press.erase("claxon");
    g_claxon_vehicle = vehicle;
    if (n.mode != NONE) {
        n.x = value("derecha") - value("izquierda");
        n.y = value("atras") - value("adelante");
        const float gas = value("acelerar") - value("frenar");
        n.pedal = gas != 0 ? gas : -n.y;
        if (n.mode == STICK && n.y == 0) n.y = -gas;
        n.up = value("subir") - value("bajar");
        n.fire = value("disparar") > 0.3f && !g_release.blocked;
        const float s = g_cfg.mouse_speed, k = 2400 * dt * f7::sticks[f7s.ui.value(f7::sensitivity)];   // 1/16 de grado por punto del ratón; 150 grados/s
        // El juego resta este giro: en sus unidades, positivo es a la izquierda y hacia arriba.
        n.yaw = -(g_mouse_x * s + (value("camara_derecha") - value("camara_izquierda")) * k);
        n.pitch = -(g_mouse_y * s * (g_cfg.mouse_invert ? -1 : 1) + (value("camara_abajo") - value("camara_arriba")) * k * (f7s.ui.value(f7::invert) ? -1 : 1));
        const uint64_t type = rt::ld<uint64_t>(o + g::oType);
        bool aim = value("apuntar") > 0.3f;
        // A pie no se dispara con las manos ocupadas (FUN_0038a2b8); en vehículo se apunta si se puede sacar el arma.
        const bool busy = foot && rt::ld<uint8_t>(o + g::oBusy);
        if (n.foot_release && (busy || g_weapon_steps)) {
            cancel_release(foot_fire_down());
            n.fire = false;
        }
        if (busy) n.fire = aim = false;
        if (n.fire || aim) {
            n.vehicle_fire = !foot && (ask(c, g::fnCanShoot, type) & 0xff);
            n.aim = foot || n.mode == STICK || n.vehicle_fire;
        }
        wr<int32_t>(g::kScheme, 2);   // los otros esquemas reparten distinto los toques; aquí solo estorban
    }
    g_mouse_x = g_mouse_y = 0;
    g_c = n;
    const bool walk = (n.mode == FOOT || n.mode == STICK || n.mode == FLY) && (n.x != 0 || n.y != 0);
    wr<int32_t>(g::kMoveFinger, walk ? kNoFinger : -1);
    return false;
}
// Justo antes de aplicar la cámara: lo que en el móvil indican los dedos.
bool ctl_look(rt::Ctx* c) {
    static Uint64 moved = 0;
    if (g_c.mode == NONE) return false;
    if (g_c.foot_release) {
        std::lock_guard l(g_in_mu);
        const uint64_t o = player_object();
        const bool active = o && !no_control() && o == g_release.object
            && rt::ld<int32_t>(o + g::oWeapon) == g_release.weapon
            && !rt::ld<uint64_t>(o + g::oVehicle) && !rt::ld<uint8_t>(o + g::oBusy);
        if (!active || g_weapon_steps) cancel_release(foot_fire_down());
        const bool shot_aim = active && ((!g_release.blocked && foot_fire_down()) || g_release.pending);
        g_c.aim = active && (shot_aim || value("apuntar") > 0.3f);
        // Un toque inmediato también necesita tiempo de juego para levantar el arma.
        // Con un solo frame de mira, el juego puede descartar la orden aunque el arma esté cargada.
        constexpr int aim_delay = 22;   // kTicks va en 1/120 s
        const int ticks = std::max(0, rd<int32_t>(g::kTicks));
        if (shot_aim && ticks && g_release.aim_ticks >= aim_delay && g_release.pending
            && rt::ld<int16_t>(o + g::oWeaponDelay) >= 0) {
            --g_release.pending;
            g_release.cancelled = false;
            g_c.released = true;
            c->x[g::kControlButtonsReg] |= 0x2000;
            c->x[g::kTouchIdleReg] = 0;
            rt::st<uint32_t>(c->sp + g::kTouchReleaseSlot, 1);
        }
        g_release.aim_ticks = shot_aim && !g_c.released ? std::min(aim_delay, g_release.aim_ticks + ticks) : 0;
    }
    if (g_c.mode == DRIVE) {
        std::lock_guard lock(g_in_mu);
        if (f7s.center && !g_c.aim) {
            f7s.center = false;
            f7s.center_until = SDL_GetTicks() + 1200;
            moved = 0;
            wr<uint8_t>(g::kLooking, 0);
            wr<uint8_t>(g::kRecenter, 1);
        } else if (f7s.ui.value(f7::keep_angle) && SDL_GetTicks() >= f7s.center_until) {
            moved = SDL_GetTicks();
        }
    }
    if (g_c.yaw != 0 || g_c.pitch != 0) moved = SDL_GetTicks();
    if (g_c.aim && !g_c.released) wr<int32_t>(g::kFireFinger, kNoFinger);
    // El esquema del port necesita kFiring durante la mira. ctl_end lo borra antes de emitir el disparo.
    if (g_c.aim || g_c.released) wr<uint8_t>(g::kFiring, 1);
    if (g_c.aim || g_c.released || (moved && SDL_GetTicks() - moved < 1500))
        wr<uint8_t>(g::kLooking, 1), wr<uint8_t>(g::kRecenter, 0);
    return false;
}
// s8 y s9: giro de la cámara en este frame. Con mira telescópica el juego lo reduce (FUN_0048523c).
bool ctl_camera(rt::Ctx* c) {
    if (g_c.yaw == 0 && g_c.pitch == 0) return false;
    const float zoom = ask(c, g::fnScoped, 0) & 0xff ? ask_f(c, g::fnZoom) : 1;
    rt::set_scalar<float>(c->vr[8], rt::lane<float>(c->vr[8], 0) + g_c.yaw * zoom);
    rt::set_scalar<float>(c->vr[9], rt::lane<float>(c->vr[9], 0) + g_c.pitch * zoom);
    return false;
}
// Movimiento a pie (y stick): se salta la lectura del dedo y se entra con el desplazamiento ya en los registros
// que espera el juego: w13 - w11 = x, w10 - w12 = y, en píxeles (satura a 50), con x8 = tipo del jugador.
bool ctl_walk(rt::Ctx* c) {
    static int32_t dy;
    if (rd<int32_t>(g::kMoveFinger) != kNoFinger || !c->x[13]) return false;
    const float px = g_c.mode == FLY ? 60 * device().density() : 50;
    dy = (int32_t)(g_c.y * px);
    c->x[8] = rt::ld<uint64_t>(c->x[13] + g::oType);
    c->x[9] = rt::ld<uint8_t>(c->x[8] + g::tKind);
    c->x[13] = (uint32_t)(int32_t)(g_c.x * px);
    c->x[16] = (uint64_t)&dy;
    c->x[10] = c->x[11] = c->x[12] = 0;
    return true;
}
// Menús. Las teclas son fijas: cambiar las de la partida no puede dejar los menús sin manejar.
struct MenuKey { std::vector<std::string> src; uint32_t bit; uint64_t flag; Uint64 next = 0; int fired = 0; };
// Con g_in_mu. sides: izquierda y derecha mueven lo del menú; si no, salen como kLeft y kRight. opened: recién abierto, aunque
// viniera otro menú justo antes.
constexpr uint32_t kLeft = 0x2, kRight = 0x20;   // solo del port: nunca llegan al juego
uint32_t menu_buttons(bool sides = true, bool opened = false) {
    static MenuKey keys[] = {
        {{"K:Up", "K:W", "P:dpup", "lefty-"}, 0x1, 0},
        {{"K:Down", "K:S", "P:dpdown", "lefty+"}, 0x10, 0},
        {{"K:Left", "K:A", "P:dpleft", "leftx-"}, kLeft, g::kMenuLeft},
        {{"K:Right", "K:D", "P:dpright", "leftx+"}, kRight, g::kMenuRight},
        {{"K:Return", "K:Keypad Enter", "K:Space", "P:a"}, 0x2000, 0},
    };
    static size_t last = 0;
    const Uint64 now = SDL_GetTicks();
    const bool fresh = opened || vk_frames() - last > 3;   // menú recién abierto: lo que ya venía pulsado no cuenta
    last = vk_frames();
    uint32_t b = 0;
    for (MenuKey& k : keys) {
        bool down = false;
        for (auto& s : k.src) {
            const char e = s.back();
            const bool axis = s[1] != ':';
            auto it = g_src.find(axis ? s.substr(0, s.size() - 1) : s);
            if (it != g_src.end()) down |= !axis ? it->second > 0 : (e == '-' ? -it->second : it->second) > 0.6f;
        }
        if (!down) { k.next = 0, k.fired = 0; continue; }
        if (fresh) k.next = UINT64_MAX;
        if (now < k.next) continue;
        k.next = k.bit == 0x2000 ? UINT64_MAX : now + (k.fired++ ? 110 : 400);   // aceptar no se repite
        if (k.flag && sides) wr<uint8_t>(k.flag, 1);
        else b |= k.bit;
        std::lock_guard<std::mutex> l(g_hover.mu);
        g_hover.active = false;
    }
    return b;
}
// FUN_004057b4(x0, y0, x1, y1, opción, casilla): el juego registra aquí el sitio de cada opción que dibuja.
bool menu_item(rt::Ctx* c) {
    const int32_t x0 = (int32_t)c->x[0], y0 = (int32_t)c->x[1], x1 = (int32_t)c->x[2], y1 = (int32_t)c->x[3], item = (int32_t)c->x[4], sub = (int32_t)c->x[5];
    bool hot = item == rd<int32_t>(g::kMenuItem) && (sub <= 0 || sub == rd<int32_t>(g::kMenuSub));
    std::unique_lock<std::mutex> l(g_hover.mu);
    if (g_hover.active) {
        float p[2] = {g_hover.x, g_hover.y};
        if (rd<uint8_t>(g::kMenu)) {   // el menú se dibuja inclinado (FUN_002114dc hace lo mismo con los toques)
            rt::Ctx saved = *c;
            rt::set_scalar<float>(c->vr[0], p[0]), rt::set_scalar<float>(c->vr[1], p[1]);
            rt::call(c, rt::g_base + g::fnMenuUntilt, (uint64_t)&p[0], (uint64_t)&p[1]);
            *c = saved;
        }
        hot = p[0] >= (float)x0 && p[0] <= (float)x1 && p[1] >= (float)y0 && p[1] <= (float)y1;
        if (hot && item < 10000) wr<int32_t>(g::kMenuItem, item), wr<int32_t>(g::kMenuSub, sub);
    }
    const bool by_key = !g_hover.active;
    l.unlock();
    if (item < 10000) g_rows.lo = std::min(g_rows.lo, item), g_rows.hi = std::max(g_rows.hi, item);
    if (hot && by_key) {   // la selección, siempre a la vista
        const float h = (float)device().height, top = 14 * ui_scale(), low = h * 0.8f;   // abajo sobra sitio para la inclinación
        const float off = (float)y1 > low ? (float)y1 - low : (float)y0 < top ? (float)y0 - top : 0;
        if (off != 0) scroll_menu(-off / 2);
    }
    if (hot) {
        draw_box(c, (float)x0, (float)y0, (float)x1, (float)y1, 0x00ffffff, 0x50ffffff);
    }
    return false;
}
// La lista de los paneles de la pausa (FUN_002f6068: AIR DROP, BUY AMMO). El juego solo la maneja con el dedo: arrastrar la
// desplaza y un toque elige la fila. Aquí, flechas o cruceta marcan una fila (se pinta encima, como la opción de un menú), Enter
// o A la eligen igual que un toque, y la rueda la arrastra (drag_tick).
bool list_row(rt::Ctx* c, int i) {   // s10, s12, s11, s13: la fila i, ya dibujada
    const float x0 = rt::lane<float>(c->vr[10], 0), y0 = rt::lane<float>(c->vr[12], 0), x1 = rt::lane<float>(c->vr[11], 0), y1 = rt::lane<float>(c->vr[13], 0);
    std::lock_guard l(g_in_mu);
    ListView& v = g_list.now;
    if (v.first < 0) v = {i, x0, y0, x1, y1};
    else if (i == v.first + 1) v.next = y0;
    v.bottom = y1;
    if (i == g_list.sel) draw_box(c, x0, y0, x1, y1, 0x00ffffff, 0x50ffffff);
    return false;
}
bool list_row_a(rt::Ctx* c) { return list_row(c, (int32_t)c->x[g::kListRegA]); }
bool list_row_b(rt::Ctx* c) { return list_row(c, (int32_t)c->x[g::kListRegB]); }
bool list_end(rt::Ctx* c) {   // kListRegPick: la fila que eligió un toque (-1 ninguna)
    const int n = (int32_t)c->x[g::kListRegCount];
    std::lock_guard l(g_in_mu);
    if (vk_frames() - g_list.frame > 2) g_list.sel = -1;   // recién abierta
    g_list.frame = vk_frames();
    const ListView v = g_list.now;
    g_list.now = {};
    if (g_close_panel.exchange(false)) { ask(c, g::fnClosePanels, 1); return false; }
    if (v.first < 0 || n <= 0) return false;
    // Fila i en y = pos + arriba + hueco + i * paso: la lista empieza "hueco" por debajo de su borde de arriba (8 dp en el juego).
    const float u = ui_scale(), h = v.y1 - v.y0, step = v.next > v.y0 ? v.next - v.y0 : h + 8 * u, gap = step - h;
    const float pos = rd<float>(g::kListPos), top = v.y0 - pos - gap - (float)v.first * step, screen = (float)device().height;
    g_list.area = {v.x0, std::max(top, 0.0f), v.x1 - v.x0, std::min(v.bottom, screen) - std::max(top, 0.0f)};
    const uint32_t b = menu_buttons(false);
    if (b & 0x2000 && g_list.sel >= 0 && g_list.sel < n) {
        c->x[g::kListRegPick] = (uint32_t)g_list.sel;   // como un toque en esa fila: el juego llama a la función de elegir del panel
        log("lista: fila " + std::to_string(g_list.sel) + " elegida con teclas");
    } else if (b & 0x2011) {
        int sel = g_list.sel < 0 ? v.first + (v.y0 < top + gap) : g_list.sel + (b & 0x10 ? 1 : b & 1 ? -1 : 0);   // sin marcar: la primera entera
        g_list.sel = sel = std::clamp(sel, 0, n - 1);
        const float y0 = pos + top + gap + (float)sel * step, want = y0 < top + gap ? top + gap - y0 : y0 + h > screen - gap ? screen - gap - y0 - h : 0;
        if (want != 0) wr<float>(g::kListPos, pos + want), wr<float>(g::kListSpeed, 0);   // que se vea entera
    }
    return false;
}

// Cambio de arma. El juego recorre sus 12 huecos en un orden que no es el de los iconos de arriba (salta del lanzallamas y
// las granadas a la minigun) e ignora el botón en dos frames seguidos. Aquí se va por los iconos, de derecha a izquierda,
// y los pasos que llegan juntos se dan de una vez.
struct Slot { int slot, weapon; };
constexpr Slot kWeapons[] =   // garantias.armas
    {{0, 0}, {1, 13}, {2, 5}, {3, 2}, {4, 3}, {11, 105}, {5, 4}, {10, 104}, {6, 1}, {7, 14}, {8, 100}, {9, 101}};
int g_turn = 0, g_weapon_want = -1;   // pasos del cambio en curso y arma que tiene que salir
bool weapon_step(rt::Ctx* c, int n) {   // FUN_00357024 y FUN_00357380(jugador, arma): devuelven el hueco siguiente y el anterior
    constexpr int N = (int)std::size(kWeapons);
    if (g_turn) n = g_turn, g_turn = 0;
    int at = 0;
    for (int i = 0; i < N; i++) if (kWeapons[i].weapon == (int32_t)c->x[1]) at = i;
    for (int d = n > 0 ? 1 : N - 1; n; n += n > 0 ? -1 : 1) {
        int k = (at + d) % N;
        while (k != at && (int32_t)ask(c, g::fnAmmo, c->x[0], (uint64_t)kWeapons[k].slot) < 1) k = (k + d) % N;   // sin munición
        at = k;
    }
    g_weapon_want = kWeapons[at].weapon;
    c->x[0] = (uint64_t)kWeapons[at].slot;
    return true;
}
bool weapon_next(rt::Ctx* c) { return weapon_step(c, 1); }
bool weapon_prev(rt::Ctx* c) { return weapon_step(c, -1); }
uint32_t weapon_button(uint64_t o) {   // con g_in_mu; espera a que salga el arma anterior antes de pedir otra
    static Uint64 sent = 0;
    static bool down = false;
    if (down) return down = false, 0;
    if (!o || !g_weapon_steps || (rt::ld<int32_t>(o + g::oWeapon) != g_weapon_want && SDL_GetTicks() - sent < 250)) return 0;
    g_turn = g_weapon_steps, g_weapon_steps = 0, g_weapon_want = -1;
    sent = SDL_GetTicks(), down = true;
    return g_turn > 0 ? 0x800 : 0x400;
}
// FUN_003576cc, tras leer los controles: w0 son los botones.
bool ctl_end(rt::Ctx* c) {
    static uint64_t firing_object = 0;
    static ControlContext firing_context = ControlContext::foot;
    static bool firing_vehicle = false, tap_set = false;
    static float steer = 0;
    wr<int32_t>(g::kMoveFinger, -1);
    wr<int32_t>(g::kFireFinger, -1);
    if (g_c.released) wr<uint8_t>(g::kFiring, 0);
    if (tap_set) wr<int32_t>(g::kTapPending, 0), tap_set = false;
    std::lock_guard l(g_in_mu);
    if ((int32_t)c->x[20] == -1) {   // lo pide un menú
        g_press.clear();
        uint32_t b = kb_visible() || g_capture.dev >= 0 || g_binding_prompt.active() || pause_panel() || g_map ? 0 : menu_buttons();
        if (menu_tick(b & 0x2000 || rd<uint8_t>(g::kMenuTap))) b &= ~0x2000u, wr<uint8_t>(g::kMenuTap, 0);
        c->x[0] |= b;
    }
    if (g_c.mode == NONE) { firing_object = 0, steer = 0, g_weapon_steps = 0; return false; }
    const uint64_t o = player_object();
    if (g_c.mode == DRIVE) {
        // Con teclas el giro es todo o nada: el juego también lo suaviza al girar (0,1 s) y lo suelta de golpe.
        const float want = g_c.x * 256;
        if (steer * want <= 0) steer = 0;
        steer += (want - steer) * std::min(1.0f, (float)rd<int32_t>(g::kTicks) / 12);
        wr<int32_t>(g::kPedal, (int32_t)(g_c.pedal * -256));
        wr<int32_t>(g::kSteer, (int32_t)steer);
    } else if (g_c.mode == FLY) wr<int32_t>(g::kLift, (int32_t)(g_c.up * -256));
    f7_move(g_c.mode,o,g_c.pedal);
    uint32_t b = (uint32_t)c->x[0];
    if (g_c.released && (g_release.cancelled || g_weapon_steps || no_control())) b &= ~0x2000u;
    if (o && !g_c.foot_release) {
        const bool on_release = g_c.mode == FOOT ? foot_release_weapon(rt::ld<int32_t>(o + g::oWeapon))
                                                  : vehicle_release_weapon(o);
        if (on_release ? firing_object == o && firing_context == g_context && !g_c.fire : g_c.fire) {
            // El lector táctil elige el bit por el tipo del objeto controlado, también al soltar.
            b |= (on_release ? firing_vehicle : g_c.vehicle_fire) ? 0x400000 : 0x2000;
        }
    }
    firing_object = !g_c.foot_release && g_c.fire ? o : 0;
    firing_context = g_context;
    firing_vehicle = g_c.vehicle_fire;
    b |= weapon_button(o);
    if (g_trade && pressed("cerrar_intercambio")) wr<uint64_t>(g::kTrade, 0);
    if (pressed("mapa")) wr<uint8_t>(g::kOpenMap, 1);
    if (g_c.mode == FOOT && o && !rt::ld<uint8_t>(o + g::oBusy) && pressed("saltar")) wr<uint8_t>(g::kJump, 1);
    c->x[0] = b;
    if (!rd<int32_t>(g::kTapPending)) wr<int32_t>(g::kTapPending, 1), tap_set = true;
    return false;
}

// Botones del HUD. El juego pregunta en cada uno "¿han tocado este rectángulo?" (FUN_002fd160); aquí se
// contesta según la tecla, sin mirar el rectángulo, y se pinta la tecla debajo. Se distinguen por quién llama.
uint64_t caller(rt::Ctx* c) { return c->x[30] - rt::g_base; }
struct KeyCap { float x, y; const char* action; const char* label = nullptr; };   // label: en vez de la tecla de action
std::vector<KeyCap> g_caps;   // teclas de este frame, para pintarlas encima de los paneles
void seen(rt::Ctx* c, const char* action) {
    std::lock_guard l(g_in_mu);
    if (g_playing) g_seen[action] = {(float)(int32_t)c->x[0], (float)(int32_t)c->x[1], (float)(int32_t)c->x[2], (float)(int32_t)c->x[3]};
}
KeyCap cap_under(rt::Ctx* c, const char* action) {   // x0..x3: x, y, ancho y alto del icono; el área sobresale de él
    return {(float)(int32_t)c->x[0] + (float)(int32_t)c->x[2] / 2, (float)((int32_t)c->x[1] + (int32_t)c->x[3]) - 14 * ui_scale(), action};
}
void key_under(rt::Ctx* c, const char* action) { const KeyCap k = cap_under(c, action); draw_key(c, k.x, k.y, action); }
bool ctl_tap(rt::Ctx* c) {
    const char* a = nullptr;
    switch (caller(c)) {
        case g::rExit: {   // salir del vehículo; en las carreras, ese botón lo destruye y devuelve al punto de control
            uint32_t m = rt::ld<uint32_t>(rd<uint64_t>(g::kMatch) + g::mMode);
            a = m < 32 && (1u << m & g::kModesNoExit) ? "reaparecer" : "entrar";
            break;
        }
        case g::rExitPassenger: case g::rExitRemote: a = "entrar"; break;   // como pasajero; dejar un vehículo a distancia
        case g::rSeat: a = "asiento"; break;
        case g::rRespawn: a = "reaparecer"; break;              // destruye el vehículo y devuelve al punto de control
        case g::rRadio: a = "radio"; break;
        case g::rJobA: case g::rJobB: a = "encargo"; break;
        case g::rLaunch: case g::rDrop: a = "especial"; break; // lanzar el vehículo pequeño; soltar la carga
        case g::rExtra1: a = "extra1"; break;
        case g::rExtra2: a = "extra2"; break;
        case g::rExtra3: a = "extra3"; break;
        case g::rHudButton: {   // DISPLAY_HUDButton: quién lo ha dibujado está en su marco
            const uint64_t by = rt::ld<uint64_t>(c->sp + 0x28) - rt::g_base;
            a = by == g::rAirDrop ? "drop_ok" : by == g::rAirCancel ? "drop_no" : nullptr;
            if (by == g::rAirCancel) g_drop_seen = SDL_GetTicks();
            break;
        }
    }
    const Mode mode = a ? game_mode() : NONE;
    if (mode == NONE) a = nullptr;
    if (a && a[0] == 'd') {   // drop_*: la tecla va encima del panel, que se dibuja después; con el ratón capturado, cómo soltarlo
        const bool ok = a[5] == 'o';
        const float x = (float)(int32_t)c->x[0], y = (float)(int32_t)c->x[1], h = (float)(int32_t)c->x[3];
        seen(c, a), g_caps.push_back({x, y + h / 2 - 8 * ui_scale(), a, g_pad_last ? (ok ? "A" : "B") : ok ? "E" : "Esc"});   // en su borde izquierdo: el texto va centrado
    } else if (a && !g_hidden_row) seen(c, a), key_under(c, a);
    std::lock_guard l(g_in_mu);
    if (a && caller(c) == g::rRadio && g_cfg.radio.source != radio::Source::game) {
        c->x[0] = 0;
        return true;
    }
    const bool key = a && !g_preview && (a[0] == 'd' || game_context(mode, player_object()) == g_context) && pressed(a);
    if (!key && !g_hidden_row && !g_preview) return false;   // un botón que no se ve tampoco se puede tocar
    c->x[0] = key;
    return true;
}
// Ambos dibujos consultan si se mantiene el botón. El juego decide después si conmuta la sirena.
constexpr uint64_t kClaxonKey = 0x101;   // el byte bajo responde al juego y el alto identifica la entrada del PC
bool ctl_hold(rt::Ctx* c) {
    const uint64_t from = caller(c);
    const bool active = (from == g::rSiren || from == g::rHorn) && game_mode() != NONE;
    if (active && !g_hidden_row) seen(c, "claxon"), key_under(c, "claxon");
    std::lock_guard l(g_in_mu);
    const bool key = active && !g_preview && value("claxon") != 0;
    if (!key && !g_hidden_row && !g_preview) return false;
    c->x[0] = key ? kClaxonKey : 0;
    return true;
}
// El juego ya eligió conmutar. Sustituye el estado mantenido del PC por una pulsación y conserva los toques.
bool ctl_siren(rt::Ctx* c) {
    std::lock_guard l(g_in_mu);
    const bool key = !g_preview && g_claxon_vehicle && !no_control() && g_claxon_vehicle == player_object()
                  && rd<int32_t>(g::kTapPending) != 0 && pressed("claxon");
    if (key || c->x[0] == kClaxonKey) c->x[0] = key;
    return false;
}
// DisplayControls acaba de calcular el brillo de los controles táctiles (stick, flechas, pedal, disparo, salto).
bool ctl_hud(rt::Ctx* c) {
    wr<float>(g::kTouchGlow, 0);
    {
        std::lock_guard lock(g_in_mu);
        if (f7s.ui.open || SDL_GetTicks() < f7s.notice_until) { f7_draw(c); return false; }
    }
    draw_help(c);
    draw_radio(c);
    return false;
}
// Los avisos que explican los controles táctiles y esperan un toque (FUN_003f1908): los sustituye draw_help.
bool ctl_popup(rt::Ctx*) { return true; }

// El aviso que invita a comprar en la tienda: aquí no hay tienda. Sin abrirlo, el juego sigue como tras CONTINUAR.
bool shop_popup(rt::Ctx*) { return true; }
// Pausa publicitaria en partida. Sin anuncio que poner, el juego se pararía para ese aviso y al cerrarlo abriría la pausa: se
// deja el contador como lo deja él y se sigue jugando. No toca lo que se responde sobre anuncios: con uno, todo sigue igual.
bool ad_break(rt::Ctx* c) {
    if (rd<uint8_t>(g::kAdReady)) return false;
    ask(c, g::fnAdBreak, 0);
    wr<uint8_t>(g::kAdBreak, 0);
    return true;
}
// "Ad break in m:ss" anuncia una pausa que aquí no llega. Solo se deja de dibujar: el contador sigue. A cero y con un anuncio
// listo, el juego enseña ahí otro contador, que no se toca.
bool ad_countdown(rt::Ctx*) { return rd<int32_t>(g::kAdTimer) > 0; }
// Los demás avisos (FUN_004122d8), en la partida o en la pausa: el juego solo los atiende con el dedo. Con dos botones, el
// principal está a la derecha y el de cancelar a la izquierda, del mismo tamaño y centrados. A o Enter pulsan el marcado; B o
// Escape, el de cancelar o el único que haya.
// shortcut: con tres botones solo vale el dedo o el ratón; esos avisos ofrecen un anuncio y el port no tiene ninguno.
bool popup_buttons(rt::Ctx* c) {
    static size_t last = 0;
    static bool second = false;   // el marcado
    std::lock_guard l(g_in_mu);
    const bool opened = vk_frames() - last > 3;
    last = vk_frames();
    if (opened) second = g_popup_cancel = false;
    const bool cancel = std::exchange(g_popup_cancel, false);
    if (!popup_open() || rd<uint8_t>(g::kPopupThird)) return false;
    const uint32_t b = menu_buttons(false, opened);
    const bool two = rd<uint8_t>(g::kPopupSecond);
    if (b & (kLeft | kRight)) second = two && b & kLeft;
    const float x0 = rt::lane<float>(c->vr[9], 0), y0 = rt::lane<float>(c->vr[11], 0);
    const float x1 = rt::lane<float>(c->vr[10], 0), y1 = rt::lane<float>(c->vr[12], 0), w = (float)device().width;
    draw_box(c, second ? w - x1 : x0, y0, second ? w - x0 : x1, y1, 0x00ffffff, 0x50ffffff);
    if (!cancel && !(b & 0x2000)) return false;
    if (two && (cancel || second)) c->x[g::kPopupRegX] = (uint32_t)-1, c->x[g::kPopupRegSecond] = 0;
    else c->x[g::kPopupRegX] = (uint32_t)(int32_t)((x0 + x1) / 2), c->x[g::kPopupRegY] = (uint32_t)(int32_t)((y0 + y1) / 2);
    log(std::string("aviso: botón ") + (two && (cancel || second) ? "de cancelar" : "principal"));
    return false;
}

// Iconos en el mundo: asientos, gente, eventos. FUN_002fd568 devuelve lo lejos del toque que está cada uno, -1 si
// no le han dado, y el juego se queda con el menor. Aquí cada acción elige el suyo: primero por clase, luego el más
// cercano al centro de la pantalla. La tecla se enseña en el que ganó en el frame anterior.
// Final de DisplayControls.
bool ctl_hud_end(rt::Ctx* c) {
    draw_render_warning(c);
    g_trade = rd<uint64_t>(g::kTrade) != 0;
    const float u = ui_scale();
    if (g_trade) g_caps.push_back({rd<float>(g::kTradeRect + 8) - 16 * u, std::max(0.0f, rd<float>(g::kTradeRect + 4)) + 6 * u, "especial"});
    else g_trade_scroll = 0;
    wr<int32_t>(g::kLayer, 1);
    for (auto& k : g_caps) draw_key(c, k.x, k.y, k.action, k.label);
    wr<int32_t>(g::kLayer, 0);
    g_caps.clear();
    return false;
}
// FUN_0030ad04 acaba de colocar el panel de munición (x19): con muchas armas no cabe y la rueda lo desplaza.
bool ctl_trade(rt::Ctx* c) {
    const uint64_t y0 = c->x[19] + g::tradeY0, y1 = c->x[19] + g::tradeY1;
    const float row = 40 * ui_scale(), over = std::max(0.0f, rt::ld<float>(y1) + row / 4 - (float)device().height);
    std::lock_guard l(g_in_mu);
    g_trade_scroll = std::clamp(g_trade_scroll, 0, (int)std::ceil(over / row));
    const float off = std::min(over, (float)g_trade_scroll * row);
    rt::st<float>(y0, rt::ld<float>(y0) - off), rt::st<float>(y1, rt::ld<float>(y1) - off);
    return false;
}

struct Pick { const char* action; int32_t pressed_at = -1, frame = -1; int n = 0, best_n = -1, last_n = -1; int64_t best = 0; };
bool ctl_seat(rt::Ctx* c) {
    if (g_preview) { c->x[0] = (uint32_t)-1; return true; }
    static Pick picks[] = {{"entrar"}, {"interactuar"}, {"especial"}};
    int which = 1, rank = 0;
    bool panel = false, vehicle = false;
    switch (caller(c)) {
        case g::rWheel: vehicle = true, which = 0; break;  // volante
        case g::rOtherSeat: vehicle = true, which = 2, rank = 1; break;  // otros asientos
        case g::rShop: panel = true; break;                     // panel de una tienda
        case g::rShopSecond: panel = true, which = 2; break;          // su segundo botón
        case g::rEventA: case g::rEventB: panel = true, rank = 1; break;   // panel de un evento
        case g::rPersonA: rank = 2; break;                 // contratar
        case g::rPersonB: which = 2, rank = 2; break;      // intercambio de munición
        default: return false;
    }
    const Mode m = game_mode();
    if (m == NONE || (vehicle && m != FOOT)) return false;
    Pick& p = picks[which];
    const int32_t frame = rd<int32_t>(g::kFrame);
    if (p.frame != frame) p.last_n = p.frame == frame - 1 ? p.best_n : -1, p.frame = frame, p.n = 0, p.best_n = -1;
    const int64_t dx = (int32_t)c->x[0] + (int32_t)c->x[2] / 2 - device().width / 2, dy = (int32_t)c->x[1] + (int32_t)c->x[3] / 2 - device().height / 2;
    const int64_t score = std::min<int64_t>(dx * dx + dy * dy, (1 << 26) - 1) + (int64_t)rank * (1 << 26);
    if (p.best_n < 0 || score < p.best) p.best = score, p.best_n = p.n;
    if (panel) g_panel_width = 380;   // medido en el de un evento
    if (p.n++ == p.last_n) {
        seen(c, p.action), g_caps.push_back(cap_under(c, p.action));
        if (panel) g_caps.back().y += 10 * ui_scale();   // en un botón con texto, más abajo para no taparlo
    }
    std::lock_guard l(g_in_mu);
    if (game_context(m, player_object()) != g_context) return false;
    if (pressed(p.action)) p.pressed_at = frame;   // la pulsación vale para todos los iconos de un mismo frame
    if (p.pressed_at != frame) return false;
    if (vehicle && g_release.object) cancel_release(foot_fire_down());
    c->x[0] = (uint32_t)score;
    return true;
}
std::string hud_text() {
    char b[160];
    std::snprintf(b, sizeof b, "modo: %s, densidad %.1f, pedal %d, giro %d\n", kModeName[last_mode()], device().density(), rd<int32_t>(g::kPedal), rd<int32_t>(g::kSteer));
    std::string s = b;
    if (last_mode() != NONE) s += "  arma " + std::to_string(rt::ld<int32_t>(player_object() + g::oWeapon)) + "\n";
    if (rt::g_base) {   // munición de los 12 huecos (fnAmmo), para comprobar una compra
        s += "  municion";
        for (uint64_t i = 0; i < 12; i++) s += " " + std::to_string((int32_t)rt::call(rt::thread_ctx(), rt::g_base + g::fnAmmo, rd<uint32_t>(g::kPlayer), i));
        s += "\n";
    }
    std::snprintf(b, sizeof b, "  tamaños: hud %.0f %%, minimapa %.0f %%\n", (double)g_now.hud * 100, (double)g_now.map * 100);
    s += b;
    for (int i = 0, k = std::min(rd<int32_t>(g::kRectN), (int32_t)g::kIconMax); i < k; i++) {
        uint64_t q = g::kRects + 16 * (uint64_t)i;
        std::snprintf(b, sizeof b, "  icono %2d: x %.0f y %.0f, %.0fx%.0f\n", i, rd<float>(q), rd<float>(q + 4), rd<float>(q + 8), rd<float>(q + 12));
        s += b;
    }
    return s;
}

// ---------------------------------------------------------------- guion
double now_s() { return (double)SDL_GetTicksNS() / 1e9; }
double g_origin = -1;           // primer frame, o el último "espera" cumplido
double g_rec_start = 0;             // primer frame: el reloj de la grabación
bool g_focus_request_set = false;
int g_focus_request = HOST_NONE;
int g_play_fd = -1;
bool g_play_fifo = false;
std::string g_play_buf;
FILE* g_rec = nullptr;

struct Wait { char type; uint64_t off; std::string name, op; double value, timeout, since; };
std::optional<Wait> g_wait;
bool wait_met(const Wait& w) {
    uint64_t a = rt::g_base + w.off;
    double v = w.type == 'b' ? rt::ld<uint8_t>(a) : w.type == 'i' ? rt::ld<int32_t>(a) : rt::ld<float>(a);
    return w.op == "==" ? v == w.value : w.op == "!=" ? v != w.value : w.op == ">" ? v > w.value : v < w.value;
}
void record(const Ev& e) {
    if (!g_rec) return;
    std::fprintf(g_rec, "%.3f ", now_s() - g_rec_start);
    const char* ud = e.down == 1 ? "abajo" : e.down == 0 ? "arriba" : "mueve";
    switch (e.type) {
        case Ev::TOUCH: std::fprintf(g_rec, "toque %s %d %.4f %.4f\n", ud, e.id, e.x, e.y); break;
        case Ev::KEY: std::fprintf(g_rec, "tecla %s %s\n", ud, e.name.c_str()); break;
        case Ev::PAD: std::fprintf(g_rec, "boton %s %s\n", ud, e.name.c_str()); break;
        case Ev::AXIS: std::fprintf(g_rec, "eje %s %.3f\n", e.name.c_str(), e.x); break;
        case Ev::TEXT: std::fprintf(g_rec, "texto %s\n", e.name.c_str()); break;
        case Ev::BACK: std::fprintf(g_rec, "atras\n"); break;
        case Ev::MOUSE: std::fprintf(g_rec, "raton %.1f %.1f\n", e.x, e.y); break;
    }
    std::fflush(g_rec);
}
// Dato del juego: un nombre de target.hpp (vale en cualquier versión) o la dirección en hexadecimal.
uint64_t address(const std::string& s) {
    for (auto& n : g::kNames) if (s == n.name) return n.at;
    size_t used = 0;
    const uint64_t a = std::stoull(s, &used, 16);
    if (used != s.size()) throw std::runtime_error("dato desconocido: " + s);
    return a;
}
std::string rest(std::istringstream& in) {
    std::string s;
    std::getline(in >> std::ws, s);
    return s;
}
int updown(const std::string& s) {
    if (s == "abajo") return 1;
    if (s == "arriba") return 0;
    if (s == "mueve") return -1;
    throw std::runtime_error("se esperaba abajo, arriba o mueve");
}
// Ejecuta el evento (sin el tiempo). Devuelve HOST_CLOSE con "fin".
void send(const Ev& e) { record(e), apply(e); }
int run_line(const std::string& line) {
    std::istringstream in(line);
    std::string k, s;
    in >> k;
    auto check = [&] { if (!in) throw std::runtime_error("faltan argumentos"); };
    if (k == "toque") {   // toque abajo|mueve|arriba DEDO X Y, o @ACCIÓN: el centro de ese botón del HUD
        Ev e{Ev::TOUCH};
        in >> s >> e.id >> std::ws;
        if (in.peek() == '@') {
            std::string button;
            in.get(), in >> button;
            std::lock_guard l(g_in_mu);
            auto it = g_seen.find(button);
            if (it == g_seen.end()) throw std::runtime_error("ese botón no ha salido en pantalla");
            const SDL_FRect r = it->second;
            e.x = (r.x + r.w / 2) / (float)device().width, e.y = (r.y + r.h / 2) / (float)device().height;
            std::fprintf(stderr, "[guion] toque en %s: %.0f %.0f %.0f %.0f\n", button.c_str(), (double)r.x, (double)r.y, (double)r.w, (double)r.h);
        } else in >> e.x >> e.y;
        check();
        e.down = updown(s);
        send(e);
    } else if (k == "tecla" || k == "boton") {
        Ev e{k == "tecla" ? Ev::KEY : Ev::PAD};
        in >> s;
        e.down = updown(s);
        e.name = rest(in);
        if (e.type == Ev::KEY && e.name.size() == 1 && SDL_GetScancodeFromName(e.name.c_str()) == SDL_SCANCODE_UNKNOWN)   // "+": la tecla
            e.name = SDL_GetScancodeName(SDL_GetScancodeFromKey(SDL_GetKeyFromName(e.name.c_str()), nullptr));        // que lo escribe
        if (e.type == Ev::KEY && e.name.rfind("Mouse ", 0) && e.name.rfind("Wheel ", 0) && SDL_GetScancodeFromName(e.name.c_str()) == SDL_SCANCODE_UNKNOWN)
            throw std::runtime_error("tecla desconocida");
        if (e.type == Ev::KEY) e.id = (int)SDL_GetKeyFromScancode(SDL_GetScancodeFromName(e.name.c_str()), SDL_KMOD_NONE, false);
        if (e.type == Ev::PAD && SDL_GetGamepadButtonFromString(e.name.c_str()) == SDL_GAMEPAD_BUTTON_INVALID) throw std::runtime_error("botón desconocido");
        send(e);
    } else if (k == "eje") {
        Ev e{Ev::AXIS};
        in >> e.name >> e.x;
        check();
        send(e);
    } else if (k == "raton") {   // raton DX DY: movimiento con el ratón capturado
        Ev e{Ev::MOUSE};
        in >> e.x >> e.y;
        check();
        send(e);
    } else if (k == "texto") send({Ev::TEXT, 0, 0, 0, 0, rest(in)});
    else if (k == "atras") send({Ev::BACK});
    else if (k == "foto") vk_shot(rest(in));
    else if (k == "texturas") vk_tex_swap();   // con PB3_TEX_AB=1 (vk_tex.inc)
    else if (k == "marca") {
        s = rest(in);
        static FILE* f = std::fopen((g_out + "/marcas.tsv").c_str(), "w");
        if (f) { std::fprintf(f, "%s\t%zu\t%.1f\n", s.c_str(), vk_frames(), since_oncreate_ms()); std::fflush(f); }
        std::fprintf(stderr, "[guion] marca %s frame %zu a los %.1f s\n", s.c_str(), vk_frames(), since_oncreate_ms() / 1000);
    } else if (k == "espera") {   // espera u8|i32|f32 DATO OP VALOR SEGUNDOS
        Wait w{};
        std::string off;
        in >> s >> off >> w.op >> w.value >> w.timeout;
        check();
        w.type = s == "u8" ? 'b' : s == "i32" ? 'i' : 'f';
        w.off = address(off), w.name = off;
        w.since = now_s();
        g_wait = w;
    } else if (k == "lee") {   // lee u8|i32|f32 DATO...
        in >> s;
        for (std::string o; in >> o;) {
            uint64_t a = address(o);
            std::fprintf(stderr, "[guion] %s = %g\n", o.c_str(), s == "u8" ? rd<uint8_t>(a) : s == "i32" ? (double)rd<int32_t>(a) : (double)rd<float>(a));
        }
    } else if (k == "pon") {   // pon DATO VALOR: escribe un i32 (para provocar situaciones en las pruebas)
        std::string o;
        int32_t v = 0;
        if (in >> o >> v) rt::st<int32_t>(rt::g_base + address(o), v);
    } else if (k == "interfaz") {   // interfaz hud|ayuda|minimapa|minimo VALOR: como en port.toml, pero en marcha
        int v = 0;
        in >> s >> v;
        check();
        std::lock_guard l(g_in_mu);
        if (s == "minimo") g_cfg.minimal_hud = g_minimal = v;
        else { const int i = s == "hud" ? 0 : s == "ayuda" ? 1 : 2; g_cfg.*kSizes[i] = g_sizes[i] = std::clamp(v, kMinScale, kMaxScale); }
    } else if (k == "render") {
        in >> s;
        check();
        if (s != "normal" && s != "configurada") throw std::runtime_error("render normal|configurada");
        vk_request_render(s == "configurada");
    } else if (k == "textos") {   // todas las frases del juego, "número en hexadecimal, texto", a OUT/textos.tsv
        if (FILE* f = std::fopen((g_out + "/textos.tsv").c_str(), "w")) {
            for (uint64_t i = g::kPhraseFirst; i < g::kPhraseFirst + g::kPhraseCount; i++)
                std::fprintf(f, "%llx\t%s\n", (unsigned long long)i, reinterpret_cast<const char*>(rt::call(rt::thread_ctx(), rt::g_base + g::fnPhrase, i)));
            std::fclose(f);
        }
    } else if (k == "menu") {   // la tabla del menú abierto: tipo, frase y dos valores por opción
        uint64_t m = rd<uint64_t>(g::kMenuTable);
        std::fprintf(stderr, "[guion] menu %llx\n", (unsigned long long)(m - rt::g_base));
        for (int i = 0; m && i < 64; i++, m += 0x18) {
            int32_t type = rt::ld<int32_t>(m), id = rt::ld<int32_t>(m + 4);
            uint64_t v[2] = {rt::ld<uint64_t>(m + 8), rt::ld<uint64_t>(m + 16)};
            std::fprintf(stderr, "[guion]  %2d: %02x %4x", i, type, id);
            for (uint64_t x : v) std::fprintf(stderr, x - rt::g_base < 0x5000000 ? " [%llx]" : " %llx", (unsigned long long)(x - rt::g_base < 0x5000000 ? x - rt::g_base : x));
            std::fprintf(stderr, " %s\n", (uint64_t)id - g::kPhraseFirst < g::kPhraseCount ? reinterpret_cast<const char*>(rt::call(rt::thread_ctx(), rt::g_base + g::fnPhrase, (uint64_t)id)) : "");
            if (type == 1) break;
        }
    } else if (k == "hud") std::fprintf(stderr, "[guion] hud %s", hud_text().c_str());
    else if (k == "foco") { in >> s; check(); g_focus_request = s == "si" ? HOST_FOCUS_ON : HOST_FOCUS_OFF; g_focus_request_set = true; }
    else if (k == "fin") return HOST_CLOSE;
    else throw std::runtime_error("evento desconocido");
    return HOST_NONE;
}
int play() {
    if (g_wait) {
        if (wait_met(*g_wait)) { g_origin = now_s(); g_wait.reset(); }
        else if (now_s() - g_wait->since > g_wait->timeout) {
            std::fprintf(stderr, "[guion] ERROR: no se cumplió la espera de %s en %.0f s; se cierra\n", g_wait->name.c_str(), g_wait->timeout);
            g_wait.reset();
            return HOST_CLOSE;
        } else return HOST_NONE;
    }
    for (;;) {
        size_t nl = g_play_buf.find('\n');
        if (nl == std::string::npos) {
            char b[4096];
            ssize_t n = read(g_play_fd, b, sizeof b);
            if (n > 0) { g_play_buf.append(b, (size_t)n); continue; }
            if (g_play_fifo || g_play_buf.empty()) return HOST_NONE;
            g_play_buf += '\n';   // última línea sin salto
            continue;
        }
        std::string line = g_play_buf.substr(0, nl);
        size_t h = line.find('#');
        std::string l2 = h == std::string::npos ? line : line.substr(0, h);
        if (h != std::string::npos) l2.erase(l2.find_last_not_of(" \t") + 1);   // si no, "Return   " no es ninguna tecla
        if (l2.find_first_not_of(" \t\r") == std::string::npos) { g_play_buf.erase(0, nl + 1); continue; }
        try {
            size_t used = 0;
            double t = std::stod(l2, &used);
            if (now_s() - g_origin < t) return HOST_NONE;
            g_play_buf.erase(0, nl + 1);
            if (int r = run_line(l2.substr(used))) return r;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[guion] línea \"%s\": %s\n", line.c_str(), e.what());
            if (!g_play_fifo) return HOST_CLOSE;   // un guion mal escrito no debe dar una medida
            g_play_buf.erase(0, nl + 1);
        }
        if (g_wait || g_focus_request_set) return HOST_NONE;
    }
}

// Rueda sobre la lista abierta: un dedo propio la arrastra en vertical, en la posición del puntero si está sobre la lista o en su
// centro. Se mueve en 3 frames, para que el juego vea el arrastre, y se queda quieto 3 más antes de soltar: así no sigue sola.
constexpr int kDragFinger = 9;   // el ratón es el 0 y los dedos reales, del 1 al 8
struct { int step = 0; float x = 0, y = 0, dy = 0; size_t frame = 0; } g_drag;   // hilo principal
void drag_tick() {
    if ((!g_drag.step && !g_list_wheel) || vk_frames() == g_drag.frame) return;
    g_drag.frame = vk_frames();
    const float w = (float)device().width, h = (float)device().height;
    if (!g_drag.step) {
        SDL_FRect a;
        { std::lock_guard l(g_in_mu); a = g_list.area; }
        const int n = g_list_wheel.exchange(0);
        if (!list_open() || a.h <= 0) return;
        const float dy = std::clamp(-(float)n * (float)g_cfg.wheel_step * ui_scale(), -a.h * 0.8f, a.h * 0.8f);   // rueda abajo: el dedo sube
        float x = a.x + a.w / 2, y = a.y + a.h / 2;
        bool pointer = false;
        {
            std::lock_guard<std::mutex> l(g_hover.mu);
            if (g_hover.x >= a.x && g_hover.x <= a.x + a.w && g_hover.y >= a.y && g_hover.y <= a.y + a.h) x = g_hover.x, y = g_hover.y, pointer = true;
        }
        const float lo = a.y + 2 - std::min(dy, 0.0f), hi = a.y + a.h - 2 - std::max(dy, 0.0f);   // de principio a fin sobre la lista
        y = lo <= hi ? std::clamp(y, lo, hi) : (lo + hi) / 2;
        g_drag = {1, x, y, dy, g_drag.frame};
        log("rueda: arrastre de " + std::to_string((int)dy) + " px desde " + std::to_string((int)x) + "," + std::to_string((int)y) + (pointer ? " (puntero)" : " (centro)"));
        touch(kDragFinger, 1, x / w, y / h);
        return;
    }
    const int k = g_drag.step++;
    const float y = g_drag.y + g_drag.dy * (float)std::min(k, 3) / 3;
    touch(kDragFinger, k < 7 ? -1 : 0, g_drag.x / w, y / h);
    if (k == 7) g_drag.step = 0;
}

// El zoom del modo solo mapa es un pellizco de dos dedos propios, como en el teléfono: el juego pone sus límites y deja fijo el
// punto medio (el puntero con la rueda; si no, el centro). Hasta x1,35 por gesto: abajo, 4 frames separándose o juntándose, quietos
// y los dos arriba en el mismo frame (con uno solo, el juego lo tomaría por un toque). El juego lee los dedos con retraso: con
// menos de kPinchFrames frames por gesto, se pierde parte del zoom.
struct {
    int step = 0;
    float x = 0, y = 0, from = 0, to = 0;
    bool vertical = false;
    size_t frame = 0;
    float zoom = 0, last = 0;   // el zoom al empezar el último gesto, y lo que pedía
} g_pinch;   // hilo principal
constexpr int kPinchFrames = 8;
void pinch_tick() {
    if (g_map && !rd<uint8_t>(g::kMenu)) g_map = false;   // la pausa se ha cerrado
    if (vk_frames() == g_pinch.frame) return;
    g_pinch.frame = vk_frames();
    const float w = (float)device().width, h = (float)device().height;
    auto put = [&](int down, float d) {
        const float dx = g_pinch.vertical ? 0 : d, dy = g_pinch.vertical ? d : 0;
        touch(kPinchA, down, (g_pinch.x - dx) / w, (g_pinch.y - dy) / h);
        touch(kPinchB, down, (g_pinch.x + dx) / w, (g_pinch.y + dy) / h);
    };
    if (!g_pinch.step) {
        float step;
        SDL_FPoint at;
        {
            std::lock_guard l(g_in_mu);
            // En un límite (FUN_00315ae0: el de cerca depende también del terreno), el gesto anterior no ha cambiado nada: lo pedido
            // de más en ese sentido se tira, si no retrasaría el zoom en el otro
            const float z = rd<float>(g::kMapZoom), done = g_pinch.zoom > 0 && z > 0 ? std::log(z / g_pinch.zoom) : 1;
            if (!g_map || (g_pinch.last * g_map_zoom > 0 && std::fabs(done) < 0.01f)) g_map_zoom = 0;
            step = std::clamp(g_map_zoom, -0.3f, 0.3f), at = g_map_anchor;
            if (std::fabs(step) < 0.02f) return;
            g_map_zoom -= step;
            g_pinch.zoom = z, g_pinch.last = step;
        }
        float x = at.x < 0 ? w / 2 : at.x, y = at.x < 0 ? h / 2 : at.y;
        const float rx = std::min(x, w - 2 - x), ry = std::min(y, h - 2 - y);
        float big = std::min(std::max(rx, ry), 0.2f * h);
        bool vertical = ry > rx;
        // Desde el centro, en vertical y lejos de él: un dedo que empieza sobre la ficha de lo elegido (que queda en el centro) no cuenta
        if (at.x < 0 || big * std::exp(-std::fabs(step)) < 4) x = w / 2, y = h / 2, big = 0.46f * h, vertical = true;
        const float small = big * std::exp(-std::fabs(step));
        g_pinch.step = 1, g_pinch.x = x, g_pinch.y = y, g_pinch.vertical = vertical;
        g_pinch.from = step > 0 ? small : big, g_pinch.to = step > 0 ? big : small;
        log("mapa: zoom x" + std::to_string(std::exp(step)).substr(0, 4) + " en " + std::to_string((int)x) + "," + std::to_string((int)y));
        put(1, g_pinch.from);
        return;
    }
    const int k = g_pinch.step++;
    put(k < kPinchFrames ? -1 : 0, g_pinch.from * std::pow(g_pinch.to / g_pinch.from, (float)std::min(k, 4) / 4));
    if (k == kPinchFrames) g_pinch.step = 0;
}

}  // namespace

namespace radio {

void replace_guest_radio(Fill fill) { g_radio_fill.store(fill); }

bool vehicle_radio_active() {
    return rt::g_base && g_radio_focused.load() && !no_control() && is_radio_music(rd<uint32_t>(g::kRadioWanted));
}

}  // namespace radio

void render_changed(bool configured, const char* reason) {
    std::lock_guard lock(g_in_mu);
    if (reason) {
        const std::string_view message = reason;
        g_render_memory_warning = message.starts_with("memoria insuficiente") || message == "VK_ERROR_OUT_OF_DEVICE_MEMORY" ||
                                  message == "VK_ERROR_OUT_OF_HOST_MEMORY";
        g_render_warning_until = SDL_GetTicks() + 6000;
        log(std::string("cambio de render rechazado: ") + reason);
        return;
    }
    g_render_warning_until = 0;
    if (g_cfg.render_configured != configured) {
        g_cfg.render_configured = configured;
        g_render_dirty = true;
    }
    log(configured ? "cambio de render: configurada" : "cambio de render: normal");
}

static void note_pads() {   // para los registros
    int n = 0;
    std::string names;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
        for (int i = 0; i < n; i++)
            if (const char* name = SDL_GetGamepadNameForID(ids[i])) names += (names.empty() ? " (" : ", ") + std::string(name);
        SDL_free(ids);
    }
    rt::host_note("mandos", std::to_string(n) + names + (names.empty() ? "" : ")"));
}
void input_init(const Config& cfg, SDL_Window* win, const std::string& out) {
    set_save_pending([] { return rd<int32_t>(g::kSaving) > 0; });
    g_cfg = cfg;
    f7_init();
    g_win = win;
    g_out = out;
    note_pads();
    motion_methods();
    keyboard_methods();
// El enganche en curso sale en atasco.txt.
#define HOOK(name, f) hook_##name = [](rt::Ctx* c) -> bool { rt::WatchHost watch("enganche " #name); return (f)(c); }
#define F7_HOOK(name, ...) if (!f7s.safe) { HOOK(name, (__VA_ARGS__)); }
#include "f7_bindings.inc"
#undef F7_HOOK
    HOOK(ctl_begin, ctl_begin), HOOK(ctl_look, ctl_look), HOOK(ctl_camera, ctl_camera), HOOK(ctl_walk, ctl_walk);
    HOOK(view_foot, [](rt::Ctx* c) { return change_view(c, g::kViewFoot); });
    HOOK(view_seat, [](rt::Ctx* c) { return change_view(c, c->x[8] == rt::g_base + g::kViewVehicle ? g::kViewVehicle : g::kViewFoot); });
    HOOK(view_vehicle, [](rt::Ctx* c) { return change_view(c, g::kViewVehicle); });
    HOOK(photo_begin, photo_begin), HOOK(photo_look, photo_look), HOOK(photo_move, photo_move);
    HOOK(photo_height, photo_height), HOOK(photo_ui, photo_ui), HOOK(photo_help, photo_help);
    HOOK(photo_capture_tap, photo_capture_tap);
    HOOK(photo_share_wait, [](rt::Ctx*) { return photo_writing_share(); });
    HOOK(ctl_end, ctl_end), HOOK(ctl_tap, ctl_tap), HOOK(ctl_hold, ctl_hold), HOOK(ctl_seat, ctl_seat), HOOK(ctl_hud, ctl_hud);
    HOOK(ctl_siren_a, ctl_siren), HOOK(ctl_siren_b, ctl_siren);
    HOOK(radio_mode, radio_mode);
    HOOK(radio_select, radio_select);
    HOOK(radio_pcm, radio_pcm);
    HOOK(weapon_next, weapon_next), HOOK(weapon_prev, weapon_prev), HOOK(ctl_hud_end, ctl_hud_end), HOOK(ctl_trade, ctl_trade);
    HOOK(menu_item, menu_item), HOOK(phrase, phrase), HOOK(ctl_popup, ctl_popup), HOOK(load, load), HOOK(menu_graphics, menu_graphics);
    HOOK(shop_popup, shop_popup), HOOK(ad_break, ad_break), HOOK(ad_countdown, ad_countdown), HOOK(popup_buttons, popup_buttons);
    HOOK(terrain_updated, terrain_updated);
    HOOK(hud_a, hud_a), HOOK(hud_b, hud_b), HOOK(minimap, minimap), HOOK(minimap_hit, minimap_hit), HOOK(vehicle, vehicle);
    hook_menu_draw = [](rt::Ctx* c) {
        rt::WatchHost watch("enganche menu_draw");
        // Al cargar una partida se abre la pausa, donde se deja de actualizar el terreno.
        if (rd<uint8_t>(g::kMenu)) pause_terrain_recovery();
        return menu_draw(c);
    };
    HOOK(row_width, row_width), HOOK(row_begin, row_begin), HOOK(touch_limit, touch_limit), HOOK(pause_flat, pause_button), HOOK(pause_tilted, pause_button);
    HOOK(list_row_a, list_row_a), HOOK(list_row_b, list_row_b), HOOK(list_end, list_end);
    HOOK(map_icons, map_icons), HOOK(map_icon_tap, map_icon_tap);
    if (cfg.fixed_render()) {
        hook_scene_scale = [](rt::Ctx* c) {
        rt::WatchHost watch("enganche scene_scale");
            if (const float scale = vk_fixed_scene_scale(); scale > 0) rt::set_scalar<float>(c->vr[0], scale);
            return false;
        };
    }
    // El límite por densidad pide una swapchain menor que la ventana. Android la estira; aquí mide siempre lo que la ventana
    // y la imagen quedaba en una esquina. La resolución dinámica sigue activa.
    HOOK(scene_base, [](rt::Ctx* c) { c->x[0] = 0; return false; });
    if (cfg.fixed_render()) hook_swap_extent = [](rt::Ctx*) {
        rt::WatchHost watch("enganche swap_extent");
        uint32_t w, h;
        if (vk_take_swap_extent(w, h)) {
            wr<uint32_t>(g::kSwapchainExtent, w);
            wr<uint32_t>(g::kSwapchainExtent + sizeof(w), h);
        }
        return false;
    };
    if (const char* p = std::getenv("PB3_INPUT_PLAY"); p && *p) {
        struct stat sb{};
        g_play_fifo = stat(p, &sb) == 0 && S_ISFIFO(sb.st_mode);
        g_play_fd = open(p, (g_play_fifo ? O_RDWR : O_RDONLY) | O_NONBLOCK | O_CLOEXEC);
        if (g_play_fd < 0) { std::perror(p); std::exit(1); }
        g_playing = true;
    }
    if (const char* r = std::getenv("PB3_INPUT_REC"); r && *r) {   // también con un guion: lo vuelve a grabar
        g_rec = std::fopen(r, "w");
        if (!g_rec) std::perror(r);
        else std::fprintf(g_rec, "# segundos evento argumentos (docs/GUION.md)\n");
    }
}

bool input_event(const SDL_Event& e) {
    Ev v{Ev::TOUCH};
    static const char* const kButtons[] = {"", "Mouse Left", "Mouse Middle", "Mouse Right", "Mouse X1", "Mouse X2"};
    static bool mouse_key[std::size(kButtons)]{};   // el UP sigue la misma ruta que el DOWN
    auto mouse = [&](int down, float x, float y) {
        // Los eventos de ratón van en unidades de la ventana; con escalado fraccional no son píxeles.
        int w, h;
        if (!SDL_GetWindowSize(g_win, &w, &h) || w <= 0 || h <= 0) return false;
        v.down = down, v.x = x / (float)w, v.y = y / (float)h;
        return true;
    };
    auto capture_mouse = [] {
        std::lock_guard l(g_in_mu);
        return g_capture.dev == 0;
    };
    switch (e.type) {
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.which == SDL_TOUCH_MOUSEID || e.button.button > 5) return true;
            if (e.button.down) mouse_key[e.button.button] = g_captured || capture_mouse();
            if (mouse_key[e.button.button]) v.type = Ev::KEY, v.down = e.button.down, v.name = kButtons[e.button.button];
            else if (e.button.button != SDL_BUTTON_LEFT || !mouse(e.button.down, e.button.x, e.button.y)) return true;
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (e.motion.which == SDL_TOUCH_MOUSEID) return true;
            if (g_captured) v.type = Ev::MOUSE, v.x = e.motion.xrel, v.y = e.motion.yrel;
            else if (!mouse(-1, e.motion.x, e.motion.y)) return true;
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (e.wheel.y == 0) return true;
            v.type = Ev::KEY, v.down = 1, v.name = e.wheel.y > 0 ? "Wheel Up" : "Wheel Down";
            break;
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
        case SDL_EVENT_FINGER_MOTION:
            v.id = 1 + (int)(e.tfinger.fingerID % 8);
            v.down = e.type == SDL_EVENT_FINGER_DOWN ? 1 : e.type == SDL_EVENT_FINGER_MOTION ? -1 : 0;
            v.x = e.tfinger.x, v.y = e.tfinger.y;
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            if (e.key.repeat && !(kb_visible() && e.key.scancode == SDL_SCANCODE_BACKSPACE)) return true;
            v.type = Ev::KEY;
            v.down = e.key.down;
            v.name = SDL_GetScancodeName(e.key.scancode);   // por posición: WASD vale en cualquier teclado
            v.id = (int)e.key.key;
            break;
        case SDL_EVENT_TEXT_INPUT:
            v.type = Ev::TEXT;
            v.name = e.text.text;
            break;
        case SDL_EVENT_GAMEPAD_ADDED: SDL_OpenGamepad(e.gdevice.which); note_pads(); return true;
        case SDL_EVENT_GAMEPAD_REMOVED: note_pads(); return false;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
            v.type = Ev::PAD;
            v.down = e.gbutton.down;
            v.name = SDL_GetGamepadStringForButton((SDL_GamepadButton)e.gbutton.button);
            break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            v.type = Ev::AXIS;
            v.name = SDL_GetGamepadStringForAxis((SDL_GamepadAxis)e.gaxis.axis);
            v.x = std::max(-1.0f, (float)e.gaxis.value / 32767.0f);
            break;
        default: return false;
    }
    if (g_playing || g_origin < 0) return true;   // con un guion, el teclado y el ratón reales no cuentan
    record(v);
    apply(v);
    if (e.type == SDL_EVENT_MOUSE_WHEEL) v.down = 0, record(v), apply(v);   // la rueda no tiene evento de soltar
    return true;
}

void input_focus(bool on, bool scripted) {
    if (g_playing && !scripted) return;
    g_radio_focused = on;
    std::lock_guard l(g_in_mu);
    g_input_focused = on;
    if (on) return;
    f7_cancel_input();
    f7s.command = f7::count;
    sync_photo_mode();
    if (g_photo.active) clear_context_input();
    // Un gatillo retenido puede seguir enviando valores al recuperar el foco.
    if (g_release.object) {
        for (const std::string& bind : g_cfg.bindings(ControlContext::foot, false, "disparar")) {
            if (bind.empty()) continue;
            const char end = bind.back();
            const std::string axis = half_axis(end) ? bind.substr(0, bind.size() - 1) : bind;
            if (auto it = g_src.find(axis); it != g_src.end() && pad_value(it->second, end) > 0.3f)
                g_release.held_axes[axis] = end;
        }
    }
    g_src.clear(), g_press.clear(), g_weapon_steps = 0;
    g_view_steps = 0;
    cancel_release(false);
    g_mouse_x = g_mouse_y = 0;
}

// Jugando, el ratón es la cámara (capturado); con un menú, un aviso o "cursor" pulsado vuelve a ser el puntero.
static void update_capture() {
    bool want = false;
    {
        std::lock_guard l(g_in_mu);
        sync_photo_mode();
        if (!g_playing && g_input_focused && (SDL_GetWindowFlags(g_win) & SDL_WINDOW_INPUT_FOCUS) && activity().handle)
            want = g_photo.active ? photo_value("foto_cursor") == 0 : last_mode() != NONE && value("cursor") == 0 && !g_trade;
    }
    if (want == g_captured) return;
    if (!SDL_SetWindowRelativeMouseMode(g_win, want)) { log(std::string("ratón capturado: ") + SDL_GetError()); return; }
    g_captured = want;
    touch(0, 0, 0.5f, 0.5f);   // un botón pulsado al cambiar se queda sin su KEY_UP
    std::lock_guard l(g_in_mu);
    for (auto& [k, v] : g_src) if (k.rfind("K:Mouse", 0) == 0) v = 0;
    if (g_release.object) cancel_release(foot_fire_down());
}

void set_screen(SDL_Window* win, const Config& cfg) {
    // En Wayland no se cambia el modo del monitor: SDL amplía la imagen.
    SDL_DisplayMode m;
    const bool own = cfg.screen == FULLSCREEN && SDL_GetClosestFullscreenDisplayMode(SDL_GetDisplayForWindow(win), cfg.width, cfg.height, 0, false, &m);
    bool ok = SDL_SetWindowFullscreenMode(win, own ? &m : nullptr) && SDL_SetWindowFullscreen(win, cfg.screen != WINDOWED);
    if (ok && cfg.screen == WINDOWED) ok = SDL_SetWindowSize(win, cfg.width, cfg.height);
    log(std::string("ventana: modo ") + kScreenNames[cfg.screen] + (ok ? "" : std::string(": ") + SDL_GetError()));
}

int input_tick() {
    if (g_origin < 0) {
        if (!vk_frames()) return HOST_NONE;
        g_rec_start = g_origin = now_s();
    }
    // El teclado lo pide el hilo del juego; SDL_StartTextInput es del hilo principal.
    save_options_menu();
    if (g_screen_dirty.exchange(false)) {
        Config c;
        { std::lock_guard l(g_in_mu); c = g_cfg; }
        set_screen(g_win, c);
    }
    if (bool v = kb_visible(); v != SDL_TextInputActive(g_win)) v ? SDL_StartTextInput(g_win) : SDL_StopTextInput(g_win);
    int r = g_playing ? play() : HOST_NONE;
    if (rt::g_base && g_radio_fill.load()) {
        const bool running = g_radio_focused.load() && !no_control();
        radio::tick(running, is_radio_music(rd<uint32_t>(g::kRadioWanted)));
    }
    update_capture();
    drag_tick();
    pinch_tick();
    if (g_focus_request_set) { g_focus_request_set = false; return g_focus_request; }
    return r;
}

}  // namespace host

// Exercise the same event and simulation handlers as the port, without SDL,
// game code, a display or a save. The guest here is a checked byte buffer.
#include "f7_menu.hpp"
#include "target.hpp"
#include "radio/guest.hpp"
#include "radio/player.hpp"
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <utility>
#include <vector>

#define CHECK(x)                                                                                                                        \
    do {                                                                                                                                \
        if (!(x)) {                                                                                                                     \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #x);                                                                        \
            std::abort();                                                                                                               \
        }                                                                                                                               \
    } while (0)
namespace host::radio {
Source selected = Source::game;
int volume = -1, scans = 0, opens = 0;
bool active = false;
std::vector<Command> commands;
Display display() { return {"F7", "demo", 2}; }
void select(Source source, int level) { selected = source; volume = level; }
bool open_folder() { ++opens; return true; }
bool vehicle_radio_active() { return active; }
void control(Command command) { commands.push_back(command); }
void rescan() { ++scans; }
} // namespace host::radio
namespace host {
namespace {
constexpr uint64_t actor = 1;
namespace rt {
struct Ctx {
    uint64_t x[31]{}, sp = 0;
    float vr[32]{};
};
constexpr uint64_t g_base = 0;
template <class T> T lane(float value, int) { return value; }
template <class T> void set_scalar(float& value, T x) { value = x; }
void call(Ctx*, uint64_t);
std::array<unsigned char, 16384> bytes{};
template <class T> T ld(uint64_t at) {
    CHECK(at >= actor && at <= bytes.size() - sizeof(T));
    T x;
    std::memcpy(&x, &bytes[at], sizeof(T));
    return x;
}
template <class T> void st(uint64_t at, T v) {
    CHECK(at >= actor && at <= bytes.size() - sizeof(T));
    std::memcpy(&bytes[at], &v, sizeof(T));
}
} // namespace rt
enum Mode { NONE, FOOT, STICK, FLY, DRIVE };
constexpr const char* kModeName[] = {"none", "foot", "stick", "air", "drive"};
struct Ev {
    enum Type { TOUCH, KEY, BACK, TEXT, AXIS, PAD, MOUSE } type;
    int id, down;
    float x, y;
    std::string name;
};
std::recursive_mutex g_in_mu;
std::set<std::string> g_wait_release;
bool g_input_focused = true, g_trade = false, g_preview = false, paused = false, g_map = false;
struct {
    int dev = -1;
} g_capture;
struct {
    std::string path;
    host::radio::Settings radio;
} g_cfg;
bool g_dirty = false;
int g_source = 0, g_music_volume = 100;
struct {
    bool active() const { return false; }
} g_binding_prompt;
bool popup = false;
bool popup_open() { return popup; }
bool no_control() { return paused; }
bool f7_bound(const std::string&) { return false; }
bool kb_visible() { return false; }
bool drop_panel() { return false; }
void clear_context_input() {}
uint64_t clock_ms = 100;
uint64_t SDL_GetTicks() { return clock_ms; }
bool SDL_RenamePath(const char* src, const char* dst) {
    std::error_code ec;
    const auto path = [](std::string_view s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); };
    std::filesystem::rename(path(src), path(dst), ec);
    return !ec;
}
std::vector<int> taps;
void action_event(const Ev& e) {
    CHECK(e.name == "back");
    taps.push_back(e.down);
}
using HelpLines = std::vector<std::pair<std::string, std::string>>;
HelpLines drawn;
void draw_help_lines(rt::Ctx*, const HelpLines& lines, float) { drawn = lines; }
std::map<uint64_t, int> globals;
template <class T> T rd(uint64_t at) { return static_cast<T>(globals[at]); }
template <class T> void wr(uint64_t at, T v) { globals[at] = v; }
uint64_t player_object() { return actor; }
constexpr uint64_t ammo_base = actor + g::oRocketAmmo - 2;
constexpr uint64_t slot7_state = ammo_base + 12 * sizeof(int16_t);
bool slot7_available = false;
int bad_slot = 0;
int ask(rt::Ctx*, uint64_t fn, uint64_t, uint64_t slot) {
    CHECK(fn == g::fnAmmo && slot >= 1 && slot <= 11);
    constexpr int index[] = {-1, 8, 0, 2, 3, 4, 1, 5, 6, 7, 9, 10};
    if ((int)slot == bad_slot) return -1;
    if (slot == 7 && slot7_available) return 1;
    return rt::ld<int16_t>(ammo_base + 2 * index[slot]);
}
#include "f7.inc"
#include "f7_hooks.inc"

// Compile every adapter against the same signature the translated game expects.
#define F7_HOOK(name, ...) [[maybe_unused]] bool (*const hook_##name)(rt::Ctx*) = __VA_ARGS__;
#include "f7_bindings.inc"
#undef F7_HOOK

bool allow_storm = false;
void rt::call(Ctx* c, uint64_t address) {
    if (address == g::fnF7Sky) {
        CHECK(!f7_sky(c)); // wrapper re-entry must reach the engine
        CHECK(rd<uint32_t>(g::kF7SkyClock) == 6 * f7::hour);
        c->x[1] = sizeof(rt::bytes) / 2;
        CHECK(f7_forecast(c));
        f7_rain(c);
    } else if (address == g::fnF7Forecast) {
        CHECK(!f7_forecast(c));
    } else {
        CHECK(address == g::fnF7Storm && !f7_storm(c));
        c->x[19] = actor;
        CHECK(f7_storm_gate(c));
        CHECK(rd<int>(g::kF7StormDelay) == 0);
        f7_storm_weather(c);
        CHECK(c->x[0] == 4);
        if (allow_storm) wr<uint8_t>(g::kF7StormActive, 1);
    }
}

void sky_and_damage() {
    rt::Ctx context{};
    f7_select(f7::reset, 1);
    f7_begin(&context, FOOT, actor);
    CHECK(!f7_sky(&context));
    globals[g::kF7SkyClock] = 130;
    f7s.ui.settings[f7::weather] = 4;
    f7_select(f7::daylight, 1);
    CHECK(f7_sky(&context));
    CHECK(globals[g::kF7SkyClock] == 130 && context.vr[0] > .9f);
    CHECK(rt::ld<float>(context.x[1]) == f7::forecasts[4][0]);
    CHECK(!f7_forecast(&context));
    f7_select(f7::event, 1);
    f7_select(f7::start_event, 1);
    CHECK(f7s.events.sample(f7s.ui, 0, clock_ms + 5000).preset == 2);
    CHECK(f7s.events.sample(f7s.ui, 0, clock_ms + 85000).preset == 1);
    CHECK(f7s.events.sample(f7s.ui, 0, clock_ms + 90000).preset == 4 && !f7s.events.active);
    f7_select(f7::natural, 1);
    CHECK(!f7_sky(&context));
    globals[g::kF7StormDelay] = 77;
    globals[g::kF7StormForecast] = 32;
    f7_select(f7::tornado, 1);
    CHECK(f7_storm(&context));
    CHECK(globals[g::kF7StormDelay] == 77 && globals[g::kF7StormForecast] == 32);
    allow_storm = true;
    f7_select(f7::tornado, 1);
    CHECK(f7_storm(&context) && !f7_storm(&context));
    CHECK(globals[g::kF7StormActive] && globals[g::kF7StormForecast] == 32);
    rt::st<int16_t>(actor + g::oF7HP, 100);
    context.x[0] = actor;
    CHECK(!f7_impact(&context, true));
    f7_select(f7::protection, 1);
    CHECK(f7_impact(&context, true) && !context.x[0]);
    context.x[22] = actor;
    context.vr[0] = 1;
    f7_explosion(&context);
    CHECK(!context.vr[0]);
    constexpr uint64_t other = 4096, projectile = 8192, type = 12288;
    context.x[22] = other;
    context.vr[0] = 1;
    f7_explosion(&context);
    CHECK(context.vr[0] == 1);
    context.x[20] = actor;
    context.x[21] = 300;
    f7_shot(&context, true);
    CHECK(!context.x[21]);
    f7_select(f7::lethal, 1);
    context.x[20] = other;
    context.x[27] = projectile;
    context.x[21] = 300;
    rt::st<int16_t>(other + g::oF7HP, 48);
    rt::st<uint64_t>(other + g::oType, type);
    rt::st<uint8_t>(type + g::tKind, g::kPerson);
    rt::st<uint8_t>(projectile + g::oF7Owner, 2);
    f7_shot(&context, true);
    CHECK(context.x[21] == 300);
    globals[g::kPlayer] = 2;
    f7_shot(&context, true);
    CHECK(context.x[21] == (48 << 8));
    context.sp = type + 512;
    context.x[19] = 300;
    rt::st<uint64_t>(context.sp + g::oF7ShotStack, projectile);
    f7_shot(&context, false);
    CHECK(context.x[19] == (48 << 8));
}

void controls() {
    auto event = [](Ev::Type t, const char* name, int down) { return f7_event({t, 0, down, 0, 0, name}); };
    auto key = [&](const char* name) {
        CHECK(event(Ev::KEY, name, 1));
        CHECK(event(Ev::KEY, name, 0));
    };
    g_cfg.path = "/dev/null";
    f7_init();
    CHECK(!event(Ev::KEY, "F7", 1));
    f7_begin(nullptr, FOOT, actor);
    CHECK(event(Ev::PAD, "back", 1));
    clock_ms += 499;
    f7_begin(nullptr, FOOT, actor);
    CHECK(event(Ev::PAD, "back", 0));
    CHECK((taps == std::vector<int>{1, 0}) && !f7s.ui.open);
    CHECK(event(Ev::PAD, "back", 1));
    clock_ms += 500;
    f7_begin(nullptr, FOOT, actor);
    CHECK(event(Ev::PAD, "back", 0));
    CHECK(taps.size() == 2 && f7s.ui.open);
    key("F7");
    CHECK(event(Ev::PAD, "back", 1));
    clock_ms += 550;
    g_map = true;
    f7_begin(nullptr, FOOT, actor);
    g_map = false;
    CHECK(event(Ev::PAD, "back", 0) && !f7s.ui.open && taps.size() == 2);
    CHECK(event(Ev::PAD, "back", 1));
    clock_ms += 500;
    CHECK(event(Ev::PAD, "back", 0) && f7s.ui.open && taps.size() == 2);
    key("Up");
    CHECK(f7s.ui.row == f7::coins && f7s.ui.value(f7::coins));
    key("Return");
    CHECK(!f7s.ui.value(f7::coins));
    key("Return");
    key("Down");
    key("Right");
    CHECK(f7s.ui.row == f7::repair);
    CHECK(event(Ev::PAD, "dpdown", 1));
    CHECK(event(Ev::PAD, "dpdown", 1)); // one step per press
    CHECK(event(Ev::PAD, "dpdown", 0));
    CHECK(f7s.ui.row == f7::engine);
    key("Backspace");
    CHECK(f7s.ui.value(f7::engine) == 3);
    key("Return");
    CHECK(!f7s.ui.value(f7::engine));
    key("Left");
    key("Left");
    key("Down");
    key("Return");
    f7_draw(nullptr);
    CHECK(drawn.at(0).second == "Preferencias");
    key("Down");
    key("Return");
    CHECK(!f7s.ui.value(f7::language));
    CHECK(event(Ev::PAD, "b", 1) && !f7s.ui.open);
    CHECK(event(Ev::KEY, "F7", 1) && f7s.ui.open);
    // UP owns the popup buttons even if the simulation has not paused yet.
    popup = true;
    CHECK(!event(Ev::PAD, "a", 1) && !f7s.ui.open);
    CHECK(!event(Ev::KEY, "F7", 1) && !f7s.ui.open);
    popup = false;
    CHECK(event(Ev::KEY, "F7", 1) && f7s.ui.open);
    paused = true;
    CHECK(!event(Ev::KEY, "F7", 1) && !f7s.ui.open);
    paused = false;
}
void profile_controls() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("f7-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fs::create_directory(root));
    const auto path = (root / "port.toml").u8string();
    g_cfg.path.assign(path.begin(), path.end());
    f7s = {};
    f7_init();
    f7_begin(nullptr, FOOT, actor);
    auto press = [](const char* name, Ev::Type type = Ev::KEY) {
        CHECK(f7_event({type, 0, 1, 0, 0, name}));
        CHECK(f7_event({type, 0, 0, 0, 0, name}));
    };
    press("F7");
    press("F");
    press("Home");
    press("Return");
    CHECK(f7s.ui.value(f7::health) == 1);
    press("Right");
    CHECK(f7s.ui.row == f7::profile_slot);
    press("Down");
    press("Return");
    press("F"); press("A"); press("S"); press("T");
    press("Return");
    CHECK(f7s.profiles.valid && f7s.profiles.name == "FAST" && f7s.ui.pins.size() == 1);
    press("Return"); press("C"); press("Escape");
    CHECK(f7s.profiles.name == "FAST" && f7s.ui.open && !f7s.profiles.editing);
    press("Home");
    press("a", Ev::PAD);
    press("y", Ev::PAD);
    CHECK(f7s.ui.pins.empty() && f7s.ui.row == f7::count);
    press("dpright", Ev::PAD);
    press("x", Ev::PAD);
    CHECK(!f7s.profiles.valid && f7s.profiles.slot == 6);
    press("a", Ev::PAD);
    press("Down"); press("Down");
    f7_draw(nullptr);
    CHECK(drawn.at(5).first == "Health" && drawn.at(5).second == "Full");
    f7s.events = {2, clock_ms};
    f7s.command = f7::brake;
    press("Return");
    CHECK(f7s.ui.value(f7::health) == 1 && f7s.ui.pins.size() == 1);
    CHECK(f7s.profiles.undo && !f7s.events.active && f7s.command == f7::count);
    f7_select(f7::auto_backups, 1);
    f7s = {};
    f7_init();
    CHECK(f7s.ui.backup_index == 1 && f7s.ui.pins.size() == 1 && f7s.profiles.undo);
    f7_select(f7::profile_undo, 1);
    CHECK(f7s.ui.value(f7::health) == 2 && f7s.ui.pins.empty() && f7s.ui.backup_index == 1);
    std::ofstream(root / "Profiles/1.f7") << "F7-PROFILE-1\nFAST\nF7-UP-3 0 2";
    f7_select(f7::profile_load, 1);
    CHECK(f7s.ui.value(f7::health) == 2 && !f7s.profiles.valid);
    std::ofstream(root / "auto-backups.txt") << "3garbage";
    f7s = {};
    f7_init();
    CHECK(f7s.ui.backup_index == 0);
    f7s.safe = true;
    CHECK(!f7_event({Ev::KEY, 0, 1, 0, 0, "F7"}) && !f7_save());
    fs::remove_all(root);
    f7s = {};
    g_cfg.path.clear();
    std::puts("F7: profile preview, save, reload, undo, corrupt data and backup policy OK");
}
void options() {
    f7::State s, t;
    CHECK(s.value(f7::coins) && !s.value(f7::health));
    // V1 had no coin field. Keep the original positions of later preferences.
    std::istringstream legacy("F7-UP-1 0 0 1 2 1 0 0 0 0 1 1 3 0 0 0 0 0 3 3 3 2 2 2 2 0 0 0 0 0 0 1 1 0 0");
    CHECK(t.load(legacy) && t.value(f7::coins) && t.value(f7::cooldown) && t.value(f7::repair) == 1);
    CHECK(t.value(f7::engine) == 3 && t.value(f7::quality) == 3 && t.value(f7::diagnostics) && t.value(f7::language));
    t.change(f7::coins, 1);
    CHECK(!t.value(f7::coins));
    std::istringstream v2("F7-UP-2 0 0 1 2 1 0 0 0 0 1 0 1 3 0 0 0 0 0 3 3 3 2 2 2 2 0 0 0 0 0 0 1 1 0 0");
    CHECK(t.load(v2) && !t.value(f7::anti_ragdoll) && !t.value(f7::coins) && t.value(f7::engine) == 3 && t.value(f7::language));
    t.change(f7::anti_ragdoll, 1);
    std::stringstream saved;
    t.save(saved);
    CHECK(saved.str() == "F7-UP-3 0 0 1 2 1 0 0 0 0 1 1 0 1 3 0 0 0 0 0 3 3 3 2 2 2 2 0 0 0 0 0 0 1 1 0 0\n");
    CHECK(s.load(saved) && s.settings == t.settings && !s.value(f7::coins));
    s.change(f7::reset, 1);
    CHECK(s.settings == f7::State{}.settings && s.value(f7::coins));
    std::stringstream io;
    for (int i = 0; i < f7::count; i++)
        s.change((f7::Option)i, -1);
    s.change(f7::language, 1);
    s.change(f7::speed, 1);
    s.save(io);
    CHECK(t.load(io) && t.settings == s.settings);
    for (auto str : {"invalid", "F7-UP-1 0 0", "F7-UP-1 -1", "F7-UP-1 0 0 4", "F7-UP-2 0 0", "F7-UP-2 0 0 0 0 0 0 0 0 0 0 2"}) {
        std::istringstream invalid(str);
        CHECK(!t.load(invalid) && t.settings == s.settings);
    }
    constexpr uint64_t fields[] = {g::kGfxAuto,  g::kGfxScreen, g::kGfxShadows, g::kGfxReflect,
                                   g::kGfxLamps, g::kGfxFog,    g::kGfxPath,    g::kGfxHdr};
    for (auto at : fields)
        globals[at] = 1;
    const auto original = globals;
    f7_select(f7::quality, -1);
    f7_begin(nullptr, FOOT, actor);
    CHECK(!globals[g::kGfxAuto] && globals[g::kGfxShadows] == 2 && !globals[g::kGfxPath]);
    f7_select(f7::tracing, 1);
    f7_begin(nullptr, FOOT, actor);
    CHECK(globals[g::kGfxPath] == 1);
    f7_select(f7::reset, 1);
    f7_begin(nullptr, FOOT, actor);
    CHECK(globals == original && !f7s.original);
}
void native_coins() {
    rt::Ctx c{};
    globals[g::kF7ProfileCoins] = 0;
    globals[g::kF7SessionMode] = 0;
    globals[g::kF7ProfileActive] = 0;
    CHECK(!f7_coin<8>(&c) && !c.x[8]);
    globals[g::kF7ProfileActive] = 1;
    const auto profile = globals;
    c.x[10] = 57;
    CHECK((!f7_coin<8, true>(&c)) && c.x[8] == 1 && !c.x[9]);
    CHECK(!f7_coin<9>(&c) && c.x[9] == 1);
    CHECK(!f7_coin<12>(&c) && c.x[12] == 1 && c.x[10] == 57);
    CHECK(globals == profile);
    globals[g::kF7SessionMode] = 2;
    c.x[8] = 0;
    CHECK(!f7_coin<8>(&c) && !c.x[8]);
    globals[g::kF7SessionMode] = 1;
    CHECK(!f7_coin<8>(&c) && c.x[8] == 1);
    f7_select(f7::coins, 1);
    c.x[8] = 0;
    CHECK(!f7_coin<8>(&c) && !c.x[8]);
    globals[g::kF7ProfileCoins] = 1;
    c.x[8] = 1;
    CHECK(!f7_coin<8>(&c) && c.x[8] == 1);
    f7_select(f7::coins, 1);
}
void player() {
    constexpr auto hp = actor + g::oWeapon - 4;
    rt::st<int32_t>(slot7_state, -1);
    rt::st<int16_t>(hp, 25);
    rt::st<int16_t>(actor + g::oF7MaxHP, 125);
    rt::st<int16_t>(actor + g::oWeaponDelay, -2);
    const auto original = rt::bytes;
    f7_begin(nullptr, FOOT, actor);
    CHECK(original == rt::bytes);
    f7_select(f7::heal, 1);
    clock_ms += 1201;
    f7_begin(nullptr, FOOT, actor);
    CHECK(original == rt::bytes);
    f7_select(f7::health, 1);
    f7_select(f7::cooldown, 1);
    f7_begin(nullptr, NONE, 0);
    CHECK(original == rt::bytes);
    rt::st<uint64_t>(actor + g::oVehicle, actor);
    f7_begin(nullptr, FOOT, actor);
    CHECK(rt::ld<int16_t>(hp) == 25);
    rt::st<uint64_t>(actor + g::oVehicle, 0);
    f7_begin(nullptr, FOOT, actor);
    CHECK(rt::ld<int16_t>(hp) == 125 && !rt::ld<int16_t>(actor + g::oWeaponDelay));
    // Preserve the wind-up, including both stages of a remote charge.
    const auto delay = actor + g::oWeaponDelay, secondary = actor + g::oF7Delay;
    auto check_delay = [&](int weapon, int16_t now, bool preserve) {
        rt::st<int32_t>(actor + g::oWeapon, weapon);
        rt::st<int16_t>(delay, now);
        rt::st<int16_t>(secondary, -160);
        f7_begin(nullptr, FOOT, actor);
        CHECK(rt::ld<int16_t>(delay) == (preserve ? now : 0));
        CHECK(rt::ld<int16_t>(secondary) == (preserve ? -160 : 0));
    };
    check_delay(0, -71, true);
    check_delay(0, -70, false);
    check_delay(3, -63, true);
    check_delay(3, -62, false);
    check_delay(g::kReleaseB, -91, true);
    check_delay(g::kReleaseB, -90, true);
    check_delay(g::kReleaseB, -41, true);
    check_delay(g::kReleaseB, -40, false);
    check_delay(13, -160, false);
    check_delay(g::kReleaseA, -250, false);
    rt::st<int16_t>(delay, 30);
    rt::st<int16_t>(secondary, 12);
    f7_begin(nullptr, FOOT, actor);
    CHECK(rt::ld<int16_t>(delay) == 30 && rt::ld<int16_t>(secondary) == 12);
    f7_select(f7::cooldown, 1);
    check_delay(13, -160, true);
    f7_select(f7::cooldown, 1);
    rt::st<int32_t>(actor + g::oWeapon, 0);
    rt::st<int16_t>(delay, 0);
    rt::st<int16_t>(secondary, 0);
    rt::st<int16_t>(hp, 0);
    f7_begin(nullptr, FOOT, actor);
    CHECK(!rt::ld<int16_t>(hp));
    rt::st<int16_t>(hp, 15);
    f7_select(f7::health, 1);
    clock_ms += 1000;
    f7_begin(nullptr, FOOT, actor);
    CHECK(rt::ld<int16_t>(hp) == 20);
    CHECK(f7_event({Ev::KEY, 0, 1, 0, 0, "F8"}));
    f7_begin(nullptr, FOOT, actor);
    CHECK(rt::ld<int16_t>(hp) == 125);
    rt::st<int16_t>(actor + g::oF7MaxHP, 800);
    rt::st<int16_t>(hp, 650);
    f7_select(f7::heal, 1);
    f7_begin(nullptr, FOOT, actor);
    CHECK(rt::ld<int16_t>(hp) == 800);
    for (int i = 0; i < 11; i++)
        rt::st<int16_t>(ammo_base + 2 * i, i);
    const auto before = rt::bytes;
    bad_slot = 11;
    f7_select(f7::ammo, 1);
    f7_begin(nullptr, FOOT, actor);
    CHECK(before == rt::bytes && !f7s.ui.value(f7::ammo));
    bad_slot = 0;
    // A normal slot still needs an exact count, even when the HUD says 1.
    constexpr auto reserve7 = ammo_base + 5 * sizeof(int16_t);
    rt::st<int16_t>(reserve7, 49);
    slot7_available = true;
    auto unchanged = rt::bytes;
    f7_select(f7::arsenal, 1);
    f7_begin(nullptr, FOOT, actor);
    CHECK(rt::bytes == unchanged);
    // With the alternate action active the HUD indicates availability.
    // Check both commands and make sure the action itself stays intact.
    rt::st<int32_t>(slot7_state, 0);
    f7_select(f7::refill, 1);
    f7_begin(nullptr, FOOT, actor);
    CHECK(rt::ld<int16_t>(reserve7) == 50 && !rt::ld<int16_t>(ammo_base));
    CHECK(rt::ld<int32_t>(slot7_state) == 0);
    rt::st<int16_t>(reserve7, 0);
    f7_select(f7::arsenal, 1);
    f7_begin(nullptr, FOOT, actor);
    CHECK(rt::ld<int16_t>(reserve7) == 50 && rt::ld<int16_t>(ammo_base) == 250);
    rt::st<int16_t>(reserve7, 49);
    f7_select(f7::ammo, 1);
    f7_begin(nullptr, FOOT, actor);
    CHECK(f7s.ui.value(f7::ammo) && rt::ld<int16_t>(reserve7) == 50);
    f7_select(f7::ammo, 1);
    slot7_available = false;
    rt::st<int32_t>(slot7_state, -1);
    rt::st<int16_t>(ammo_base, 0);
    rt::st<int16_t>(ammo_base + 2, 1);
    f7_select(f7::ammo, 1);
    f7_begin(nullptr, FOOT, actor);
    CHECK(!rt::ld<int16_t>(ammo_base) && rt::ld<int16_t>(ammo_base + 2) == 100);
    f7_select(f7::arsenal, 1);
    f7_begin(nullptr, FOOT, actor);
    CHECK(rt::ld<int16_t>(ammo_base) == 250);
    f7_select(f7::ammo, 1);
    f7_select(f7::recover, 1);
    rt::st<int16_t>(ammo_base, 45);
    f7_begin(nullptr, FOOT, actor);
    rt::st<int16_t>(hp, 0);
    f7_begin(nullptr, FOOT, actor);
    rt::st<int16_t>(ammo_base, 0);
    rt::st<int16_t>(ammo_base + 2, 240);
    rt::st<int16_t>(hp, 125);
    f7_begin(nullptr, FOOT, actor);
    CHECK(rt::ld<int16_t>(ammo_base) == 45 && rt::ld<int16_t>(ammo_base + 2) == 240);
    rt::st<int16_t>(hp, 0);
    f7_begin(nullptr, FOOT, actor);
    clock_ms += 45001;
    rt::st<int16_t>(ammo_base, 0);
    rt::st<int16_t>(hp, 125);
    f7_begin(nullptr, FOOT, actor);
    CHECK(!rt::ld<int16_t>(ammo_base));
    globals[g::kPedal] = -128;
    f7_select(f7::speed, 1);
    f7_move(FOOT, actor, 1);
    CHECK(globals[g::kPedal] == -192);
    f7_select(f7::reset, 1);
}
void vehicle() {
    constexpr auto v = actor + g::oRocketVelocity, hp = actor + g::oWeapon - 4;
    rt::st<float>(v, 0.3f);
    rt::st<float>(v + 4, 4);
    rt::st<float>(v + 8, 0.4f);
    rt::st<int16_t>(hp, 60);
    rt::st<int16_t>(hp + 2, 300);
    f7_select(f7::heal, 1);
    f7_begin(nullptr, DRIVE, actor);
    CHECK(rt::ld<int16_t>(hp) == 60); // request belonged to the previous actor context
    f7_select(f7::repair, 1);
    f7_begin(nullptr, DRIVE, actor);
    CHECK(rt::ld<int16_t>(hp) == 300);
    // A mission vehicle can have more HP than the base value. Keep its
    // observed maximum, then forget it when the actor changes.
    rt::st<int16_t>(hp + 2, 0);
    rt::st<int16_t>(hp, 500);
    f7_begin(nullptr, DRIVE, actor);
    rt::st<int16_t>(hp, 415);
    f7_begin(nullptr, DRIVE, actor);
    CHECK(rt::ld<int16_t>(hp) == 500);
    f7_begin(nullptr, NONE, 0);
    rt::st<int16_t>(hp, 125);
    rt::st<int16_t>(hp + 2, 300);
    f7_begin(nullptr, DRIVE, actor);
    CHECK(rt::ld<int16_t>(hp) == 300);
    rt::st<int16_t>(hp, 0);
    f7_begin(nullptr, DRIVE, actor);
    CHECK(!rt::ld<int16_t>(hp));
    rt::st<int16_t>(hp, 300);
    globals[g::kTicks] = 2;
    f7_select(f7::engine, 1);
    f7_move(DRIVE, actor, 1);
    CHECK(rt::ld<float>(v) == 0.3f);
    rt::st<float>(v, 0.31f);
    f7_move(DRIVE, actor, 1);
    CHECK(rt::ld<float>(v) > 0.31f && rt::ld<float>(v + 8) > 0.4f);
    rt::st<float>(v, 0.4f);
    f7_move(DRIVE, actor, 0);
    CHECK(rt::ld<float>(v) == 0.4f);
    f7_select(f7::brake, 1);
    f7_begin(nullptr, DRIVE, actor);
    CHECK(!rt::ld<float>(v) && !rt::ld<float>(v + 8) && rt::ld<float>(v + 4) == 4);
    f7::Boost boost;
    float x = 1.31f, z = 0;
    CHECK(!boost.apply(x, z, 1, .05f, 3));
    x = 1.33f;
    CHECK(boost.apply(x, z, 1, .05f, 3) && x * 60 <= 80.001f);
    CHECK(!boost.apply(x, z, 1, .5f, 3));
}
void anti_ragdoll() {
    f7s = {};
    globals[g::kF7SessionMode] = 0;
    rt::st<int16_t>(actor + g::oF7HP, 100);
    rt::st<uint64_t>(actor + g::oVehicle, 0);
    f7_begin(nullptr, FOOT, actor);
    CHECK(!f7_prevent_fall(actor, false));
    f7_select(f7::anti_ragdoll, 1);
    CHECK(f7_prevent_fall(actor, false) && !f7_protected(actor));
    rt::Ctx impact{};
    impact.x[23] = actor;
    CHECK(hook_f7_fall_spray(&impact) && !hook_f7_fall_driver(&impact));
    CHECK(!f7_prevent_fall(actor + 1, false) && !f7_prevent_fall(actor, true));
    paused = true;
    CHECK(!f7_prevent_fall(actor, false));
    paused = false;
    globals[g::kF7SessionMode] = 2;
    CHECK(!f7_prevent_fall(actor, false));
    globals[g::kF7SessionMode] = 0;
    rt::st<uint64_t>(actor + g::oVehicle, 42);
    CHECK(!f7_prevent_fall(actor, false));
    f7_begin(nullptr, DRIVE, actor);
    CHECK(f7_prevent_fall(actor, true) && !f7_prevent_fall(actor, false));
    impact.x[19] = actor;
    CHECK(hook_f7_fall_driver(&impact) && !hook_f7_fall_spray(&impact));
    rt::st<int16_t>(actor + g::oF7HP, 0);
    CHECK(!f7_prevent_fall(actor, true));
    f7_select(f7::anti_ragdoll, 1);
    rt::st<int16_t>(actor + g::oF7HP, 50);
    CHECK(!f7_prevent_fall(actor, true));
}
void radio_controls() {
    using namespace f7;
    f7s = {};
    f7_select(radio_folder, 1);
    f7_select(radio_refresh, 1);
    CHECK(radio::opens == 1 && !radio::scans && !g_dirty);
    f7_select(radio_source, 1);
    CHECK(radio::selected == radio::Source::folder && g_dirty && g_source == int(radio::selected));
    f7_select(radio_refresh, 1);
    f7_select(radio_volume, -1);
    CHECK(radio::scans == 1 && radio::volume == 90 && g_music_volume == 90);
    f7_select(radio_next, 1);
    CHECK(radio::commands.empty());
    radio::active = true;
    f7_select(radio_previous, 1);
    f7_select(radio_next, 1);
    f7_select(radio_toggle, 1);
    using C = radio::Command;
    CHECK((radio::commands == std::vector{C::previous, C::next, C::toggle}));
    HelpLines lines;
    radio_status(lines, f7s.ui, f7_radio_view(true));
    CHECK(lines.at(1).second == "2" && lines.back().second == "demo");
    f7_select(radio_source, -1);
    CHECK(radio::selected == radio::Source::game);
    // UP's own audio menu can change both settings between F7 frames.
    g_cfg.radio.source = radio::Source::local;
    g_cfg.radio.volume = 40;
    f7s.ui.open = true;
    f7s.ui.next_page(3);
    f7_draw(nullptr);
    CHECK(drawn.at(1).second == "Local music" && drawn.at(4).second == "40%");
    f7_select(radio_volume, 1);
    CHECK(g_music_volume == 50 && radio::volume == 50 && radio::selected == radio::Source::local);
    f7_select(radio_source, 1);
    CHECK(radio::selected == radio::Source::stations);
    f7_select(radio_previous, 1);
    CHECK(radio::commands.size() == 3);
    f7_select(radio_next, 1);
    CHECK(radio::commands.size() == 4 && radio::commands.back() == C::next);
}
} // namespace
} // namespace host
int main() {
    host::controls();
    host::options();
    host::native_coins();
    host::player();
    host::vehicle();
    host::sky_and_damage();
    host::anti_ragdoll();
    host::radio_controls();
    host::profile_controls();
    std::puts("F7: input, menu, settings, local coins, graphics, simulated actors, weather, damage, anti-ragdoll and radio OK");
}

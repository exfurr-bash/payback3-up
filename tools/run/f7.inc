// Loaded by input.cpp inside host's private namespace. All state is protected by
// g_in_mu. Only the simulation callbacks below touch the local actor.
struct F7Session {
    f7::State ui;
    f7::Boost boost;
    f7::Inventory inventory;
    f7::Events events;
    uint64_t storm_until = 0;
    uint64_t pulse = 0, boost_log = 0, fall_log = 0;
    uint64_t center_until = 0, actor = 0, generation = 0, requested = 0, until = 0, back_since = 0, notice_until = 0;
    Mode mode = NONE;
    int hp_peak = 0, coin_log = -1;
    f7::Option command = f7::count;
    std::string notice;
    std::optional<f7::Graphics> original;
    bool update_graphics = false, center = false, back_down = false;
    std::string config;
} f7s;

void f7_note(const std::string& message) {
    f7s.notice = message;
    f7s.notice_until = SDL_GetTicks() + 2200;
    if (f7s.ui.value(f7::diagnostics)) std::fprintf(stderr, "[F7] %s\n", message.c_str());
}
#include "f7_radio.inc"

void f7_init() {
    if (g_cfg.path.empty() || g_cfg.path == "/dev/null") return;
    f7s.config = g_cfg.path + ".f7";
    std::ifstream file(std::filesystem::path(std::u8string(f7s.config.begin(), f7s.config.end())));
    if (file && f7s.ui.load(file)) f7s.update_graphics = f7::custom_graphics(f7s.ui);
}
void f7_save() {
    if (f7s.config.empty()) return;
    const auto temp = f7s.config + ".tmp";
    std::ofstream out(std::filesystem::path(std::u8string(temp.begin(), temp.end())), std::ios::trunc);
    f7s.ui.save(out);
    out.close();
    if (!out || !SDL_RenamePath(temp.c_str(), f7s.config.c_str())) {
        std::remove(temp.c_str());
        f7_note(f7s.ui.tr("Could not save F7", "Erro ao salvar F7"));
    }
}
void f7_close() {
    f7s.ui.open = false;
    f7s.back_down = false;
    clear_context_input();
}
void f7_open() {
    f7_close();
    f7s.ui.open = true;
    f7s.notice.clear();
    if (f7s.ui.value(f7::diagnostics)) std::fprintf(stderr, "[F7] %s\n", kModeName[f7s.mode]);
}
void f7_select(f7::Option option, int direction) {
    using namespace f7;
    auto& s = f7s.ui;
    if (radio_row(option)) {
        f7_radio_select(option, direction);
        return;
    }
    if (option == f7::close) {
        f7_close();
        return;
    }
    if (option == start_event) {
        int next = s.value(event);
        if (!next && !f7s.events.active) {
            f7_note(s.tr("Select an event", "Escolha um evento"));
            return;
        }
        f7s.events = {f7s.events.active ? 0 : next, SDL_GetTicks()};
        f7_note(f7s.events.active ? s.tr("Event started", "Evento iniciado") : s.tr("Event stopped", "Evento encerrado"));
        return;
    }
    if (option == tornado) {
        f7s.storm_until = SDL_GetTicks() + 1500;
        f7_note(s.tr("Tornado requested", "Tornado solicitado"));
        return;
    }
    if (option == reset || option == natural || entries[option].last) {
        if (option == reset || option == natural || option == weather || option == daylight || option == event) f7s.events = {};
        if (option == reset || option == natural) f7s.storm_until = 0;
        s.change(option, direction);
        if ((option >= quality && option <= hdr) || option == reset) f7s.update_graphics = true;
        if (option == reset) {
            f7s.command = count;
            f7s.center = false;
            f7s.center_until = 0;
            f7s.boost.reset();
            f7s.inventory = {};
        }
        if (option == recover) f7s.inventory = {};
        if (s.value(diagnostics)) std::fprintf(stderr, "[F7] %s = %s\n", entries[option].en, s.label(option));
        f7_save();
        return;
    }
    if (((option == arsenal || option == refill) && f7s.mode != FOOT) || ((option == brake || option == center) && f7s.mode != DRIVE)) {
        f7_note((option == arsenal || option == refill) ? s.tr("On foot only", "Somente a pe")
                                                        : s.tr("Road vehicles only", "Somente em carros"));
        return;
    }
    f7s.command = option;
    f7s.requested = f7s.generation;
    f7s.until = SDL_GetTicks() + 1200;
}
bool f7_event(const Ev& e) {
    std::lock_guard<std::recursive_mutex> lock(g_in_mu);
    auto& s = f7s.ui;
    if (!g_input_focused || !f7s.actor || no_control() || kb_visible() || g_trade || g_map || drop_panel() || g_capture.dev >= 0 ||
        g_binding_prompt.active()) {
        if (s.open) f7_close();
        f7s.back_down = false;
        return false;
    }
    const bool key = e.type == Ev::KEY, pad = e.type == Ev::PAD;
    if (key && e.name == "F7") {
        if (e.down) {
            if (s.open)
                f7_close();
            else
                f7_open();
        }
        return true;
    }
    if (key && !s.open && (e.name == "F8" || e.name == "F9") && !f7_bound(e.name)) {
        if (e.down) f7_select(e.name == "F8" ? f7::heal : f7::brake, 1);
        return true;
    }
    if (pad && e.name == "back") {
        if (e.down) {
            if (s.open)
                f7_close();
            else {
                f7s.back_down = true;
                f7s.back_since = SDL_GetTicks();
            }
        } else if (std::exchange(f7s.back_down, false)) {
            if (SDL_GetTicks() - f7s.back_since >= 500) {
                f7_open();
                return true;
            }
            // Forward a short press through the existing, remappable input path.
            action_event({Ev::PAD, 0, 1, 0, 0, "back"});
            action_event(e);
        }
        return true;
    }
    if (!s.open) return false;
    if (e.type == Ev::BACK) {
        f7_close();
        return true;
    }
    if (e.type == Ev::AXIS) {
        if (std::fabs(e.x) > .15f)
            g_wait_release.insert(e.name);
        else
            g_wait_release.erase(e.name);
        return true;
    }
    if (e.type == Ev::TOUCH) return e.down != 0; // allow release of an existing touch
    if (!key && !pad) return true;
    const std::string src = (key ? "K:" : "P:") + e.name;
    if (!e.down) {
        g_wait_release.erase(src);
        return true;
    }
    if (!g_wait_release.insert(src).second) return true;
    const auto& k = e.name;
    if (k == "Escape" || k == "b" || k == "start")
        f7_close();
    else if (k == "Up" || k == "dpup" || k == "Wheel Up")
        s.next_row(-1);
    else if (k == "Down" || k == "dpdown" || k == "Wheel Down")
        s.next_row(1);
    else if (k == "Left" || k == "dpleft" || k == "leftshoulder")
        s.next_page(-1);
    else if (k == "Right" || k == "dpright" || k == "rightshoulder" || k == "Tab")
        s.next_page(1);
    else if (k == "Return" || k == "Keypad Enter" || k == "Space" || k == "a" || k == "Mouse Left")
        f7_select((f7::Option)s.row, 1);
    else if ((k == "Backspace" || k == "x") && (f7::entries[s.row].last || s.row == f7::radio_source || s.row == f7::radio_volume))
        f7_select((f7::Option)s.row, -1);
    return true;
}
void f7_draw(rt::Ctx* c) {
    std::lock_guard<std::recursive_mutex> lock(g_in_mu);
    const auto& s = f7s.ui;
    if (g_preview || no_control()) return;
    if (!s.open) {
        if (SDL_GetTicks() < f7s.notice_until) draw_help_lines(c, {{"F7", f7s.notice}}, 1);
        return;
    }
    HelpLines lines;
    lines.emplace_back("F7   " + std::to_string(s.page + 1) + "/" + std::to_string(f7::page_count),
                       f7::titles[s.page][s.value(f7::language)]);
    for (int i = f7::pages[s.page]; i < f7::pages[s.page + 1]; i++) {
        const auto& item = f7::entries[i];
        std::string prefix = i == s.row ? ">  " : "    ";
        std::string text = s.tr(item.en, item.pt);
        if (i == f7::heal && f7s.mode != FOOT) text = s.tr("Repair now", "Reparar agora");
        lines.emplace_back(prefix + text, f7::radio_row(i) ? f7_radio_label((f7::Option)i) : s.label((f7::Option)i));
    }
    if (f7::radio_row(s.row)) f7_radio_status(lines);
    if (f7s.events.active && s.row >= f7::weather && s.row < f7::diagnostics) {
        const auto elapsed = SDL_GetTicks() - f7s.events.since;
        const auto duration = f7::durations[f7s.events.active];
        if (elapsed < duration)
            lines.emplace_back(s.tr("Event remaining", "Tempo restante"), std::to_string((duration - elapsed + 999) / 1000) + " s");
    }
    if (SDL_GetTicks() < f7s.notice_until) lines.emplace_back(f7s.notice, "");
    lines.emplace_back(s.tr("Left/right: page", "Esq/dir: pagina"), "A / Enter");
    lines.emplace_back(s.tr("Close", "Fechar"), "B / Esc");
    draw_help_lines(c, lines, 1);
}

// Overrides are reversible and written only when requested. Never touch the
// scene scale, which belongs to UP's swapchain / resolution manager.
void f7_graphics() {
    if (!std::exchange(f7s.update_graphics, false)) return;
    constexpr uint64_t fields[] = {g::kGfxAuto,  g::kGfxScreen, g::kGfxShadows, g::kGfxReflect,
                                   g::kGfxLamps, g::kGfxFog,    g::kGfxPath,    g::kGfxHdr};
    if (!f7s.original) {
        if (!f7::custom_graphics(f7s.ui)) return;
        f7::Graphics current{};
        for (size_t i = 0; i < current.size(); i++)
            current[i] = rd<int32_t>(fields[i]);
        f7s.original = current;
    }
    const auto desired = f7::graphics(f7s.ui, *f7s.original);
    for (size_t i = 0; i < desired.size(); i++)
        wr<int32_t>(fields[i], desired[i]);
    if (!f7::custom_graphics(f7s.ui)) f7s.original.reset();
}

// The reserves start one signed short before the verified rocket count.
// The next aligned word selects the alternate action for slot 7. The HUD
// reports availability (1) in that state, not the number held in reserve.
// Only read the selector. Refills and recovery always use the actual counts.
struct F7AmmoFields {
    f7::Rounds reserves;
    int32_t alternate;
};
bool f7_inventory(rt::Ctx* c, uint64_t obj, bool all, bool fill) {
    constexpr auto start = g::oRocketAmmo - sizeof(int16_t);
    static_assert(start == g::oWeapon + sizeof(int32_t));
    constexpr size_t n = std::size(f7::slots);
    const auto pl = rd<uint32_t>(g::kPlayer);
    const bool alternate = rt::ld<int32_t>(obj + start + offsetof(F7AmmoFields, alternate)) != -1;
    f7::Rounds before{};
    for (size_t i = 0; i < n; i++) {
        before[i] = rt::ld<int16_t>(obj + start + i * sizeof(int16_t));
        const int reported = (int32_t)ask(c, g::fnAmmo, pl, (uint64_t)f7::slots[i]);
        const int expected = f7::slots[i] == 7 && alternate ? 1 : before[i];
        if (before[i] < 0 || reported != expected) {
            if (f7s.ui.value(f7::diagnostics))
                std::fprintf(stderr, "[F7] slot=%d stored=%d reported=%d\n", f7::slots[i], int(before[i]), reported);
            return false;
        }
    }
    if (obj != player_object()) return false;
    auto next = before;
    const bool track = f7s.ui.value(f7::recover);
    const auto now = SDL_GetTicks();
    if (track && f7s.inventory.restore(pl, now, next)) f7_note(f7s.ui.tr("Weapons restored", "Armas recuperadas"));
    for (size_t i = 0; i < n; i++) {
        if ((all || (fill && next[i])) && next[i] < f7::capacities[i]) next[i] = (int16_t)f7::capacities[i];
        if (next[i] > before[i]) rt::st<int16_t>(obj + start + i * sizeof(int16_t), next[i]);
    }
    if (track) f7s.inventory.remember(obj, pl, next);
    return true;
}

void f7_skip_recovery(uint64_t obj) {
    // In 3.0.6 the clock counts up through negative ticks. These attacks
    // fire when the clock crosses a marker. Skip only the recovery after it.
    constexpr int32_t knife = 0, grenades = 3, explosives = g::kReleaseB;
    const auto weapon = rt::ld<int32_t>(obj + g::oWeapon);
    const auto delay = rt::ld<int16_t>(obj + g::oWeaponDelay);
    if (weapon == knife && delay < -70) return;
    if (weapon == grenades && delay < -62) return;
    if (weapon == explosives && delay < -40) return; // preserve both -90 and -40
    if (delay < 0) rt::st<int16_t>(obj + g::oWeaponDelay, 0);
    if (rt::ld<int16_t>(obj + g::oF7Delay) < 0) rt::st<int16_t>(obj + g::oF7Delay, 0);
}

void f7_begin(rt::Ctx* c, Mode mode, uint64_t obj) {
    using namespace f7;
    auto& s = f7s.ui;
    if (g_preview || mode == NONE || !obj) {
        mode = NONE;
        obj = 0;
    }
    const bool entered = obj != f7s.actor || mode != f7s.mode;
    if (entered) {
        f7s.hp_peak = 0;
        f7s.pulse = SDL_GetTicks();
        f7s.storm_until = 0;
        if (s.value(diagnostics)) std::fprintf(stderr, "[F7] mode=%s\n", kModeName[mode]);
        f7s.actor = obj;
        f7s.mode = mode;
        f7s.generation++;
        f7s.boost.reset();
        f7s.center = false;
        f7s.center_until = 0;
        if (s.open) f7_close();
        f7s.back_down = false;
    }
    if (!obj || !g_input_focused) return;
    if (s.open && (g_trade || g_map || drop_panel() || kb_visible())) f7_close();
    if (f7s.back_down && SDL_GetTicks() - f7s.back_since >= 500) f7_open();
    f7_graphics();
    const auto cmd = std::exchange(f7s.command, count);
    const bool valid = cmd != count && SDL_GetTicks() <= f7s.until && f7s.requested == f7s.generation;
    if (cmd != count && !valid) f7_note(s.tr("Request canceled", "Pedido cancelado"));
    const bool foot = mode == FOOT;
    const bool seated = foot && rt::ld<uint64_t>(obj + g::oVehicle);
    if (seated && valid && (cmd == heal || cmd == arsenal || cmd == refill)) f7_note(s.tr("Exit vehicle first", "Saia do veiculo"));
    if (valid && cmd == center && mode == DRIVE) f7s.center = true;
    if (valid && cmd == brake && mode == DRIVE) {
        rt::st<float>(obj + g::oRocketVelocity, 0);
        rt::st<float>(obj + g::oRocketVelocity + 2 * sizeof(float), 0);
        f7s.boost.reset();
        f7_note(s.tr("Stopped", "Freio aplicado"));
    }
    // Compatibility with the F7 actor layout: current/max HP immediately
    // precede the equipped weapon. Do not revive, overfill or edit passengers.
    if (seated) return;
    const auto now = SDL_GetTicks();
    if (f7s.storm_until && SDL_GetTicks() > f7s.storm_until) {
        f7s.storm_until = 0;
        f7_note(s.tr("Tornado unavailable", "Tornado indisponivel"));
    }
    const int guard = s.value(protection);
    const int level = (guard == 1 || guard == (foot ? 2 : 3)) ? 1 : s.value(foot ? health : repair);
    const bool manual = valid && cmd == heal;
    const bool stock = valid && (cmd == arsenal || cmd == refill);
    const bool weapons = foot && (s.value(ammo) || s.value(recover) || stock);
    {
        constexpr auto at = g::oF7HP;
        const auto hp = rt::ld<int16_t>(obj + at), cap = rt::ld<int16_t>(obj + g::oF7MaxHP);
        if (s.value(diagnostics) && (entered || manual))
            std::fprintf(stderr, "[F7] hp=%d cap=%d peak=%d\n", int(hp), int(cap), f7s.hp_peak);
        if (hp <= 0) {
            f7s.hp_peak = 0;
            if (foot && s.value(recover)) f7s.inventory.died(obj, rd<uint32_t>(g::kPlayer), now);
            if (manual || stock) f7_note(s.tr("Unavailable", "Indisponivel"));
            return;
        }
        // The first mission reports a player maximum but a zero maximum for
        // the truck. Track the peak separately for each controlled actor.
        f7s.hp_peak = std::max(f7s.hp_peak, int(hp));
        int target = std::max(f7s.hp_peak, int(cap));
        if (manual || level == 1 || (level == 3 && entered) || (level == 2 && now - f7s.pulse >= 1000)) {
            if (level == 2 && !manual) target = std::min(target, hp + (foot ? 5 : (target + 19) / 20));
            if (target > hp) rt::st<int16_t>(obj + at, (int16_t)target);
            if (manual) {
                if (target == hp) f7_note(s.tr("Already full", "Ja esta cheio"));
                else f7_note(s.tr("Restored", "Restaurado"));
            }
            f7s.pulse = now;
        }
    }
    if (foot && s.value(cooldown)) f7_skip_recovery(obj);
    if (weapons) {
        const bool ok = f7_inventory(c, obj, stock && cmd == arsenal, stock || s.value(ammo));
        if (!ok) {
            s.settings[ammo] = s.settings[recover] = 0;
            f7s.inventory = {};
            f7_save();
            f7_note(s.tr("Ammo layout mismatch", "Municao incompativel"));
        } else if (stock)
            f7_note(s.tr("Arsenal ready", "Arsenal pronto"));
    }
}
void f7_move(Mode mode, uint64_t obj, float throttle) {
    const auto& s = f7s.ui;
    if (!obj || obj != f7s.actor || !g_input_focused || s.open || no_control() || g_preview) {
        f7s.boost.reset();
        return;
    }
    if (mode == FOOT && s.value(f7::speed) && !rt::ld<uint64_t>(obj + g::oVehicle)) {
        int drive = rd<int32_t>(g::kPedal);
        int next = f7::foot_axis(drive, s.value(f7::speed));
        if (next != drive) wr<int32_t>(g::kPedal, next);
    }
    if (mode != DRIVE || !s.value(f7::engine)) return;
    constexpr auto xoff = g::oRocketVelocity, zoff = xoff + 2 * sizeof(float);
    float x = rt::ld<float>(obj + xoff), z = rt::ld<float>(obj + zoff);
    if (f7s.boost.apply(x, z, throttle, rd<int32_t>(g::kTicks) / 120.f, s.value(f7::engine))) {
        if (s.value(f7::diagnostics) && SDL_GetTicks() >= f7s.boost_log) {
            std::fprintf(stderr, "[F7] boost %.2f -> %.2f\n",
                         std::hypot(rt::ld<float>(obj + xoff), rt::ld<float>(obj + zoff)) * 60.f, std::hypot(x, z) * 60.f);
            f7s.boost_log = SDL_GetTicks() + 1000;
        }
        rt::st<float>(obj + xoff, x);
        rt::st<float>(obj + zoff, z);
    }
}

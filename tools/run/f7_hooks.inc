// Each hook runs just after a local read of the native unlimited flag.
// Leave the profile, balance, save routines and manual pause controls alone.
template <size_t Reg, bool Timer = false> bool f7_coin(rt::Ctx* c) {
    std::lock_guard<std::recursive_mutex> lock(g_in_mu);
    const bool local = rd<uint32_t>(g::kF7SessionMode) < 2 && rd<uint8_t>(g::kF7ProfileActive);
    const bool enabled = local && f7s.ui.value(f7::coins);
    if (enabled && !c->x[Reg] && !rd<uint8_t>(g::kF7ProfileCoins)) c->x[Reg] = 1;
    if constexpr (Timer) {
        if (f7s.ui.value(f7::diagnostics) && std::exchange(f7s.coin_log, int(enabled)) != int(enabled))
            std::fprintf(stderr, "[F7] coins=%s timer=%s\n", enabled ? "native-unlimited" : "profile", c->x[Reg] ? "suspended" : "normal");
    }
    return false;
}

// Entry hooks can call the original through the port's own function table.
// Only change samples from the current sky draw, never world or mission time.
struct SkyFrame {
    rt::Ctx* context = nullptr;
    int preset = 0;
    bool sampling = false;
};
thread_local SkyFrame f7_frame;
bool f7_sky(rt::Ctx* c) {
    if (f7_frame.context) return false;
    const auto original = rd<uint32_t>(g::kF7SkyClock);
    f7::Sky sky;
    {
        std::lock_guard<std::recursive_mutex> lock(g_in_mu);
        if (!f7s.actor || no_control()) return false;
        sky = f7s.events.sample(f7s.ui, original, SDL_GetTicks());
    }
    if (!sky.preset && sky.clock == original) return false;
    f7_frame = {c, sky.preset, false};
    if (sky.clock != original) wr<uint32_t>(g::kF7SkyClock, sky.clock);
    rt::call(c, rt::g_base + g::fnF7Sky);
    if (sky.clock != original) wr<uint32_t>(g::kF7SkyClock, original);
    f7_frame = {};
    return true;
}
bool f7_forecast(rt::Ctx* c) {
    const auto out = c->x[1];
    if (f7_frame.context != c || !f7_frame.preset || f7_frame.sampling || !out) return false;
    f7_frame.sampling = true;
    rt::call(c, rt::g_base + g::fnF7Forecast);
    f7_frame.sampling = false;
    const auto& values = f7::forecasts[f7_frame.preset];
    for (size_t i = 0; i < std::size(values); i++)
        rt::st<float>(out + i * sizeof(float), values[i]);
    return true;
}
bool f7_rain(rt::Ctx* c) {
    if (f7_frame.context == c && f7_frame.preset >= 3 && f7_frame.preset <= 5 && rt::lane<float>(c->vr[0], 0) < .96f)
        rt::set_scalar<float>(c->vr[0], .96f);
    return false;
}

// A request lasts one attempt. Keep the engine's own placement and terrain
// validation. Restore the original forecast and any unused countdown.
struct StormFrame {
    rt::Ctx* context = nullptr;
    uint64_t actor = 0;
    bool armed = false;
};
thread_local StormFrame f7_attempt;
bool f7_storm(rt::Ctx* c) {
    if (f7_attempt.context) return false;
    {
        std::lock_guard<std::recursive_mutex> lock(g_in_mu);
        if (!f7s.storm_until || SDL_GetTicks() > f7s.storm_until || no_control() || !g_input_focused) return false;
        if (!f7s.actor || player_object() != f7s.actor) return false;
        f7s.storm_until = 0;
        if (rd<uint8_t>(g::kF7StormActive)) {
            f7_note(f7s.ui.tr("Tornado already active", "Tornado ja ativo"));
            return false;
        }
        f7_attempt = {c, f7s.actor, false};
    }
    auto delay = rd<int32_t>(g::kF7StormDelay), forecast = rd<int32_t>(g::kF7StormForecast);
    rt::call(c, rt::g_base + g::fnF7Storm);
    bool active = rd<uint8_t>(g::kF7StormActive);
    if (f7_attempt.armed) {
        if (!active) wr<int32_t>(g::kF7StormDelay, delay);
        wr<int32_t>(g::kF7StormForecast, forecast);
    }
    f7_attempt = {};
    std::lock_guard<std::recursive_mutex> lock(g_in_mu);
    auto& s = f7s.ui;
    f7_note(active ? s.tr("Tornado active", "Tornado ativo") : s.tr("Try an open area on foot", "Tente a pe em area aberta"));
    return true;
}
bool f7_storm_gate(rt::Ctx* c) {
    if (f7_attempt.context != c || c->x[19] != f7_attempt.actor || rd<uint8_t>(g::kF7StormActive)) return false;
    wr<int32_t>(g::kF7StormDelay, 0);
    wr<int32_t>(g::kF7StormForecast, 1000);
    f7_attempt.armed = true;
    return true;
}
bool f7_storm_weather(rt::Ctx* c) {
    if (f7_attempt.context == c && f7_attempt.armed) c->x[0] = 4;
    return false;
}

// Branch around the two knockdown writes or the driver's ejection only.
// Damage, impulses, the passenger loop and scripted exits still run.
bool f7_prevent_fall(uint64_t victim, bool driver) {
    std::lock_guard<std::recursive_mutex> lock(g_in_mu);
    if (!f7s.ui.value(f7::anti_ragdoll) || !victim || victim != f7s.actor || no_control() ||
        rd<uint32_t>(g::kF7SessionMode) >= 2 || victim != player_object()) return false;
    if (driver) {
        if (f7s.mode != DRIVE && f7s.mode != STICK) return false;
    } else if (f7s.mode != FOOT || rt::ld<uint64_t>(victim + g::oVehicle)) return false;
    if (rt::ld<int16_t>(victim + g::oF7HP) <= 0) return false;
    if (f7s.ui.value(f7::diagnostics) && SDL_GetTicks() >= f7s.fall_log) {
        f7s.fall_log = SDL_GetTicks() + 1000;
        std::fprintf(stderr, "[F7] Anti-ragdoll: prevented %s\n", driver ? "driver ejection" : "knockdown");
    }
    return true;
}

// Compare the victim with the live, locally controlled actor before reading
// any of its fields. The same guard covers driver changes and cutscenes.
bool f7_protected(uint64_t victim) {
    const int level = f7s.ui.value(f7::protection);
    if (!level || !victim || victim != f7s.actor || no_control() || victim != player_object()) return false;
    const bool foot = f7s.mode == FOOT;
    if (foot && rt::ld<uint64_t>(victim + g::oVehicle)) return false;
    return (level == 1 || level == (foot ? 2 : 3)) && rt::ld<int16_t>(victim + g::oF7HP) > 0;
}
bool f7_impact(rt::Ctx* c, bool zero) {
    std::lock_guard<std::recursive_mutex> lock(g_in_mu);
    if (!f7_protected(c->x[0])) return false;
    if (zero) c->x[0] = 0;
    return true;
}
bool f7_explosion(rt::Ctx* c) {
    std::lock_guard<std::recursive_mutex> lock(g_in_mu);
    if (f7_protected(c->x[22]) && rt::lane<float>(c->vr[0], 0) > .999f) rt::set_scalar<float>(c->vr[0], 0);
    return false;
}
bool f7_shot(rt::Ctx* c, bool first) {
    std::lock_guard<std::recursive_mutex> lock(g_in_mu);
    const auto victim = c->x[20];
    auto& fixed = c->x[first ? 21 : 19];
    if (!victim || !f7s.actor || no_control() || !static_cast<uint32_t>(fixed)) return false;
    if (f7_protected(victim)) {
        fixed = 0;
        return false;
    }
    if (!f7s.ui.value(f7::lethal) || victim == f7s.actor || f7s.actor != player_object()) return false;
    const auto projectile = first ? c->x[27] : rt::ld<uint64_t>(c->sp + g::oF7ShotStack);
    if (!projectile || rt::ld<uint8_t>(projectile + g::oF7Owner) != rd<uint32_t>(g::kPlayer)) return false;
    const auto type = rt::ld<uint64_t>(victim + g::oType);
    const auto hp = rt::ld<int16_t>(victim + g::oF7HP);
    if (hp > 0 && type && rt::ld<uint8_t>(type + g::tKind) <= g::kPerson) fixed = uint64_t(hp) << 8;
    return false;
}

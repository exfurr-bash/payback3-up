// Modo Foto: solo se inyectan movimiento y ajustes. El juego aplica la colisión
// y dibuja y captura la escena con su propio encuadre.
constexpr int kPhotoZoom = 1, kPhotoAdjustmentCount = 4;
struct {
    bool active = false, hidden = false;
    int adjustment = kPhotoZoom;
    Uint64 help_until = 0, adjustment_until = 0;
} g_photo;   // con g_in_mu

struct {
    float forward = 0, strafe = 0, elevation = 0, yaw = 0, pitch = 0;
} g_photo_camera;   // solo en el hilo del juego, para el frame actual

void sync_photo_mode() {
    const bool active = photo_mode();
    if (active == g_photo.active) return;
    clear_context_input();
    g_photo.active = active;
    g_photo.hidden = false;
    g_photo.adjustment = kPhotoZoom;
    g_photo.adjustment_until = g_photo.help_until = 0;
}

bool photo_touch_allowed(int down) {
    std::lock_guard l(g_in_mu);
    sync_photo_mode();
    return down == 0 || (g_input_focused && !g_photo.hidden);
}

bool photo_busy() {
    return rd<int32_t>(g::kPhotoRequest) || rd<uint8_t>(g::kPhotoSaving) || rd<uint8_t>(g::kPhotoSharing);
}

float photo_value(const char* action) { return value(ControlContext::photo, action); }

void photo_source(const std::string& source, float v) {
    static constexpr const char* actions[] = {
        "foto_zoom_mas", "foto_zoom_menos", "foto_ajuste_siguiente", "foto_ajuste_anterior",
        "foto_ajuste_mas", "foto_ajuste_menos", "foto_interfaz", "foto_guardar", "foto_salir", "ayuda",
    };
    bool down[std::size(actions)];
    for (size_t i = 0; i < std::size(actions); ++i) down[i] = photo_value(actions[i]) > 0.5f;
    g_src[source] = v;
    const Uint64 until = SDL_GetTicks() + 250;
    for (size_t i = 0; i < std::size(actions); ++i) {
        const std::string_view action = actions[i];
        if (!down[i] && photo_value(actions[i]) > 0.5f && (action != "foto_guardar" || !photo_busy()))
            g_press[actions[i]] = until;
    }
}

void photo_adjust(int adjustment, int step) {
    if (!step) return;
    const uint64_t row = g::kPhotoSliders + 3 * sizeof(int32_t) * adjustment;
    const uint64_t setting = g::kPhotoAdjustments + sizeof(int32_t) * adjustment;
    const int32_t old = rd<int32_t>(setting);
    const auto next = std::clamp(old + step, rd<int32_t>(row + 4), rd<int32_t>(row + 8));
    if (next != old) {
        wr<int32_t>(setting, next);
        wr<uint8_t>(g::kPhotoDirty, 1);
    }
}

bool photo_begin(rt::Ctx* c) {
    photo_complete(c);
    std::unique_lock l(g_in_mu);
    sync_photo_mode();
    g_photo_camera = {};
    if (!g_photo.active || !g_input_focused) return false;
    if (pressed("foto_salir")) {
        l.unlock();
        ask(c, g::fnPhotoExit, 0);
        l.lock();
        sync_photo_mode();
        return true;
    }

    const Uint64 now = SDL_GetTicks();
    if (pressed("foto_interfaz")) g_photo.hidden = !g_photo.hidden;
    if (pressed("ayuda")) g_photo.help_until = g_photo.help_until > now ? 0 : now + 15000;
    if (pressed("foto_guardar") && !photo_busy()) {
        wr<int32_t>(g::kPhotoStillFrames, 0);
        wr<int32_t>(g::kPhotoRequest, 2);
    }
    const int select = (int)pressed("foto_ajuste_siguiente") - (int)pressed("foto_ajuste_anterior");
    const int step = (int)pressed("foto_ajuste_mas") - (int)pressed("foto_ajuste_menos");
    const int zoom = (int)pressed("foto_zoom_mas") - (int)pressed("foto_zoom_menos");
    if (select || step) {
        g_photo.adjustment = (g_photo.adjustment + select + kPhotoAdjustmentCount) % kPhotoAdjustmentCount;
        g_photo.adjustment_until = now + 1500;
        wr<uint8_t>(g::kPhotoSettings, 1);
    }
    photo_adjust(g_photo.adjustment, step);
    photo_adjust(kPhotoZoom, zoom);

    const float speed = photo_value("foto_lento") ? 0.25f : photo_value("foto_rapido") ? 3.0f : 1.0f;
    const float dt = std::clamp(rd<int32_t>(g::kTicks), 0, 6) / 120.0f;
    const float mouse = g_cfg.mouse_speed * 0.0011f;
    const float stick = 2.6f * dt;
    g_photo_camera.forward = (photo_value("foto_adelante") - photo_value("foto_atras")) * speed * 80;
    g_photo_camera.strafe = (photo_value("foto_derecha") - photo_value("foto_izquierda")) * speed * 40;
    g_photo_camera.elevation = (photo_value("foto_subir") - photo_value("foto_bajar")) * speed * 40 * dt;
    g_photo_camera.yaw = (photo_value("foto_mirar_izquierda") - photo_value("foto_mirar_derecha")) * stick - g_mouse_x * mouse;
    g_photo_camera.pitch = (photo_value("foto_mirar_arriba") - photo_value("foto_mirar_abajo")) * stick
        - g_mouse_y * mouse * (g_cfg.mouse_invert ? -1 : 1);
    g_mouse_x = g_mouse_y = 0;
    return false;
}

bool photo_look(rt::Ctx* c) {
    const float yaw = rd<float>(g::kPhotoYaw), pitch = rd<float>(g::kPhotoPitch);
    const float next_pitch = std::clamp(pitch + g_photo_camera.pitch, -1.5f, 1.5f);
    if (g_photo_camera.yaw || next_pitch != pitch) {
        wr<float>(g::kPhotoYaw, yaw + g_photo_camera.yaw);
        wr<float>(g::kPhotoPitch, next_pitch);
        c->x[22] = 1;
    }
    return false;
}

bool photo_move(rt::Ctx* c) {
    if (g_photo_camera.forward || g_photo_camera.strafe || g_photo_camera.elevation) {
        rt::set_scalar<float>(c->vr[1], rt::lane<float>(c->vr[1], 0) + g_photo_camera.forward);
        rt::set_scalar<float>(c->vr[3], rt::lane<float>(c->vr[3], 0) + g_photo_camera.strafe);
        c->x[22] = 1;
    }
    return false;
}

bool photo_height(rt::Ctx* c) {
    rt::set_scalar<float>(c->vr[11], rt::lane<float>(c->vr[11], 0) + g_photo_camera.elevation);
    return false;
}

bool photo_ui(rt::Ctx*) {
    std::lock_guard l(g_in_mu);
    return g_photo.hidden;
}

bool photo_help(rt::Ctx* c) {
    draw_render_warning(c);
    static constexpr const char* adjustments[][2] = {
        {"Exposure", "Exposición"}, {"Zoom", "Zoom"}, {"Roll", "Inclinación lateral"}, {"Vignette", "Viñeta"},
    };
    HelpLines lines;
    const Uint64 now = SDL_GetTicks();
    Uint64 until;
    {
        std::lock_guard l(g_in_mu);
        until = g_photo.help_until;
        if (until > now) {
            lines.emplace_back(context_label(ControlContext::photo), "");
            for (const auto& action : kActions) {
                if (!(action.when & PHOTO)) continue;
                std::string keys;
                for (bool keyboard : {true, false}) for (const auto& binding : g_cfg.bindings(ControlContext::photo, keyboard, action.name))
                    keys += (keys.empty() ? "" : " / ") + key_label(binding);
                if (!keys.empty()) lines.emplace_back(tr(action.en, action.es), std::move(keys));
            }
            lines.emplace_back(tr("Look", "Mirar"), tr("Mouse", "Ratón"));
        } else if (g_photo.adjustment_until > now) {
            const int adjustment = g_photo.adjustment;
            const auto setting = rd<int32_t>(g::kPhotoAdjustments + sizeof(int32_t) * adjustment);
            lines.emplace_back(tr(adjustments[adjustment][0], adjustments[adjustment][1]), std::to_string(setting));
            until = g_photo.adjustment_until;
        }
    }
    if (!lines.empty()) {
        const rt::Ctx saved = *c;
        draw_help_lines(c, lines, std::min(1.0f, (float)(until - now) / 500), true);
        *c = saved;
    }
    return false;
}

bool photo_capture_tap(rt::Ctx*) { return photo_busy(); }

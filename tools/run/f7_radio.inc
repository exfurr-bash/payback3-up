// UP adapter. Source and volume always come from the port's audio settings.
f7::RadioView f7_radio_view(bool with_title) {
    f7::RadioView v;
    switch (g_cfg.radio.source) {
    case radio::Source::game: v.source = f7::Music::game; break;
    case radio::Source::folder: v.source = f7::Music::folder; break;
    case radio::Source::local: v.source = f7::Music::local; break;
    case radio::Source::stations: v.source = f7::Music::stations; break;
    default: return v;
    }
    v.volume = g_cfg.radio.volume;
    if (v.source == f7::Music::game) return v;
    v.active = radio::vehicle_radio_active();
    if (with_title) {
        const auto d = radio::display();
        v.indexing = d.indexing;
        v.empty = d.empty;
        v.off = d.off;
        v.tracks = d.tracks;
        v.title = d.track.empty() ? d.station : d.track;
    }
    return v;
}

void f7_radio_select(f7::Option row, int direction) {
    using A = f7::RadioAction;
    const auto& s = f7s.ui;
    const auto action = f7::radio_action(s, f7_radio_view(false), row, direction);
    switch (action.kind) {
    case A::none:
        if (action.notice) f7_note(action.notice);
        return;
    case A::folder:
        if (!radio::open_folder()) f7_note(s.tr("Open F7/Radio", "Abra F7/Radio"));
        return;
    case A::rescan:
        radio::rescan();
        f7_note(s.tr("Scanning music", "Buscando musicas"));
        return;
    case A::previous: return radio::control(radio::Command::previous);
    case A::next: return radio::control(radio::Command::next);
    case A::toggle: return radio::control(radio::Command::toggle);
    case A::select: break;
    }
    auto& settings = g_cfg.radio;
    switch (action.source) {
    case f7::Music::game: settings.source = radio::Source::game; break;
    case f7::Music::folder: settings.source = radio::Source::folder; break;
    case f7::Music::local: settings.source = radio::Source::local; break;
    case f7::Music::stations: settings.source = radio::Source::stations; break;
    case f7::Music::unavailable: return;
    }
    settings.volume = action.volume;
    g_source = int(settings.source);
    g_music_volume = settings.volume;
    radio::select(settings.source, settings.volume);
    g_dirty = true;
    if (s.value(f7::diagnostics))
        std::fprintf(stderr, "[F7] radio=%s volume=%d\n", radio::source_names[g_source], g_music_volume);
}

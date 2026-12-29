// Use the port's radio preferences for both menus. F7 never saves a second
// copy of the source or the volume in the gameplay settings.
std::string f7_radio_label(f7::Option row) {
    const auto& s = f7s.ui;
    if (row == f7::radio_source) {
        switch (g_cfg.radio.source) {
        case radio::Source::game: return s.tr("Game", "Jogo");
        case radio::Source::folder: return s.tr("F7 folder", "Pasta F7");
        case radio::Source::local: return s.tr("Local music", "Musica local");
        case radio::Source::stations: return s.tr("Stations", "Estacoes");
        }
    }
    if (row == f7::radio_volume) return std::to_string(g_cfg.radio.volume) + "%";
    return s.label(row);
}

void f7_radio_select(f7::Option row, int direction) {
    using radio::Source;
    const auto& s = f7s.ui;
    auto& settings = g_cfg.radio;
    if (row == f7::radio_folder) {
        if (!radio::open_folder()) f7_note(s.tr("Open ~/Payback 3 Radio", "Abra ~/Payback 3 Radio"));
        return;
    }
    if (row == f7::radio_source) {
        constexpr std::array sources{Source::game, Source::folder, Source::local, Source::stations};
        const auto i = std::find(sources.begin(), sources.end(), settings.source) - sources.begin();
        settings.source = sources[(int(i) + direction + int(sources.size())) % sources.size()];
    } else if (settings.source == Source::game) {
        f7_note(s.tr("Choose a music source", "Escolha uma fonte"));
        return;
    } else if (row == f7::radio_volume) {
        int v = settings.volume + 10 * direction;
        settings.volume = v > 100 ? 0 : v < 0 ? 100 : v;
    } else if (row == f7::radio_refresh) {
        radio::rescan();
        f7_note(s.tr("Scanning music", "Buscando musicas"));
        return;
    } else {
        if (!radio::vehicle_radio_active()) f7_note(s.tr("Enter a vehicle", "Entre em um veiculo"));
        else if (settings.source == Source::stations && row != f7::radio_next)
            f7_note(s.tr("Use Next to tune", "Use Proxima para trocar"));
        else radio::control(row == f7::radio_previous ? radio::Command::previous :
                            row == f7::radio_next ? radio::Command::next : radio::Command::toggle);
        return;
    }
    g_source = int(settings.source);
    g_music_volume = settings.volume;
    radio::select(settings.source, settings.volume);
    g_dirty = true;
    if (s.value(f7::diagnostics))
        std::fprintf(stderr, "[F7] radio=%s volume=%d\n", radio::source_names[g_source], g_music_volume);
}

void f7_radio_status(HelpLines& lines) {
    const auto& s = f7s.ui;
    const auto source = g_cfg.radio.source;
    if (source == radio::Source::game) {
        lines.emplace_back(s.tr("Your files", "Seus arquivos"), s.tr("Select F7 folder", "Selecione Pasta F7"));
        return;
    }
    const auto d = radio::display();
    if (source == radio::Source::folder) lines.emplace_back(s.tr("Folder", "Pasta"), "~/Payback 3 Radio");
    std::string status;
    if (d.indexing) status = s.tr("Scanning...", "Buscando...");
    else if (d.empty) status = s.tr("No playable tracks", "Sem faixas validas");
    else if (d.off) status = s.tr("Off", "Desligado");
    else if (!radio::vehicle_radio_active()) status = s.tr("Enter a vehicle", "Entre em um veiculo");
    else status = d.track.empty() ? d.station : d.track;
    if (status.size() > 28) {
        size_t end = 25;
        while ((static_cast<unsigned char>(status[end]) & 0xc0) == 0x80) --end;
        status.replace(end, std::string::npos, "...");
    }
    for (char& c : status) if (static_cast<unsigned char>(c) < 32) c = ' ';
    if (radio::playlist(source) && !d.indexing) lines.emplace_back(s.tr("Tracks", "Faixas"), std::to_string(d.tracks));
    lines.emplace_back(s.tr("Radio", "Radio"), status);
}

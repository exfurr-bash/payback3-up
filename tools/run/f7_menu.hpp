// Menu behavior and HUD text. No SDL, target offsets or UP globals.
#pragma once
#include "f7.hpp"
#include <optional>
#include <utility>
#include <vector>

namespace host::f7 {
using Lines = std::vector<std::pair<std::string, std::string>>;

// Back is shared with the host. A short press is replayed exactly once.
// Opening during a frame consumes the pending press before the release.
struct BackButton {
    enum Result { ignore, tap, hold };
    std::optional<uint64_t> since;

    void press(uint64_t now) {
        if (!since) since = now;
    }
    void cancel() { since.reset(); }
    Result poll(uint64_t now, bool released) {
        if (!since) return ignore;
        const bool held = now - *since >= 500;
        if (!held && !released) return ignore;
        cancel();
        return held ? hold : tap;
    }
};

enum class Navigation { none, close, apply, previous, pin };
inline Navigation navigate(State& s, std::string_view key) {
    if (key == "Escape" || key == "b" || key == "start") return Navigation::close;
    if (key == "Home" || key == "rightstick") {
        s.next_page(favorites_page - s.page);
        return Navigation::none;
    }
    if ((key == "F" || key == "y") && s.row < diagnostics) return Navigation::pin;
    if (key == "Up" || key == "dpup" || key == "Wheel Up")
        s.next_row(-1);
    else if (key == "Down" || key == "dpdown" || key == "Wheel Down")
        s.next_row(1);
    else if (key == "Left" || key == "dpleft" || key == "leftshoulder")
        s.next_page(-1);
    else if (key == "Right" || key == "dpright" || key == "rightshoulder" || key == "Tab")
        s.next_page(1);
    else if (s.row == count) return Navigation::none;
    else if (key == "Return" || key == "Keypad Enter" || key == "Space" || key == "a" || key == "Mouse Left")
        return Navigation::apply;
    else if ((key == "Backspace" || key == "x") && (entries[s.row].last || s.row == radio_source || s.row == radio_volume ||
                                                    s.row == auto_backups || s.row == profile_slot))
        return Navigation::previous;
    return Navigation::none;
}

// The host owns the radio. Take a fresh snapshot only for the radio page
// or a radio command. An absent service leaves all other pages usable.
enum class Music { unavailable, game, folder, local, stations };
struct RadioView {
    Music source = Music::unavailable;
    int volume = 0;
    bool active = false, indexing = false, empty = false, off = false;
    size_t tracks = 0;
    std::string title;
};
struct RadioAction {
    enum Kind { none, select, folder, rescan, previous, next, toggle } kind;
    Music source = Music::unavailable;
    int volume = 0;
    const char* notice = nullptr;
};

inline RadioAction radio_action(const State& s, const RadioView& v, Option row, int direction) {
    using A = RadioAction;
    auto note = [](const char* message) { return A{A::none, Music::unavailable, 0, message}; };
    if (v.source == Music::unavailable) return note(s.tr("Radio unavailable", "Radio indisponivel"));
    if (row == radio_folder) return {A::folder};
    if (row == radio_source) {
        constexpr std::array sources{Music::game, Music::folder, Music::local, Music::stations};
        const int i = int(std::find(sources.begin(), sources.end(), v.source) - sources.begin());
        const int n = int(sources.size());
        return {A::select, sources[(i + direction + n) % n], v.volume};
    }
    if (v.source == Music::game) return note(s.tr("Choose a music source", "Escolha uma fonte"));
    if (row == radio_volume) {
        int volume = v.volume + 10 * direction;
        return {A::select, v.source, volume > 100 ? 0 : volume < 0 ? 100 : volume};
    }
    if (row == radio_refresh) return {A::rescan};
    if (!v.active) return note(s.tr("Enter a vehicle", "Entre em um veiculo"));
    if (v.source == Music::stations && row != radio_next)
        return note(s.tr("Use Next to tune", "Use Proxima para trocar"));
    if (row == radio_previous) return {A::previous};
    if (row == radio_next) return {A::next};
    if (row == radio_toggle) return {A::toggle};
    return {A::none};
}

inline std::string radio_label(const State& s, const RadioView& v, Option row) {
    if (v.source == Music::unavailable) return s.tr("Unavailable", "Indisponivel");
    if (row == radio_volume) return std::to_string(v.volume) + "%";
    if (row != radio_source) return s.label(row);
    switch (v.source) {
    case Music::game: return s.tr("Game", "Jogo");
    case Music::folder: return s.tr("F7 folder", "Pasta F7");
    case Music::local: return s.tr("Local music", "Musica local");
    case Music::stations: return s.tr("Stations", "Estacoes");
    default: return {};
    }
}

inline void radio_status(Lines& lines, const State& s, const RadioView& v) {
    if (v.source == Music::unavailable) return;
    if (v.source == Music::game) {
        lines.emplace_back(s.tr("Your files", "Seus arquivos"), s.tr("Select F7 folder", "Selecione Pasta F7"));
        return;
    }
    if (v.source == Music::folder) lines.emplace_back(s.tr("Folder", "Pasta"), "F7/Radio");
    std::string status;
    if (v.indexing) status = s.tr("Scanning...", "Buscando...");
    else if (v.empty) status = s.tr("No playable tracks", "Sem faixas validas");
    else if (v.off) status = s.tr("Off", "Desligado");
    else if (!v.active) status = s.tr("Enter a vehicle", "Entre em um veiculo");
    else status = v.title;
    if (status.size() > 28) {
        size_t end = 25;
        while ((static_cast<unsigned char>(status[end]) & 0xc0) == 0x80) --end;
        status.replace(end, std::string::npos, "...");
    }
    for (char& c : status) if (static_cast<unsigned char>(c) < 32) c = ' ';
    if ((v.source == Music::folder || v.source == Music::local) && !v.indexing)
        lines.emplace_back(s.tr("Tracks", "Faixas"), std::to_string(v.tracks));
    lines.emplace_back(s.tr("Radio", "Radio"), status);
}

struct Profiles {
    static constexpr int slots = 6;
    static constexpr size_t max_name = 18;
    static constexpr std::string_view letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -_";
    int slot = 1, letter = 0;
    bool exists = false, valid = false, editing = false, undo = false;
    std::string name, draft;
    State preview;

    std::string title(const State& s) const {
        return std::to_string(slot) + " / " + (valid ? name : exists ? s.tr("Invalid", "Invalido") : s.tr("Empty", "Vazio"));
    }
    void edit() {
        editing = true;
        draft.clear();
        letter = 0;
    }
    enum EditResult { waiting, cancel, commit };
    EditResult type(std::string_view key) {
        if (key == "Escape" || key == "b" || key == "start") return cancel;
        if (key == "Return" || key == "Keypad Enter" || key == "a") return commit;
        if (key == "Backspace" || key == "x" || key == "dpleft") {
            if (!draft.empty()) draft.pop_back();
        } else if (key == "dpup" || key == "dpdown") {
            const int n = int(letters.size());
            letter = (letter + n + (key == "dpup" ? 1 : -1)) % n;
        } else if (draft.size() < max_name) {
            if (key == "dpright") draft += letters[letter];
            else if (key == "Space" && !draft.empty()) draft += ' ';
            else if (key.size() == 1 && letters.find(key[0]) != std::string_view::npos) draft += key[0];
        }
        return waiting;
    }
    std::string chosen_name() const {
        const auto start = draft.find_first_not_of(' ');
        if (start == std::string::npos) return valid ? name : "SLOT " + std::to_string(slot);
        return draft.substr(start, draft.find_last_not_of(' ') - start + 1);
    }
};

inline void profile_lines(Lines& lines, const State& s, const Profiles& p) {
    if (p.editing) {
        lines.emplace_back(p.exists ? s.tr("Replace slot", "Substituir perfil") : s.tr("New profile", "Novo perfil"), p.title(s));
        lines.emplace_back(s.tr("Name", "Nome"), p.draft.empty() ? p.chosen_name() : p.draft + "_");
        lines.emplace_back(s.tr("Type A-Z / 0-9", "Digite A-Z / 0-9"), std::to_string(p.draft.size()) + "/18");
        lines.emplace_back(s.tr("Letter (up / down)", "Letra (cima / baixo)"), std::string(1, Profiles::letters[p.letter]));
        lines.emplace_back(s.tr("Add / erase", "Adicionar / apagar"), s.tr("Right / X", "Direita / X"));
        lines.emplace_back(s.tr("Save", "Salvar"), "A / Enter");
        lines.emplace_back(s.tr("Cancel", "Cancelar"), "B / Esc");
        return;
    }
    for (int i = profile_slot; i < count; ++i) {
        auto& item = entries[i];
        lines.emplace_back(std::string(i == s.row ? ">  " : "    ") + s.tr(item.en, item.pt),
                           i == profile_slot ? p.title(s) : (i == profile_load && !p.valid) || (i == profile_undo && !p.undo)
                               ? "-" : s.label(Option(i)));
    }
    if (!p.valid) {
        lines.emplace_back(p.exists ? s.tr("Cannot read profile", "Perfil invalido") : s.tr("Save your F7 settings", "Salve os ajustes F7"), "");
    } else {
        int changes = 0;
        for (auto o : profile_v3) {
            if (!entries[o].last || s.value(o) == p.preview.value(o)) continue;
            if (++changes <= 5) lines.emplace_back(s.tr(entries[o].en, entries[o].pt), p.preview.label(o));
        }
        if (changes > 5) lines.emplace_back(s.tr("More changes", "Outras mudancas"), "+" + std::to_string(changes - 5));
        if (s.pins != p.preview.pins) lines.emplace_back(s.tr("Favorites", "Favoritos"), std::to_string(p.preview.pins.size()));
        else if (!changes) lines.emplace_back(s.tr("Matches current settings", "Igual ao perfil atual"), "");
    }
    if (s.row == profile_slot) lines.emplace_back(s.tr("Next / previous slot", "Proximo / anterior"), "A / X");
}

inline Lines menu_lines(const State& s, bool on_foot, const Events& events, uint64_t now, std::string_view notice,
                        const RadioView& radio = {}, const Profiles& profiles = {}) {
    Lines lines;
    if (!s.open) {
        if (!notice.empty()) lines.emplace_back("F7", notice);
        return lines;
    }
    const auto& page = pages[s.page];
    lines.emplace_back("F7   " + std::to_string(s.page + 1) + "/" + std::to_string(page_count), s.tr(page.en, page.pt));
    if (page.first == profile_slot) {
        profile_lines(lines, s, profiles);
        if (profiles.editing) return lines;
    } else if (!s.rows()) {
        lines.emplace_back(s.tr("No favorites yet", "Sem favoritos"), "");
        lines.emplace_back(s.tr("Pin on another page", "Marque em outra pagina"), "Y / F");
    } else for (int i = 0; i < s.rows(); ++i) {
        const auto row = s.at(i);
        const auto& item = entries[row];
        std::string prefix = row == s.row ? "> " : "  ";
        prefix += s.pinned(row) ? "* " : "  ";
        const char* text = s.tr(item.en, item.pt);
        if (row == heal && !on_foot) text = s.tr("Repair now", "Reparar agora");
        lines.emplace_back(prefix + text, radio_row(row) ? radio_label(s, radio, row) : s.label(row));
    }
    if (radio_row(s.row)) radio_status(lines, s, radio);
    if (events.active && s.row >= weather && s.row < diagnostics) {
        const auto elapsed = now - events.since;
        const auto duration = durations[events.active];
        if (elapsed < duration)
            lines.emplace_back(s.tr("Event remaining", "Tempo restante"), std::to_string((duration - elapsed + 999) / 1000) + " s");
    }
    if (!notice.empty()) lines.emplace_back(notice, "");
    if (s.row < diagnostics) {
        lines.emplace_back(s.pinned(s.row) ? s.tr("Unpin", "Desmarcar") : s.tr("Pin favorite", "Favoritar"), "Y / F");
        if (s.page != favorites_page) lines.emplace_back(s.tr("Favorites", "Favoritos"), "RS / Home");
    }
    if (s.row == auto_backups) lines.emplace_back(s.tr("Before next launch", "Ao iniciar o jogo"), "F7/Backups");
    lines.emplace_back(s.tr("Left/right: page", "Esq/dir: pagina"), "A / Enter");
    lines.emplace_back(s.tr("Close", "Fechar"), "B / Esc");
    return lines;
}
} // namespace host::f7

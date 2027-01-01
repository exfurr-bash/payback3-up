// Settings snapshots contain F7 values and pins only. User-facing names never become paths.
std::filesystem::path f7_path(const std::string& text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

template<class Write>
bool f7_write(const std::string& name, Write write) {
    if (name.empty() || f7s.safe) return false;
    const auto path = f7_path(name);
    const auto temp = name + ".tmp";
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    if (ec || std::filesystem::is_symlink(f7_path(temp), ec)) return false;
    std::ofstream out(f7_path(temp), std::ios::trunc);
    if (!out) return false;
    write(out);
    out.close();
    if (out && SDL_RenamePath(temp.c_str(), name.c_str())) return true;
    std::filesystem::remove(f7_path(temp), ec);
    return false;
}

bool f7_save() {
    if (f7s.config.empty()) return false;
    if (f7_write(f7s.config, [](auto& out) { f7s.ui.save(out); })) return true;
    f7_note(f7s.ui.tr("Could not save F7", "Erro ao salvar F7"));
    return false;
}

std::string f7_sibling(const std::string& relative) {
    if (f7s.config.empty()) return {};
    auto path = (f7_path(f7s.config).parent_path() / relative).u8string();
    return {path.begin(), path.end()};
}

std::string f7_profile_path(int slot) {
    return f7_sibling("Profiles/" + (slot ? std::to_string(slot) : "previous") + ".f7");
}

bool f7_read_profile(int slot, f7::State& state, std::string& name) {
    const auto path = f7_path(f7_profile_path(slot));
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || std::filesystem::file_size(path, ec) > 4096) return false;
    std::ifstream in(path);
    std::string tag;
    if (!std::getline(in, tag) || !std::getline(in, name)) return false;
    if (!tag.empty() && tag.back() == '\r') tag.pop_back();
    if (!name.empty() && name.back() == '\r') name.pop_back();
    return tag == "F7-PROFILE-1" && name.size() <= f7::Profiles::max_name && name.find_first_not_of(' ') != std::string::npos &&
           name.find_first_not_of(f7::Profiles::letters) == std::string::npos && state.load(in);
}

void f7_refresh_profiles() {
    auto& p = f7s.profiles;
    std::error_code ec;
    p.exists = std::filesystem::exists(f7_path(f7_profile_path(p.slot)), ec);
    p.valid = f7_read_profile(p.slot, p.preview, p.name);
    f7::State previous;
    std::string unused;
    p.undo = f7_read_profile(0, previous, unused);
}

bool f7_snapshot(int slot, const std::string& name) {
    return f7_write(f7_profile_path(slot), [&](auto& out) {
        out << "F7-PROFILE-1\n" << name << '\n';
        f7s.ui.save(out);
    });
}

void f7_clear_effects() {
    f7s.command = f7::count;
    f7s.events = {};
    f7s.storm_until = 0;
    f7s.center = false;
    f7s.center_until = 0;
    f7s.boost.reset();
    f7s.inventory = {};
    f7s.update_graphics = true;
}

void f7_profile_select(f7::Option option, int direction) {
    auto& p = f7s.profiles;
    auto& s = f7s.ui;
    if (option == f7::profile_slot) {
        p.slot = 1 + (p.slot - 1 + direction + p.slots) % p.slots;
        f7s.notice.clear();
        f7_refresh_profiles();
        return;
    }
    if (option == f7::profile_save) {
        f7_refresh_profiles();
        p.edit();
        return;
    }
    const bool undo = option == f7::profile_undo;
    f7::State target;
    std::string name;
    if (!f7_read_profile(undo ? 0 : p.slot, target, name)) {
        f7_refresh_profiles();
        f7_note(s.tr("No valid profile", "Sem perfil valido"));
        return;
    }
    if (!undo && (!p.valid || name != p.name || target.settings != p.preview.settings || target.pins != p.preview.pins)) {
        f7_refresh_profiles();
        f7_note(s.tr("Profile changed. Review it", "Perfil mudou. Confira"));
        return;
    }
    if (!undo && !f7_snapshot(0, "PREVIOUS")) {
        f7_note(s.tr("Could not save undo", "Erro ao guardar anterior"));
        return;
    }
    if (!f7_write(f7s.config, [&](auto& out) { target.save(out); })) {
        f7_note(s.tr("Load failed", "Falha ao carregar"));
        return;
    }
    s.settings = target.settings;
    s.pins = std::move(target.pins);
    f7_clear_effects();
    f7_refresh_profiles();
    f7_note(undo ? s.tr("Previous settings restored", "Ajustes restaurados") : s.tr("Profile loaded", "Perfil carregado"));
}

void f7_edit_profile(const std::string& key) {
    auto& p = f7s.profiles;
    const auto result = p.type(key);
    if (result == f7::Profiles::waiting) return;
    p.editing = false;
    if (result == f7::Profiles::cancel) return;
    const bool saved = f7_snapshot(p.slot, p.chosen_name());
    f7_refresh_profiles();
    f7_note(saved ? f7s.ui.tr("Profile saved", "Perfil salvo") : f7s.ui.tr("Save failed", "Falha ao salvar"));
}

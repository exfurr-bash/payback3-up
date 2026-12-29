#include "player.hpp"

#include "guest.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <thread>

namespace host::radio {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;
constexpr size_t block_frames = 1024;
constexpr unsigned position_bits = 40;
constexpr uint64_t frame_mask = (uint64_t{1} << position_bits) - 1;

struct Block {
    std::array<int16_t, block_frames * 2> pcm;
    size_t frames;
    uint32_t generation;
    uint64_t location;
};

struct Location {
    size_t index = 0;
    uint64_t frame = 0;
};

// Un productor en el hilo de decodificación y un consumidor en el mezclador del juego.
struct Queue {
    std::array<Block, 16> blocks;
    std::atomic<size_t> written{0}, read{0};
    size_t offset = 0; // solo en el mezclador
    std::atomic<uint32_t> heard_generation{0};
    std::atomic<uint64_t> heard_location{0};

    void fill(std::span<int16_t> out, uint32_t generation, int volume) noexcept {
        const size_t end = written.load(std::memory_order_acquire);
        size_t i = read.load(std::memory_order_relaxed);
        while (!out.empty() && i != end) {
            const auto& b = blocks[i % blocks.size()];
            if (b.generation != generation) {
                ++i;
                offset = 0;
                continue;
            }
            const size_t n = std::min(out.size() / 2, b.frames - offset);
            for (size_t j = 0; j < n * 2; ++j) out[j] = int(b.pcm[offset * 2 + j]) * volume / 100;
            out = out.subspan(n * 2);
            offset += n;
            heard_location.store(b.location + offset, std::memory_order_relaxed);
            heard_generation.store(generation, std::memory_order_release);
            if (offset == b.frames) {
                ++i;
                offset = 0;
            }
        }
        read.store(i, std::memory_order_release);
        std::ranges::fill(out, 0);
    }

    Location heard(uint32_t generation, Location fallback) const {
        if (heard_generation.load(std::memory_order_acquire) != generation) return fallback;
        const uint64_t loc = heard_location.load(std::memory_order_relaxed);
        return {static_cast<size_t>(loc >> position_bits), loc & frame_mask};
    }
};

struct Plan {
    std::shared_ptr<const Playlist> playlist;
    Location start;
    uint32_t generation = 0;
};

bool same(const Playlist& a, const Playlist& b) {
    return a.name == b.name && a.accessible == b.accessible && std::ranges::equal(a.tracks, b.tracks,
        [](const Track& x, const Track& y) { return x.path == y.path && x.stamp == y.stamp; });
}

// Keep the F7 playlist separate from the existing Music library and user stations.
fs::path f7_folder(const fs::path& state) {
    if (state.empty()) return {};
    const auto path = state.parent_path() / "Radio";
    std::error_code ec;
    fs::create_directories(path, ec);
    if (ec || !fs::is_directory(path, ec)) return {};
    return path;
}

class Player {
public:
    Player(Settings settings, fs::path cache, fs::path state);
    void shutdown();
    void select(Source source, int volume);
    void tick(bool running, bool vehicle);
    void control(Command command);
    void rescan() {
        std::lock_guard lock(mu_);
        if (source_ == Source::game) return;
        scan_requested_ = true;
        changed_.notify_all();
    }
    fs::path folder() const { return f7_folder(state_); }
    Display display();
    std::vector<std::string> station_status(bool spanish);

    void fill(std::span<int16_t> pcm) noexcept {
        const uint32_t g = generation_.load(std::memory_order_acquire);
        queue_.fill(pcm, g, volume_.load(std::memory_order_relaxed));
    }

private:
    void decode(std::stop_token stop);
    void scan(std::stop_token stop, fs::path cache);
    void publish(Library library, bool folder);
    void plan();
    void save_local();
    void checkpoint();
    const Playlist* station() const;

    const Settings settings_;
    const fs::path state_;
    fs::path cache_;
    std::mutex mu_;
    std::condition_variable_any changed_;
    std::jthread playback_, indexing_;
    std::shared_ptr<const Library> library_;
    std::map<fs::path, Stamp> failed_;
    bool scan_requested_ = false;
    struct Bookmark {
        std::string path;
        uint64_t frame = 0;
    };
    std::array<Bookmark, 2> positions_;
    std::array<std::string, 2> persisted_;
    Bookmark& position() { return positions_[source_ == Source::folder]; }
    fs::path position_path(size_t i) const { return i ? fs::path(state_).concat(".f7") : state_; }
    bool local_on_ = true;
    size_t station_ = 0; // library_->stations.size() es radio apagada
    Clock::time_point last_{};
    Clock::duration elapsed_{};
    bool running_ = false, vehicle_ = false;
    Source source_ = Source::game;
    std::atomic<bool> custom_{false};
    std::atomic<int> volume_{100};
    std::atomic<uint32_t> generation_{0};
    Plan plan_;
    Queue queue_;
};

Player::Player(Settings settings, fs::path cache, fs::path state) : settings_(std::move(settings)), state_(std::move(state)), cache_(std::move(cache)) {
    if (!state_.empty()) {
        for (size_t i = 0; i < positions_.size(); ++i) {
            std::ifstream in(position_path(i));
            in >> positions_[i].frame >> std::quoted(positions_[i].path);
        }
    }
}

void Player::shutdown() {
    if (!playback_.joinable()) return;
    playback_.request_stop();
    indexing_.request_stop();
    changed_.notify_all();
    playback_.join();
    indexing_.join();
    checkpoint();
}

const Playlist* Player::station() const {
    if (!library_ || station_ >= library_->stations.size()) return nullptr;
    const auto& s = library_->stations[station_];
    return s.playable_station() ? &s : nullptr;
}

void Player::save_local() {
    if (!playlist(source_) || !plan_.playlist) return;
    const auto& songs = plan_.playlist->tracks;
    const auto at = queue_.heard(plan_.generation, plan_.start);
    if (at.index >= songs.size()) return;
    position().path = utf8(songs[at.index].path);
    position().frame = at.frame;
}

void Player::checkpoint() {
    if (state_.empty()) return;
    // The Music library keeps its bookmark when you switch to the F7 folder.
    std::array<Bookmark, 2> snapshot;
    {
        std::lock_guard lock(mu_);
        save_local();
        snapshot = positions_;
    }
    for (size_t i = 0; i < snapshot.size(); ++i) {
        if (snapshot[i].path.empty()) continue;
        std::ostringstream out;
        out << snapshot[i].frame << ' ' << std::quoted(snapshot[i].path) << '\n';
        std::string text = std::move(out).str();
        if (text != persisted_[i]) {
            store_file(position_path(i), text);
            persisted_[i] = std::move(text);
        }
    }
}

void Player::plan() {
    Plan p;
    if (library_ && playlist(source_) && local_on_ && !library_->local.tracks.empty()) {
        p.playlist = {library_, &library_->local};
        const auto& tracks = p.playlist->tracks;
        const auto it = std::ranges::find_if(tracks, [&](const Track& t) { return utf8(t.path) == position().path; });
        if (it != tracks.end()) {
            p.start.index = it - tracks.begin();
            if (position().frame < it->info.frames) p.start.frame = position().frame;
            else p.start.index = (p.start.index + 1) % tracks.size();
        }
    } else if (source_ == Source::stations && vehicle_) {
        if (const auto* s = station()) {
            p.playlist = {library_, s};
            const auto at = std::chrono::duration_cast<std::chrono::microseconds>(elapsed_).count() * sample_rate / 1000000 % s->ends.back();
            const auto it = std::ranges::upper_bound(s->ends, uint64_t(at));
            p.start.index = it - s->ends.begin();
            p.start.frame = at - (it == s->ends.begin() ? 0 : *std::prev(it));
        }
    }
    p.generation = plan_.generation + 1;
    plan_ = std::move(p);
    generation_.store(plan_.generation, std::memory_order_release);
    changed_.notify_all();
}

void Player::select(Source source, int volume) {
    volume_.store(std::clamp(volume, 0, 100), std::memory_order_relaxed);
    std::lock_guard lock(mu_);
    if (source == source_) return;
    save_local();
    if ((source_ == Source::folder) != (source == Source::folder)) {
        library_.reset();
        station_ = 0;
        local_on_ = true;
    }
    source_ = source;
    custom_.store(source != Source::game, std::memory_order_release);
    if (source != Source::game && !library_) {
        scan_requested_ = true;
        if (!playback_.joinable()) {
            playback_ = std::jthread([this](std::stop_token stop) { decode(stop); });
            indexing_ = std::jthread([this](std::stop_token stop) { scan(stop, cache_); });
        }
    }
    if (source == Source::game) running_ = false;
    plan();
}

void Player::tick(bool running, bool vehicle) {
    if (!custom_.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mu_);
    const auto now = Clock::now();
    if (running_ && last_ != Clock::time_point{}) elapsed_ += now - last_;
    last_ = now;
    if (running_ != running) {
        running_ = running;
        changed_.notify_all();
    }
    if (vehicle_ != vehicle) {
        vehicle_ = vehicle;
        if (source_ == Source::stations) plan();
        else changed_.notify_all();
    }
}

void Player::control(Command command) {
    std::lock_guard lock(mu_);
    if (!vehicle_ || !library_) return;
    if (source_ == Source::stations && command == Command::next) {
        const auto size = library_->stations.size();
        do { station_ = station_ < size ? station_ + 1 : 0; }
        while (station_ < size && !station());
        plan();
    } else if (playlist(source_)) {
        if (command == Command::toggle) {
            save_local();
            local_on_ = !local_on_;
        } else {
            const auto& list = library_->local.tracks;
            if (list.empty()) return;
            save_local();
            const auto at = std::ranges::find_if(list, [&](const Track& t) { return utf8(t.path) == position().path; });
            size_t next = 0;
            if (at != list.end()) next = (at - list.begin() + (command == Command::next ? 1 : list.size() - 1)) % list.size();
            position().path = utf8(list[next].path);
            position().frame = 0;
            local_on_ = true;
        }
        plan();
    }
}

Display Player::display() {
    std::lock_guard lock(mu_);
    Display d;
    if (source_ == Source::game) return d;
    if (!library_) { d.indexing = true; return d; }
    if (playlist(source_)) {
        d.tracks = library_->local.tracks.size();
        d.empty = !d.tracks;
        d.off = !local_on_;
    } else if (const auto* s = station()) d.station = s->name;
    else {
        d.off = true;
        d.empty = std::ranges::none_of(library_->stations, &Playlist::playable_station);
    }
    if (plan_.playlist) {
        const auto at = queue_.heard(plan_.generation, plan_.start);
        if (at.index < plan_.playlist->tracks.size()) d.track = plan_.playlist->tracks[at.index].info.label;
    }
    return d;
}

std::vector<std::string> Player::station_status(bool spanish) {
    std::lock_guard lock(mu_);
    std::vector<std::string> lines;
    if (source_ == Source::folder) return {spanish ? "Elige Estaciones personalizadas" : "Select Custom stations"};
    if (settings_.station_folders.empty()) {
        lines.emplace_back(spanish ? "Añade carpetas en port.toml" : "Add folders in port.toml");
        return lines;
    }
    if (!library_) {
        for (size_t i = 0; i < settings_.station_folders.size(); ++i) {
            const auto& folders = settings_.station_folders;
            std::string name = i < settings_.station_names.size() ? settings_.station_names[i] : "";
            if (name.empty()) {
                const auto path = from_utf8(folders[i]).lexically_normal();
                name = utf8(path.filename().empty() ? path.parent_path().filename() : path.filename());
            }
            const char* status = source_ == Source::game ? (spanish ? "Elige una fuente de usuario" : "Select a user source")
                                                        : (spanish ? "Buscando canciones..." : "Scanning for tracks...");
            lines.push_back(name + " - " + status);
        }
        return lines;
    }
    for (const auto& s : library_->stations) {
        const auto count = s.tracks.size();
        auto line = s.name + " (" + std::to_string(count);
        if (!s.playable_station()) line += (spanish ? " de " : " of ") + std::to_string(minimum_tracks);
        line += ")";
        if (!s.accessible) line += spanish ? " - Carpeta inaccesible" : " - Folder unavailable";
        lines.push_back(std::move(line));
    }
    return lines;
}

void Player::publish(Library next, bool folder) {
    std::lock_guard lock(mu_);
    if (folder != (source_ == Source::folder)) return; // source changed while scanning

    if (library_ && same(library_->local, next.local) && std::ranges::equal(library_->stations, next.stations, same)) return;
    const auto* prior = source_ == Source::stations ? station() : library_ ? &library_->local : nullptr;
    const bool was_off = library_ && !station();
    const auto previous = library_;
    save_local();
    library_ = std::make_shared<const Library>(std::move(next));
    if (was_off) station_ = library_->stations.size();
    else {
        while (station_ < library_->stations.size() && !station()) ++station_;
    }
    std::fprintf(stderr, "[radio] biblioteca local: %zu\n", library_->local.tracks.size());
    for (const auto& s : library_->stations) {
        if (s.playable_station()) std::fprintf(stderr, "[radio] %s: %zu pistas\n", s.name.c_str(), s.tracks.size());
        else std::fprintf(stderr, "[radio] %s: %zu de %zu%s\n", s.name.c_str(), s.tracks.size(), minimum_tracks,
                          s.accessible ? "" : " (carpeta inaccesible)");
    }
    const auto* current = source_ == Source::stations ? station() : &library_->local;
    if (!prior || !current || !same(*prior, *current)) plan();
}

void Player::scan(std::stop_token stop, fs::path cache) {
    Scanner scanner(std::move(cache));
    auto next = Clock::time_point::max();
    while (!stop.stop_requested()) {
        std::unique_lock lock(mu_);
        changed_.wait_for(lock, stop, 2s, [&] { return scan_requested_; });
        const bool folder = source_ == Source::folder;
        const bool scan_now = scan_requested_ || (custom_ && Clock::now() >= next);
        scan_requested_ = false;
        auto failed = scan_now ? failed_ : std::map<fs::path, Stamp>{};
        lock.unlock();
        if (stop.stop_requested()) break;
        if (scan_now) {
            try {
                const auto start = SDL_GetTicks();
                std::fprintf(stderr, "[radio] indexado inicio %llu ms\n", static_cast<unsigned long long>(start));
                Settings settings = settings_;
                if (folder) {
                    auto path = f7_folder(state_);
                    if (path.empty()) {
                        std::fprintf(stderr, "[radio] F7 folder unavailable\n");
                        if (!stop.stop_requested()) publish({}, true);
                        next = Clock::now() + 30s;
                        continue;
                    }
                    settings.folder = utf8(path);
                    settings.recursive = true;
                }
                Library library = scanner.scan(settings, failed, stop, folder ? ScanScope::local : ScanScope::all);
                const auto end = SDL_GetTicks();
                std::fprintf(stderr, "[radio] indexado fin %llu ms (%llu ms)\n",
                             static_cast<unsigned long long>(end), static_cast<unsigned long long>(end - start));
                if (!stop.stop_requested()) publish(std::move(library), folder);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "[radio] biblioteca: %s\n", e.what());
            }
            next = Clock::now() + 30s;
        }
        checkpoint();
    }
}

void Player::decode(std::stop_token stop) {
    Plan work;
    Location at;
    size_t failures = 0;
    std::unique_ptr<Decoder> decoder;
    size_t w = 0;
    while (!stop.stop_requested()) {
        {
            std::unique_lock lock(mu_);
            changed_.wait(lock, stop, [&] {
                return work.generation != plan_.generation || (plan_.playlist && vehicle_ && running_ && failures < plan_.playlist->tracks.size());
            });
            if (stop.stop_requested()) break;
            if (work.generation != plan_.generation) {
                work = plan_;
                at = work.start;
                failures = 0;
                decoder.reset();
            }
            if (!work.playlist || !vehicle_ || !running_) continue;
        }
        if (w - queue_.read.load(std::memory_order_acquire) >= queue_.blocks.size()) {
            std::this_thread::sleep_for(4ms);
            continue;
        }
        const auto& song = work.playlist->tracks[at.index];
        auto& b = queue_.blocks[w % queue_.blocks.size()];
        size_t n = 0;
        DecodeGuard guard{&generation_, work.generation, stop};
        try {
            if (!decoder) decoder = std::make_unique<Decoder>(song.path, song.info.format, at.frame, guard);
            n = decoder->read(b.pcm);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[radio] lectura: %s\n", e.what());
        }
        if (guard.cancelled()) continue;
        if (n) {
            b.frames = n;
            b.generation = work.generation;
            b.location = (uint64_t(at.index) << position_bits) | (at.frame & frame_mask);
            at.frame += n;
            queue_.written.store(++w, std::memory_order_release);
            failures = 0;
        } else {
            // Algunas duraciones MP3 incluyen el relleno final del codificador.
            if (!at.frame || at.frame + sample_rate < song.info.frames) {
                std::lock_guard lock(mu_);
                const auto already = failed_.find(song.path);
                if (already == failed_.end() || already->second != song.stamp) {
                    failed_.insert_or_assign(song.path, song.stamp);
                    std::fprintf(stderr, "[radio] pista ilegible: %s\n", utf8(song.path).c_str());
                    scan_requested_ = true;
                    changed_.notify_all();
                }
                ++failures;
            }
            at = {(at.index + 1) % work.playlist->tracks.size(), 0};
            decoder.reset();
        }
    }
}

// Se conserva hasta que se cierra el mezclador. El callback no toma el mutex del reproductor.
std::unique_ptr<Player>& player() {
    static auto* p = new std::unique_ptr<Player>;
    return *p;
}

void fill(std::span<int16_t> pcm) noexcept { player()->fill(pcm); }

}  // namespace

void start(const Settings& settings, const fs::path& cache, const fs::path& state) {
    player() = std::make_unique<Player>(settings, cache, state);
    select(settings.source, settings.volume);
}
void stop() { if (player()) player()->shutdown(); }
void rescan() { if (player()) player()->rescan(); }

bool open_folder() {
    if (!player()) return false;
    const auto path = player()->folder();
    if (path.empty()) return false;
    // Encode bytes for a local file URI. Never pass a pathname to the shell.
    const auto bytes = path.generic_u8string();
    std::string uri = "file://";
    if (!bytes.empty() && bytes.front() != '/') uri += '/';
    constexpr char hex[] = "0123456789ABCDEF";
    for (unsigned char c : bytes) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '/' || c == ':' || c == '-' || c == '_' || c == '.' || c == '~') uri += char(c);
        else { uri += '%'; uri += hex[c >> 4]; uri += hex[c & 15]; }
    }
    return SDL_OpenURL(uri.c_str());
}
void select(Source source, int volume) {
    if (!player()) return;
    player()->select(source, volume);
    replace_guest_radio(source == Source::game ? nullptr : fill);
}
void tick(bool running, bool vehicle) { if (player()) player()->tick(running, vehicle); }
void control(Command command) { if (player()) player()->control(command); }
Display display() { return player() ? player()->display() : Display{}; }
std::vector<std::string> station_status(bool spanish) {
    return player() ? player()->station_status(spanish) : std::vector<std::string>{};
}

}  // namespace host::radio

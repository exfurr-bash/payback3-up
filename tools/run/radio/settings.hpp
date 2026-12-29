#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace host::radio {

enum class Source { game, local, stations, folder };
inline constexpr bool playlist(Source s) { return s == Source::local || s == Source::folder; }
inline constexpr const char* source_names[] = {"juego", "local", "estaciones", "f7"};
inline constexpr std::size_t minimum_tracks = 5;

struct Settings {
    Source source = Source::game;
    int volume = 100;
    std::string folder;
    bool recursive = true, shuffle = false;
    std::vector<std::string> station_folders, station_names;
};

}  // namespace host::radio

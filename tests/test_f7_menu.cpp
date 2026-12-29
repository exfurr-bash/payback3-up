// Compile with only the F7 headers and a C++20 standard library.
#include "f7_menu.hpp"
#include <cassert>
#include <cstdio>

int main() {
    using namespace host::f7;
    BackButton back;
    back.press(0);
    assert(back.poll(499, false) == BackButton::ignore);
    assert(back.poll(499, true) == BackButton::tap);
    assert(back.poll(500, true) == BackButton::ignore);
    back.press(1000);
    back.press(1100);
    assert(back.poll(1500, false) == BackButton::hold);
    assert(back.poll(1501, true) == BackButton::ignore);
    back.press(2000);
    back.cancel();
    assert(back.poll(2500, true) == BackButton::ignore);

    State s;
    assert(menu_lines(s, true, {}, 0, "").empty());
    assert(menu_lines(s, true, {}, 0, "Saved").at(0).second == "Saved");
    s.open = true;
    assert(menu_lines(s, false, {}, 0, "").at(2).first.ends_with("Repair now"));
    navigate(s, "Tab");
    navigate(s, "rightshoulder");
    navigate(s, "dpright");
    assert(s.row == radio_source && navigate(s, "x") == Navigation::previous);
    assert(menu_lines(s, false, {}, 0, "").at(1).second == "Unavailable");
    using A = RadioAction;
    assert(radio_action(s, {}, radio_source, 1).kind == A::none);
    RadioView v;
    v.source = Music::game;
    v.volume = 100;
    assert(radio_action(s, v, radio_source, -1).source == Music::stations);
    assert(radio_action(s, v, radio_toggle, 1).kind == A::none);
    assert(radio_action(s, v, radio_folder, 1).kind == A::folder);
    v.source = radio_action(s, v, radio_source, 1).source;
    assert(v.source == Music::folder);
    assert(radio_action(s, v, radio_volume, 1).volume == 0);
    v.volume = 0;
    assert(radio_action(s, v, radio_volume, -1).volume == 100);
    assert(radio_action(s, v, radio_next, 1).kind == A::none);
    v.active = true;
    v.indexing = true;
    assert(menu_lines(s, false, {}, 0, "", v).at(9).second == "Scanning...");
    v.indexing = false;
    v.empty = true;
    assert(menu_lines(s, false, {}, 0, "", v).at(10).second == "No playable tracks");
    v.empty = false;
    v.tracks = 2;
    v.title = std::string(24, 'a') + "éxyz";
    auto lines = menu_lines(s, false, {}, 0, "", v);
    assert(lines.at(9).second == "2" && lines.at(10).second == std::string(24, 'a') + "...");
    v.title = "Track\nOne";
    assert(menu_lines(s, false, {}, 0, "", v).at(10).second == "Track One");
    s.change(language, 1);
    assert(menu_lines(s, false, {}, 0, "", v).at(1).second == "Pasta F7");
    navigate(s, "Right");
    assert(s.row == weather);
    assert(menu_lines(s, true, {1, 1000}, 90500, "").at(7).second == "1 s");
    assert(navigate(s, "b") == Navigation::close);
    std::puts("F7 menu: standalone input, HUD, radio and missing service OK");
}

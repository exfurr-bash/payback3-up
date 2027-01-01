// Compile with only the F7 headers and a C++20 standard library.
#include "f7_menu.hpp"
#include <cassert>
#include <cstdio>
#include <sstream>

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
    assert(navigate(s, "Home") == Navigation::none && s.row == count);
    assert(navigate(s, "Return") == Navigation::none && navigate(s, "x") == Navigation::none);
    navigate(s, "dpdown");
    assert(!s.toggle_pin() && s.rows() == 0);
    navigate(s, "dpleft");
    assert(s.row == weather && navigate(s, "y") == Navigation::pin && s.toggle_pin());
    navigate(s, "Left");
    assert(s.row == radio_source && navigate(s, "F") == Navigation::pin && s.toggle_pin());
    navigate(s, "rightstick");
    assert(s.row == weather && s.rows() == 2);
    navigate(s, "dpup");
    assert(s.row == radio_source && navigate(s, "x") == Navigation::previous);
    std::stringstream saved;
    s.save(saved);
    State restored;
    assert(restored.load(saved) && restored.pins == s.pins);
    assert(s.toggle_pin() && s.row == weather);
    assert(s.toggle_pin() && s.row == count);
    s.next_page(-favorites_page);
    for (size_t i = 0; i < max_pins; ++i) {
        assert(s.toggle_pin());
        s.next_row(1);
    }
    assert(!s.toggle_pin() && s.pins.size() == max_pins);
    std::ostringstream plain;
    State{}.save(plain);
    for (auto invalid : {"F7-PINS-1 1 -1", "F7-PINS-1 2 1 1", "F7-PINS-1 9", "F7-PINS-1 1 999", "junk"}) {
        std::istringstream in(plain.str() + invalid);
        assert(!s.load(in) && s.pins.size() == max_pins && s.value(language));
    }
    Profiles p;
    p.edit();
    p.type("dpup");
    p.type("dpright");
    p.type("Z");
    p.type("x");
    assert(p.chosen_name() == "B" && p.type("a") == Profiles::commit);
    assert(p.type("Escape") == Profiles::cancel);
    std::puts("F7: pin limits, empty pages, saved favorites and profile naming OK");
    std::puts("F7 menu: standalone input, HUD, radio and missing service OK");
}

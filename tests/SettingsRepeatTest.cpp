#include "input/SettingsRepeat.hpp"
#include "config/InputBindings.hpp"

#include <cstdio>
#include <cstdlib>

namespace {
void check(bool ok, const char *message) {
  if (!ok) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}
SDL_Event axis(int device, int index, int value) {
  SDL_Event e{};
  e.type = SDL_CONTROLLERAXISMOTION;
  e.caxis.which = device;
  e.caxis.axis = static_cast<Uint8>(index);
  e.caxis.value = static_cast<Sint16>(value);
  return e;
}
SDL_Event button(int device, bool down, Uint8 code) {
  SDL_Event e{};
  e.type = down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
  e.cbutton.which = device;
  e.cbutton.button = code;
  return e;
}
SDL_Event key(bool down, SDL_Keycode code, bool repeat = false) {
  SDL_Event e{};
  e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
  e.key.keysym.sym = code;
  e.key.repeat = repeat;
  return e;
}
} // namespace

int main() {
  using namespace launcher;
  using D = input::SettingsDirection;
  // Exercise all four stick directions with just one event per hold.
  for (const int index : {SDL_CONTROLLER_AXIS_LEFTX,
                          SDL_CONTROLLER_AXIS_LEFTY}) {
    for (const int sign : {-1, 1}) {
      input::SettingsRepeat held;
      const D expected = index == SDL_CONTROLLER_AXIS_LEFTX
                             ? (sign < 0 ? D::Decrease : D::Increase)
                             : (sign < 0 ? D::Up : D::Down);
      check(held.handleEvent(axis(10, index, sign * 25000), 0) == expected,
            "every stick direction acts immediately");
      check(!held.poll(319), "all directions wait 320ms like Home");
      check(held.poll(320) == expected, "all directions repeat at 320ms");
      check(!held.poll(469), "all directions wait 150ms between repeats");
      check(held.poll(470) == expected, "all directions repeat at 470ms");
      check(held.poll(620) == expected, "all directions keep repeating");
      held.handleEvent(axis(10, index, 0), 621);
      check(!held.poll(770), "recenter stops every stick direction");
    }
  }

  input::SettingsRepeat repeat;
  check(!repeat.poll(0), "idle must not repeat");
  check(repeat.handleEvent(key(true, SDLK_DOWN), 0) == D::Down,
        "first key press is immediate, including tick zero");
  check(!repeat.handleEvent(key(true, SDLK_DOWN, true), 100),
        "OS keyboard repeat must not double step");
  check(!repeat.poll(319), "initial delay is 320ms");
  check(repeat.poll(320) == D::Down, "first timed step");
  check(!repeat.poll(469), "interval is 150ms");
  check(repeat.poll(470) == D::Down, "second timed step");
  check(repeat.poll(10000) == D::Down, "late frame steps once");
  check(!repeat.poll(10000), "late frame must not catch up in a burst");
  repeat.handleEvent(key(false, SDLK_DOWN), 10001);
  check(!repeat.poll(20000), "release stops held key");

  // One tilt event must keep moving focus without any new controller events.
  check(repeat.handleEvent(axis(10, SDL_CONTROLLER_AXIS_LEFTY, 25000), 0)
            == D::Down,
        "downward tilt moves focus immediately");
  check(!repeat.poll(319), "held stick respects initial delay");
  check(repeat.poll(320) == D::Down, "held stick moves again at 320ms");
  check(repeat.poll(470) == D::Down, "held stick keeps moving at 470ms");
  check(repeat.poll(620) == D::Down, "held stick keeps moving at 620ms");
  repeat.handleEvent(axis(10, SDL_CONTROLLER_AXIS_LEFTY, 0), 621);
  check(!repeat.poll(1000), "recenter stops continuous focus movement");

  // Diagonal jitter must not masquerade as four separate presses.
  check(repeat.handleEvent(axis(10, 0, 25000), 0) == D::Increase,
        "horizontal stick retains value-adjustment behavior");
  check(!repeat.handleEvent(axis(10, 1, 25000), 1), "latch first axis");
  check(!repeat.handleEvent(axis(10, 0, 25001), 2), "ignore X jitter");
  check(!repeat.handleEvent(axis(10, 1, 25001), 3), "ignore Y jitter");
  check(!repeat.poll(319), "jitter must not bypass delay");
  check(repeat.poll(320) == D::Increase, "jitter must not reset delay");
  repeat.handleEvent(axis(10, 0, 0), 400);
  check(repeat.poll(470) == D::Down, "transfer axis without immediate burst");
  repeat.handleEvent(axis(10, 1, 0), 471);
  check(!repeat.poll(1000), "full recenter stops repeat");

  repeat.handleEvent(axis(10, 1, 25000), 0);
  repeat.handleEvent(axis(20, 1, 0), 100);
  check(repeat.poll(320) == D::Down, "other controller center is unrelated");
  check(repeat.handleEvent(axis(10, 1, -25000), 321) == D::Up,
        "reversal is a fresh direction");
  repeat.reset();
  repeat.handleEvent(button(10, true, SDL_CONTROLLER_BUTTON_DPAD_DOWN), 0);
  repeat.handleEvent(button(20, false, SDL_CONTROLLER_BUTTON_DPAD_DOWN), 100);
  check(repeat.poll(320) == D::Down, "other controller release is unrelated");
  repeat.handleEvent(button(10, false, SDL_CONTROLLER_BUTTON_DPAD_DOWN), 400);
  check(!repeat.poll(1000), "owner release stops repeat");

  for (const Uint32 type : {SDL_CONTROLLERDEVICEREMOVED,
                            SDL_JOYDEVICEREMOVED}) {
    repeat.handleEvent(axis(10, 1, 25000), 0);
    SDL_Event e{};
    e.type = type;
    e.cdevice.which = 20;
    repeat.handleEvent(e, 1);
    check(repeat.poll(320) == D::Down, "unrelated unplug keeps repeat");
    e.cdevice.which = 10;
    repeat.handleEvent(e, 321);
    check(!repeat.poll(1000), "owner unplug stops repeat");
  }
  for (const Uint32 type : {SDL_MOUSEMOTION, SDL_MOUSEBUTTONDOWN,
                            SDL_MOUSEBUTTONUP, SDL_MOUSEWHEEL}) {
    repeat.handleEvent(key(true, SDLK_DOWN), 0);
    SDL_Event e{};
    e.type = type;
    repeat.handleEvent(e, 1);
    check(!repeat.poll(320), "all mouse input stops repeat");
  }
  repeat.handleEvent(key(true, SDLK_DOWN), 0);
  SDL_Event lost{};
  lost.type = SDL_WINDOWEVENT;
  lost.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
  repeat.handleEvent(lost, 1);
  check(!repeat.poll(320), "focus loss stops repeat");
  repeat.handleEvent(key(true, SDLK_DOWN), 0);
  repeat.handleEvent(key(true, SDLK_RETURN), 1);
  check(!repeat.poll(320), "confirmation stops repeat");
  repeat.handleEvent(key(true, SDLK_DOWN), 0);
  repeat.handleEvent(button(10, true, SDL_CONTROLLER_BUTTON_A), 1);
  check(!repeat.poll(320), "controller confirmation stops repeat");
  repeat.handleEvent(key(true, SDLK_DOWN), 0);
  repeat.reset();
  check(!repeat.poll(320), "leaving settings or entering modal resets repeat");

  // Logical aliases must release only the physical key that owns the timer.
  const auto bindings = config::defaultInputBindings();
  const auto mapped = config::launcherMenuKey(bindings, SDLK_DOWN);
  check(repeat.handleEvent(key(true, SDLK_DOWN), 0, mapped) == D::Down,
        "launcher translation reaches navigation");
  repeat.handleEvent(key(false, SDLK_s), 1, SDLK_DOWN);
  check(repeat.poll(320) == D::Down, "alias release must not cancel owner");
  repeat.handleEvent(key(false, SDLK_DOWN), 321, SDLK_DOWN);
  check(!repeat.poll(1000), "physical owner release cancels translated key");
  repeat.handleEvent(key(true, SDLK_j), 0, SDLK_DOWN);
  check(repeat.poll(320) == D::Down, "custom direction binding repeats");
  repeat.handleEvent(key(false, SDLK_j), 321, SDLK_UNKNOWN);
  check(!repeat.poll(1000), "release works even if translation changes");
  // Menu pages latch a press without emitting, then repeat it.
  input::SettingsRepeat menu;
  check(menu.handleMenuEvent(axis(10, SDL_CONTROLLER_AXIS_LEFTY, 25000), 0) ==
            D::Down,
        "menu stick tilt moves focus immediately");
  check(!menu.poll(319), "menu stick waits for the repeat delay");
  check(menu.poll(320) == D::Down, "menu hold repeats without axis events");
  check(menu.poll(470) == D::Down, "menu hold keeps repeating");
  menu.handleMenuEvent(axis(10, SDL_CONTROLLER_AXIS_LEFTY, 0), 471);
  check(!menu.poll(620), "menu recenter stops focus repeat");
  // A held d-pad (and the handheld's stick, which arrives as one) is a single
  // press: the page steps on the press itself, so the latch must stay silent
  // and the timer must own the repeats.
  check(!menu.handleMenuEvent(
            button(10, true, SDL_CONTROLLER_BUTTON_DPAD_DOWN), 0),
        "menu d-pad press must not step twice");
  check(!menu.poll(319), "menu d-pad waits for the repeat delay");
  check(menu.poll(320) == D::Down, "menu d-pad repeats while held");
  check(menu.poll(470) == D::Down, "menu d-pad keeps repeating");
  menu.handleMenuEvent(button(10, true, SDL_CONTROLLER_BUTTON_DPAD_RIGHT), 500);
  check(!menu.poll(819), "a new d-pad direction restarts the delay");
  check(menu.poll(820) == D::Right, "the repeat follows the latest direction");
  menu.handleMenuEvent(button(10, false, SDL_CONTROLLER_BUTTON_DPAD_RIGHT),
                       900);
  check(!menu.poll(1000), "menu d-pad release stops repeat");
  check(menu.handleMenuEvent(axis(10, SDL_CONTROLLER_AXIS_LEFTX, -25000), 0) ==
            D::Decrease,
        "menu horizontal stick maps to left");
  menu.handleMenuEvent(button(10, true, SDL_CONTROLLER_BUTTON_A), 1);
  check(!menu.poll(320), "confirmation cancels menu stick repeat");
  check(menu.handleMenuEvent(axis(10, SDL_CONTROLLER_AXIS_LEFTX, 25000), 0) ==
            D::Increase,
        "menu horizontal stick maps to right");
  SDL_Event removed{};
  removed.type = SDL_CONTROLLERDEVICEREMOVED;
  removed.cdevice.which = 10;
  menu.handleMenuEvent(removed, 1);
  check(!menu.poll(320), "device removal cancels menu stick repeat");
  menu.handleMenuEvent(axis(10, SDL_CONTROLLER_AXIS_LEFTY, -25000), 0);
  SDL_Event lostMenu{};
  lostMenu.type = SDL_WINDOWEVENT;
  lostMenu.window.event = SDL_WINDOWEVENT_FOCUS_LOST;
  menu.handleMenuEvent(lostMenu, 1);
  check(!menu.poll(320), "focus loss cancels menu stick repeat");

  std::puts("Settings repeat timing, ownership and cancellation: PASS");
}

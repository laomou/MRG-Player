#pragma once

#include <SDL.h>
#include <array>
#include <optional>

namespace launcher::input {

enum class SettingsDirection { Up, Down, Left, Right, Decrease, Increase };

// Owns one held input, not page focus or the effect of a direction.
class SettingsRepeat {
public:
  // menuKey translates a keyboard binding without losing its physical identity.
  std::optional<SettingsDirection>
  handleEvent(const SDL_Event &event, Uint64 now,
              SDL_Keycode menuKey = SDLK_UNKNOWN);
  std::optional<SettingsDirection> poll(Uint64 now);
  // Other menus take a d-pad press as their first step and latch it here
  // without emitting, so poll() repeats the directions they already moved on.
  std::optional<SettingsDirection>
  handleMenuEvent(const SDL_Event &event, Uint64 now);
  void reset() noexcept;

private:
  enum class Source { Idle, Keyboard, Button, Axis };
  std::optional<SettingsDirection>
  press(Source source, SDL_JoystickID device, int code,
        SettingsDirection direction, Uint64 now);
  std::optional<SettingsDirection> axis(const SDL_ControllerAxisEvent &event,
                                        Uint64 now);
  void release(Source source, SDL_JoystickID device, int code);

  Source source_ = Source::Idle;
  SDL_JoystickID device_ = -1;
  int code_ = 0;
  SettingsDirection direction_ = SettingsDirection::Up;
  Uint64 next_ = 0;
  std::array<int, 2> axes_{};
};

} // namespace launcher::input

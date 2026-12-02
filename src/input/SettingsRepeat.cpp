#include "input/SettingsRepeat.hpp"
#include "input/MenuRepeatTiming.hpp"

namespace launcher::input {
namespace {
constexpr int kStickThreshold = 22000;
using Direction = SettingsDirection;

std::optional<Direction> keyDirection(SDL_Keycode key) {
  switch (key) {
  case SDLK_UP:
    return Direction::Up;
  case SDLK_DOWN:
    return Direction::Down;
  case SDLK_LEFT:
    return Direction::Left;
  case SDLK_RIGHT:
    return Direction::Right;
  default: return std::nullopt;
  }
}
std::optional<Direction> buttonDirection(Uint8 button) {
  switch (button) {
  case SDL_CONTROLLER_BUTTON_DPAD_UP:
    return Direction::Up;
  case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
    return Direction::Down;
  case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
    return Direction::Left;
  case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
    return Direction::Right;
  default: return std::nullopt;
  }
}
Direction axisDirection(int axis, int sign) {
  if (axis == SDL_CONTROLLER_AXIS_LEFTX)
    return sign < 0 ? Direction::Decrease : Direction::Increase;
  return sign < 0 ? Direction::Up : Direction::Down;
}
} // namespace

std::optional<SettingsDirection>
SettingsRepeat::handleMenuEvent(const SDL_Event &event, Uint64 now) {
  switch (event.type) {
  case SDL_CONTROLLERAXISMOTION:
    return axis(event.caxis, now);
  case SDL_CONTROLLERDEVICEREMOVED:
  case SDL_JOYDEVICEREMOVED: {
    const auto device = event.type == SDL_CONTROLLERDEVICEREMOVED
                            ? event.cdevice.which : event.jdevice.which;
    if ((source_ == Source::Axis || source_ == Source::Button) &&
        device_ == device)
      reset();
    break;
  }
  case SDL_WINDOWEVENT:
    if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST)
      reset();
    break;
  case SDL_CONTROLLERBUTTONDOWN: {
    const auto direction = buttonDirection(event.cbutton.button);
    if (direction) {
      // A d-pad direction is a single press: holding it sends nothing more,
      // and the handheld reports its stick this way. The page steps on the
      // press itself, so latch it without emitting and let poll() repeat it.
      (void)press(Source::Button, event.cbutton.which, event.cbutton.button,
                  *direction, now);
    } else {
      reset();
    }
    break;
  }
  case SDL_CONTROLLERBUTTONUP:
    release(Source::Button, event.cbutton.which, event.cbutton.button);
    break;
  case SDL_KEYDOWN:
  case SDL_KEYUP:
  case SDL_MOUSEMOTION:
  case SDL_MOUSEBUTTONDOWN:
  case SDL_MOUSEBUTTONUP:
  case SDL_MOUSEWHEEL:
  case SDL_QUIT:
    reset();
    break;
  default:
    break;
  }
  return std::nullopt;
}

void SettingsRepeat::reset() noexcept {
  source_ = Source::Idle;
  device_ = -1;
  code_ = 0;
  direction_ = Direction::Up;
  next_ = 0;
  axes_.fill(0);
}

std::optional<Direction>
SettingsRepeat::press(Source source, SDL_JoystickID device, int code,
                      Direction direction, Uint64 now) {
  if (source_ == source && device_ == device && code_ == code &&
      direction_ == direction)
    return std::nullopt;
  if (source_ != source || device_ != device)
    reset();
  source_ = source;
  device_ = device;
  code_ = code;
  direction_ = direction;
  next_ = now + kMenuRepeatDelayMs;
  return direction_;
}

void SettingsRepeat::release(Source source, SDL_JoystickID device, int code) {
  if (source_ == source && device_ == device && code_ == code)
    reset();
}

std::optional<Direction>
SettingsRepeat::axis(const SDL_ControllerAxisEvent &event, Uint64 now) {
  const int index = event.axis;
  if (index != SDL_CONTROLLER_AXIS_LEFTX &&
      index != SDL_CONTROLLER_AXIS_LEFTY)
    return std::nullopt;
  const int sign = event.value < -kStickThreshold
                       ? -1 : (event.value > kStickThreshold ? 1 : 0);
  if (source_ != Source::Axis || device_ != event.which) {
    if (sign == 0)
      return std::nullopt;
    auto result = press(Source::Axis, event.which, index,
                        axisDirection(index, sign), now);
    axes_[index] = sign;
    return result;
  }
  axes_[index] = sign;
  // Latch the first tilted axis. Alternating X/Y events are not new presses.
  if (index != code_)
    return std::nullopt;
  if (sign != 0)
    return press(Source::Axis, event.which, index,
                 axisDirection(index, sign), now);
  const int other = 1 - index;
  if (axes_[other] == 0) {
    reset();
  } else {
    // Keep the deadline when the remaining tilted axis takes over.
    code_ = other;
    direction_ = axisDirection(other, axes_[other]);
  }
  return std::nullopt;
}

std::optional<Direction>
SettingsRepeat::handleEvent(const SDL_Event &event, Uint64 now,
                            SDL_Keycode menuKey) {
  switch (event.type) {
  case SDL_KEYDOWN: {
    if (event.key.repeat != 0)
      return std::nullopt;
    const auto direction = keyDirection(
        menuKey == SDLK_UNKNOWN ? event.key.keysym.sym : menuKey);
    if (direction)
      return press(Source::Keyboard, -1, event.key.keysym.sym,
                   *direction, now);
    reset();
    break;
  }
  case SDL_KEYUP:
    release(Source::Keyboard, -1, event.key.keysym.sym);
    break;
  case SDL_CONTROLLERBUTTONDOWN: {
    const auto direction = buttonDirection(event.cbutton.button);
    if (direction)
      return press(Source::Button, event.cbutton.which, event.cbutton.button,
                   *direction, now);
    reset();
    break;
  }
  case SDL_CONTROLLERBUTTONUP:
    release(Source::Button, event.cbutton.which, event.cbutton.button);
    break;
  case SDL_CONTROLLERAXISMOTION:
    return axis(event.caxis, now);
  case SDL_CONTROLLERDEVICEREMOVED:
  case SDL_JOYDEVICEREMOVED: {
    const auto device = event.type == SDL_CONTROLLERDEVICEREMOVED
                            ? event.cdevice.which : event.jdevice.which;
    if ((source_ == Source::Button || source_ == Source::Axis) &&
        device_ == device)
      reset();
    break;
  }
  case SDL_WINDOWEVENT:
    if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST)
      reset();
    break;
  case SDL_MOUSEMOTION:
  case SDL_MOUSEBUTTONDOWN:
  case SDL_MOUSEBUTTONUP:
  case SDL_MOUSEWHEEL:
  case SDL_QUIT:
    reset();
    break;
  default:
    break;
  }
  return std::nullopt;
}

std::optional<Direction> SettingsRepeat::poll(Uint64 now) {
  if (source_ == Source::Idle || now < next_)
    return std::nullopt;
  next_ = now + kMenuRepeatIntervalMs;
  return direction_;
}

} // namespace launcher::input

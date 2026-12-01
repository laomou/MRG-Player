#include "input/MenuStickRepeat.hpp"

#include <cstdlib>

namespace launcher::input {
namespace {

constexpr int kPressThreshold = 22000;
constexpr int kReleaseThreshold = 12000;
constexpr std::uint64_t kRepeatIntervalMs = 240;

int directionFor(int value, int previous) noexcept {
  if (value < -kPressThreshold)
    return -1;
  if (value > kPressThreshold)
    return 1;
  if (std::abs(value) < kReleaseThreshold)
    return 0;
  return previous;
}

MenuDirection menuDirection(MenuStickAxis axis, int direction) noexcept {
  if (axis == MenuStickAxis::Horizontal)
    return direction < 0 ? MenuDirection::Left : MenuDirection::Right;
  return direction < 0 ? MenuDirection::Up : MenuDirection::Down;
}

} // namespace

std::optional<MenuDirection>
MenuStickRepeat::motion(MenuStickAxis axis, int value,
                        std::uint64_t now) noexcept {
  const int index = axis == MenuStickAxis::Horizontal ? 0 : 1;
  int &stored = index == 0 ? horizontal_ : vertical_;
  const int previous = stored;
  stored = directionFor(value, previous);

  if (stored == 0) {
    if (activeAxis_ != index)
      return std::nullopt;
    const int other = index == 0 ? vertical_ : horizontal_;
    if (other == 0) {
      activeAxis_ = -1;
      next_ = 0;
      return std::nullopt;
    }
    activeAxis_ = 1 - index;
    next_ = now + kRepeatIntervalMs;
    const MenuStickAxis otherAxis = activeAxis_ == 0
                                        ? MenuStickAxis::Horizontal
                                        : MenuStickAxis::Vertical;
    return menuDirection(otherAxis, other);
  }

  if (activeAxis_ == index && stored == previous)
    return std::nullopt;

  activeAxis_ = index;
  next_ = now + kRepeatIntervalMs;
  return menuDirection(axis, stored);
}

std::optional<MenuDirection>
MenuStickRepeat::tick(std::uint64_t now) noexcept {
  if (activeAxis_ < 0 || now < next_)
    return std::nullopt;
  const int direction = activeAxis_ == 0 ? horizontal_ : vertical_;
  if (direction == 0) {
    reset();
    return std::nullopt;
  }
  next_ = now + kRepeatIntervalMs;
  return menuDirection(activeAxis_ == 0 ? MenuStickAxis::Horizontal
                                        : MenuStickAxis::Vertical,
                       direction);
}

void MenuStickRepeat::reset() noexcept {
  horizontal_ = 0;
  vertical_ = 0;
  activeAxis_ = -1;
  next_ = 0;
}

} // namespace launcher::input

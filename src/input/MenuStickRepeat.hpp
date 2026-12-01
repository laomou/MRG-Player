#pragma once

#include <cstdint>
#include <optional>

namespace launcher::input {

enum class MenuStickAxis { Horizontal, Vertical };
enum class MenuDirection { Left, Right, Up, Down };

// Turns raw analog-stick motion into deterministic menu steps. A threshold
// crossing steps immediately, a held direction repeats at the HOME cadence,
// and returning to the dead zone stops all future steps.
class MenuStickRepeat {
public:
  [[nodiscard]] std::optional<MenuDirection>
  motion(MenuStickAxis axis, int value, std::uint64_t now) noexcept;
  [[nodiscard]] std::optional<MenuDirection>
  tick(std::uint64_t now) noexcept;
  void reset() noexcept;

private:
  int horizontal_ = 0;
  int vertical_ = 0;
  int activeAxis_ = -1;
  std::uint64_t next_ = 0;
};

} // namespace launcher::input

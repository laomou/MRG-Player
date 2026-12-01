#include "input/MenuStickRepeat.hpp"

#include <cassert>
#include <iostream>

using launcher::input::MenuDirection;
using launcher::input::MenuStickAxis;
using launcher::input::MenuStickRepeat;

int main() {
  MenuStickRepeat repeat;

  assert(repeat.motion(MenuStickAxis::Vertical, 25000, 100) ==
         MenuDirection::Down);
  assert(!repeat.motion(MenuStickAxis::Vertical, 25000, 120));
  assert(!repeat.tick(339));
  assert(repeat.tick(340) == MenuDirection::Down);
  assert(!repeat.tick(579));
  assert(repeat.tick(580) == MenuDirection::Down);

  // A small residual value stays held, but entering the release dead zone
  // cancels every future repeat immediately.
  assert(!repeat.motion(MenuStickAxis::Vertical, 15000, 600));
  assert(!repeat.motion(MenuStickAxis::Vertical, 0, 610));
  assert(!repeat.tick(1000));

  // Reversing direction steps immediately and restarts the cadence.
  assert(repeat.motion(MenuStickAxis::Horizontal, 25000, 1100) ==
         MenuDirection::Right);
  assert(repeat.motion(MenuStickAxis::Horizontal, -25000, 1110) ==
         MenuDirection::Left);
  assert(!repeat.tick(1349));
  assert(repeat.tick(1350) == MenuDirection::Left);

  repeat.reset();
  assert(!repeat.tick(2000));
  std::cout << "Menu stick repeat timing passed\n";
  return 0;
}

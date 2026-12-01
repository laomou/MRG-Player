#pragma once

#include <vector>

#include "game/GamePlatform.hpp"

namespace launcher::runtime::libretro {

struct CorePackage {
  game::GamePlatform platform;
  const char *core;
};

// Shared discovery and installation order, preferred core first.
const std::vector<CorePackage> &corePackages();

} // namespace launcher::runtime::libretro

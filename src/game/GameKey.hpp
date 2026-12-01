#pragma once

#include <string>

#include "game/GamePlatform.hpp"

namespace launcher::game {

// Identity follows ROM content within a platform, not its path or shelf slot.
struct GameKey {
  GamePlatform platform = GamePlatform::Unknown;
  std::string id;

  bool operator==(const GameKey &other) const noexcept {
    return platform == other.platform && id == other.id;
  }
  bool operator!=(const GameKey &other) const noexcept {
    return !(*this == other);
  }
};

} // namespace launcher::game

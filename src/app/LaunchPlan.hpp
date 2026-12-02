#pragma once

#include <optional>
#include <string>

#include "app/LaunchOptions.hpp"
#include "library/GameLibrary.hpp"

namespace launcher {

enum class LaunchMode { Launcher, DirectGame };
enum class GameExit { ReturnToLibrary, QuitApplication };

// What this invocation is: the library, or one ROM opened by the desktop.
// Resolving the ROM is part of the plan so Application only consumes a
// decision that tests can exercise without a window or an event loop.
struct LaunchPlan {
  LaunchMode mode = LaunchMode::Launcher;
  GameExit exitAfterGame = GameExit::ReturnToLibrary;
  std::optional<library::GameEntry> game;
  std::string error;

  [[nodiscard]] bool directGame() const noexcept {
    return mode == LaunchMode::DirectGame;
  }
  [[nodiscard]] bool quitsAfterGame() const noexcept {
    return exitAfterGame == GameExit::QuitApplication;
  }
};

[[nodiscard]] LaunchPlan makeLaunchPlan(const LaunchOptions &options);

} // namespace launcher

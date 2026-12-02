#include "app/LaunchPlan.hpp"

#include <filesystem>
#include <system_error>
#include <utility>

#include "game/GamePlatform.hpp"
#include "util/Utf8Path.hpp"

namespace launcher {
namespace {

using library::GameEntry;

GameEntry directGameEntry(const std::string &path) {
  const game::GamePlatform platform = game::detectPlatform(path);
  // The content id matches what an import would hand out, so the same card
  // ROM keeps its saves and play time whichever way it is started.
  std::string id = library::contentIdForPath(path, platform);
  if (id.empty())
    id = paths::toUtf8(paths::fromUtf8(path).stem());
  return {std::move(id), library::titleForPath(path), path, platform};
}

} // namespace

LaunchPlan makeLaunchPlan(const LaunchOptions &options) {
  LaunchPlan plan;
  if (!options.directGame || options.romPath.empty())
    return plan;

  plan.mode = LaunchMode::DirectGame;
  plan.exitAfterGame = GameExit::QuitApplication;

  std::error_code romError;
  if (!std::filesystem::is_regular_file(paths::fromUtf8(options.romPath),
                                        romError)) {
    plan.error = "Cannot open ROM: " + options.romPath;
    return plan;
  }

  plan.game = directGameEntry(options.romPath);
  return plan;
}

} // namespace launcher

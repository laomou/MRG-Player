#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "runtime/libretro/CoreInstaller.hpp"

namespace launcher::runtime::libretro {

struct CoreStatus {
  std::string libraryName;
  std::uintmax_t bytes = 0;
  bool installed = false;
  bool installing = false;
};

// Called from the launcher thread. Owns one installation until its result is
// consumed; destruction waits for any pending install before releasing it.
class CoreManager {
public:
  CoreManager();
  ~CoreManager();
  CoreManager(const CoreManager &) = delete;
  CoreManager &operator=(const CoreManager &) = delete;

  // Presence only: never loads a core or extracts an archive.
  [[nodiscard]] CoreStatus inspect(game::GamePlatform platform) const;
  [[nodiscard]] bool busy() const;
  // ok means accepted, not installed. Rejection preserves pending work.
  [[nodiscard]] InstallOutcome startInstall(game::GamePlatform platform);
  // Each accepted install yields exactly one result. poll never blocks.
  [[nodiscard]] std::optional<InstallOutcome> poll();
  // Shutdown may wait explicitly before SDL is torn down.
  std::optional<InstallOutcome> finishInstall();

private:
  struct Job;
  std::unique_ptr<Job> job_;
};

} // namespace launcher::runtime::libretro

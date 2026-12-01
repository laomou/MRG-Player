#include "runtime/libretro/CoreManager.hpp"

#include <atomic>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <utility>

#include <SDL.h>

#include "config/AppPaths.hpp"
#include "runtime/libretro/CoreDiscovery.hpp"
#include "util/Utf8Path.hpp"

namespace launcher::runtime::libretro {

struct CoreManager::Job {
  CorePackage package;
  std::string directory;
  SDL_Thread *thread = nullptr;
  std::atomic<bool> done{false};
  InstallOutcome outcome;

  static int run(void *data) {
    auto &job = *static_cast<Job *>(data);
    try {
      job.outcome = installCore(job.package, job.directory);
    } catch (const std::exception &error) {
      job.outcome = {false, error.what()};
    } catch (...) {
      job.outcome = {false, "Core installation failed"};
    }
    job.done.store(true);
    return 0;
  }
};

CoreManager::CoreManager() = default;
CoreManager::~CoreManager() { finishInstall(); }

bool CoreManager::busy() const { return job_ != nullptr; }

CoreStatus CoreManager::inspect(game::GamePlatform platform) const {
  CoreStatus status;
  const auto candidates = coreCandidates(platform);
  if (!candidates.empty())
    status.libraryName = candidates.front();
  const auto location = inspectCore(platform);
  status.installed = !location.path.empty();
  if (status.installed) {
    status.libraryName = location.libraryName;
    std::error_code error;
    const auto bytes = std::filesystem::file_size(
        paths::fromUtf8(location.path), error);
    if (!error)
      status.bytes = bytes;
  }
  status.installing = job_ && job_->package.platform == platform;
  return status;
}

InstallOutcome CoreManager::startInstall(game::GamePlatform platform) {
  if (busy())
    return {false, "A core installation is already pending"};
#if !defined(MRG_ENABLE_CORE_DOWNLOAD) || !MRG_ENABLE_CORE_DOWNLOAD
  (void)platform;
  return {false, "This build ships its cores; runtime downloads are disabled"};
#else
  const CorePackage *chosen = nullptr;
  for (const auto &package : corePackages()) {
    if (package.platform == platform) {
      chosen = &package;
      break;
    }
  }
  if (chosen == nullptr)
    return {false, "No core is configured for this platform"};
  std::string directory;
  if (const char *custom = std::getenv("MRG_CORES_DIR");
      custom != nullptr && custom[0] != '\0') {
    directory = custom;
  } else {
    const auto root = config::dataRoot();
    if (root.empty())
      return {false, "Cannot locate the core installation directory"};
    directory = paths::toUtf8(paths::fromUtf8(root) / "cores");
  }
  auto job = std::make_unique<Job>();
  job->package = *chosen;
  job->directory = std::move(directory);
  job->thread = SDL_CreateThread(Job::run, "core-install", job.get());
  if (job->thread == nullptr)
    return {false, SDL_GetError()};
  job_ = std::move(job);
  return {true, {}};
#endif
}

std::optional<InstallOutcome> CoreManager::poll() {
  if (!job_ || !job_->done.load())
    return std::nullopt;
  return finishInstall();
}

std::optional<InstallOutcome> CoreManager::finishInstall() {
  if (!job_)
    return std::nullopt;
  SDL_WaitThread(job_->thread, nullptr);
  auto outcome = std::move(job_->outcome);
  job_.reset();
  return outcome;
}

} // namespace launcher::runtime::libretro

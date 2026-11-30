#include "util/Updater.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#endif

#include "util/Download.hpp"
#include "util/Sha256.hpp"
#include "util/Utf8Path.hpp"
#include "util/Version.hpp"
#include "util/ZipArchive.hpp"

namespace launcher::util {
namespace {
namespace fs = std::filesystem;

// The release list carries the tags, and the assets hang off each tag. Asking
// for the list rather than "/releases/latest" is deliberate: the newest build
// can be published as a prerelease, which "/latest" skips.
constexpr const char *kReleasesUrl =
    "https://api.github.com/repos/laomou/MRG-Player/releases?per_page=10";
constexpr const char *kReleaseDownloadBase =
    "https://github.com/laomou/MRG-Player/releases/download/";
constexpr std::uint64_t kMaximumListBytes = 256U * 1024U;
constexpr std::uint64_t kMaximumSumsBytes = 64U * 1024U;
constexpr std::uint64_t kMaximumArchiveBytes = 64U * 1024U * 1024U;
// The pak unpacks to about 29 MiB; the cap keeps a hostile archive from filling
// the card before it is rejected.
constexpr std::uint64_t kMaximumUnpackedBytes = 96U * 1024U * 1024U;
constexpr const char *kLauncherName = "mrg-player";
constexpr const char *kStagedName = "MRGPlayer.new";

std::string readText(const fs::path &path) {
  std::ifstream file(path, std::ios::binary);
  if (!file)
    return {};
  return std::string(std::istreambuf_iterator<char>(file),
                     std::istreambuf_iterator<char>());
}

std::vector<std::string> releaseTags(const std::string &json) {
  std::vector<std::string> tags;
  const std::string key = "\"tag_name\"";
  std::size_t at = 0;
  while ((at = json.find(key, at)) != std::string::npos) {
    at += key.size();
    at = json.find(':', at);
    if (at == std::string::npos)
      break;
    at = json.find('"', at);
    if (at == std::string::npos)
      break;
    const std::size_t begin = at + 1;
    const std::size_t end = json.find('"', begin);
    if (end == std::string::npos)
      break;
    tags.push_back(json.substr(begin, end - begin));
    at = end + 1;
  }
  return tags;
}

// The checksum file lists "<sha256>  <file name>", one archive per line.
std::string expectedChecksum(const std::string &sums, const std::string &name) {
  std::size_t at = 0;
  while (at < sums.size()) {
    const std::size_t end = sums.find('\n', at);
    const std::string line =
        sums.substr(at, end == std::string::npos ? std::string::npos : end - at);
    at = end == std::string::npos ? sums.size() : end + 1;
    if (line.size() < 66 || line.find(name) == std::string::npos)
      continue;
    const std::size_t space = line.find(' ');
    if (space != 64)
      continue;
    std::string hash = line.substr(0, 64);
    for (char &character : hash) {
      if (character >= 'A' && character <= 'F')
        character = static_cast<char>(character - 'A' + 'a');
    }
    return hash;
  }
  return {};
}

std::string assetName(const std::string &version) {
  return "mrg-player-" + version + "-trimui-brick.zip";
}

// The release packs the pak under one top-level folder, and that folder is not
// part of the pak: dropping it is what makes the staged tree ready to be
// renamed over the running one. Take whatever prefix every file shares instead
// of naming the folder here, which is how the updater once staged nothing.
std::string archiveRoot(const std::vector<ZipEntry> &entries) {
  std::string root;
  for (const ZipEntry &entry : entries) {
    if (entry.isDirectory())
      continue;
    const std::size_t slash = entry.name.find('/');
    if (slash == std::string::npos)
      return {};
    const std::string prefix = entry.name.substr(0, slash + 1);
    if (root.empty())
      root = prefix;
    else if (root != prefix)
      return {};
  }
  return root;
}

bool unpackArchive(const std::string &archivePath, const fs::path &staging,
                   std::string &error) {
  ZipArchive archive;
  if (!archive.open(archivePath, error))
    return false;
  std::error_code ec;
  fs::remove_all(staging, ec);
  ec.clear();
  fs::create_directories(staging, ec);
  if (ec) {
    error = "Cannot create the staging folder";
    return false;
  }
  std::uint64_t unpacked = 0;
  std::size_t files = 0;
  std::vector<std::uint8_t> content;
  const std::string root = archiveRoot(archive.entries());
  for (const ZipEntry &entry : archive.entries()) {
    if (entry.isDirectory() || entry.name.rfind(root, 0) != 0)
      continue;
    const std::string relative = entry.name.substr(root.size());
    if (relative.empty())
      continue;
    ++files;
    if (!archive.extract(entry, content, kMaximumUnpackedBytes, error))
      return false;
    unpacked += content.size();
    if (unpacked > kMaximumUnpackedBytes) {
      error = "The update is larger than the staging area allows";
      return false;
    }
    const fs::path target = staging / paths::fromUtf8(relative);
    fs::create_directories(target.parent_path(), ec);
    ec.clear();
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    if (!out) {
      error = "Cannot write " + paths::toUtf8(target);
      return false;
    }
    out.write(reinterpret_cast<const char *>(content.data()),
              static_cast<std::streamsize>(content.size()));
    if (!out) {
      error = "Cannot finish writing " + paths::toUtf8(target);
      return false;
    }
#ifndef _WIN32
    // A launcher that lands without its execute bit cannot be started, and the
    // apply script that swaps it in has nothing to fall back on, so the mode
    // the release was packed with is restored here.
    const int permissions = entry.unixPermissions();
    if (permissions != 0)
      ::chmod(paths::toUtf8(target).c_str(), static_cast<mode_t>(permissions));
#endif
  }
  // An archive with nothing in it (or with a different top-level folder than
  // the last one) would otherwise stage fine and then be moved over the pak.
  if (files == 0) {
    error = "The update does not contain the pak";
    return false;
  }
  std::error_code missing;
  if (!fs::is_regular_file(staging / paths::fromUtf8(kLauncherName), missing)) {
    error = "The update does not contain the launcher";
    return false;
  }
  return true;
}

} // namespace

struct Updater::State {
  std::mutex mutex;
  UpdateStatus status;
  std::atomic<bool> done{false};
  // Set while a worker is in flight. done says the result is ready; running says
  // a phase is still going, so the next one has to wait.
  std::atomic<bool> running{false};

  std::string currentVersion;
  std::string tag;
  std::string version;
  Paths paths;
};

void Updater::completeOn(const std::shared_ptr<State> &state,
                             UpdatePhase phase, std::string version,
                             std::string message) {
  if (state == nullptr)
    return;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->status.phase = phase;
    state->status.version = version;
    state->status.message = message;
  }
  state->running.store(false, std::memory_order_release);
  state->done.store(true, std::memory_order_release);
}

bool Updater::busy() const {
  return state_ != nullptr && state_->running.load(std::memory_order_acquire);
}

bool Updater::poll(UpdateStatus &status) {
  if (state_ == nullptr || !state_->done.load(std::memory_order_acquire))
    return false;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    status = state_->status;
  }
  state_->done.store(false, std::memory_order_release);
  return true;
}

bool Updater::startCheck(std::string currentVersion, Paths paths,
                         std::string caBundle, bool allowInsecure) {
  if (busy() || paths.pakDirectory.empty() || paths.workDirectory.empty())
    return false;
  auto state = std::make_shared<State>();
  state->currentVersion = currentVersion;
  state->paths = std::move(paths);
  state->status.phase = UpdatePhase::Checking;
  state->running.store(true, std::memory_order_release);
  state_ = state;

  io::DownloadOptions options;
  options.caBundle = std::move(caBundle);
  options.allowInsecure = allowInsecure;

  std::thread([this, state, options,
               currentVersion = std::move(currentVersion)]() {
    const fs::path work = paths::fromUtf8(state->paths.workDirectory);
    std::error_code ec;
    fs::create_directories(work, ec);
    const std::string listPath = paths::toUtf8(work / "releases.json");
    std::uint64_t written = 0;
    std::string error;
    const io::DownloadStatus status = io::downloadFile(
        kReleasesUrl, listPath, kMaximumListBytes, written, error, options);
    const std::string json =
        status == io::DownloadStatus::Ok
            ? readText(paths::fromUtf8(listPath))
            : std::string();
    fs::remove(paths::fromUtf8(listPath), ec);
    if (status != io::DownloadStatus::Ok) {
      completeOn(state, UpdatePhase::Failed, {},
               error.empty() ? std::string("Cannot reach GitHub") : error);
      return;
    }
    std::string newest;
    for (const std::string &tag : releaseTags(json)) {
      if (newest.empty() || compareVersions(tag, newest) > 0)
        newest = tag;
    }
    if (newest.empty()) {
      completeOn(state, UpdatePhase::Failed, {}, "No release to compare with");
      return;
    }
    state->tag = newest;
    if (compareVersions(newest, currentVersion) > 0) {
      const std::string shown = displayVersion(newest);
      state->version = shown;
      completeOn(state, UpdatePhase::Available, shown, {});
    } else {
      completeOn(state, UpdatePhase::UpToDate, {}, {});
    }
  }).detach();
  return true;
}

bool Updater::startInstall(std::string caBundle, bool allowInsecure) {
  if (busy() || state_ == nullptr || state_->version.empty() ||
      state_->tag.empty())
    return false;
  auto state = std::make_shared<State>();
  state->currentVersion = state_->currentVersion;
  state->paths = state_->paths;
  state->tag = state_->tag;
  state->version = state_->version;
  state->status.phase = UpdatePhase::Downloading;
  state->status.version = state->version;
  state->running.store(true, std::memory_order_release);
  state_ = state;

  io::DownloadOptions options;
  options.caBundle = std::move(caBundle);
  options.allowInsecure = allowInsecure;

  std::thread([this, state, options]() {
    const fs::path work = paths::fromUtf8(state->paths.workDirectory);
    std::error_code ec;
    fs::create_directories(work, ec);
    const std::string name = assetName(state->version);
    const std::string base = std::string(kReleaseDownloadBase) + state->tag + "/";
    const std::string archivePath = paths::toUtf8(work / paths::fromUtf8(name));
    const std::string sumsPath = paths::toUtf8(work / "SHA256SUMS.txt");
    std::uint64_t written = 0;
    std::string error;
    if (io::downloadFile(base + name, archivePath, kMaximumArchiveBytes, written,
                         error, options) != io::DownloadStatus::Ok) {
      completeOn(state, UpdatePhase::Failed, state->version,
               error.empty() ? std::string("Cannot download the update") : error);
      return;
    }
    if (io::downloadFile(base + "SHA256SUMS.txt", sumsPath, kMaximumSumsBytes,
                         written, error, options) != io::DownloadStatus::Ok) {
      completeOn(state, UpdatePhase::Failed, state->version,
               error.empty() ? std::string("Cannot download the checksums")
                             : error);
      return;
    }
    const std::string expected =
        expectedChecksum(readText(paths::fromUtf8(sumsPath)), name);
    fs::remove(paths::fromUtf8(sumsPath), ec);
    if (expected.empty()) {
      completeOn(state, UpdatePhase::Failed, state->version,
               "The release does not list a checksum for this device");
      return;
    }
    if (sha256File(archivePath) != expected) {
      fs::remove(paths::fromUtf8(archivePath), ec);
      completeOn(state, UpdatePhase::Failed, state->version,
               "The downloaded update does not match its checksum");
      return;
    }
    if (!unpackArchive(archivePath, work / kStagedName, error)) {
      fs::remove(paths::fromUtf8(archivePath), ec);
      completeOn(state, UpdatePhase::Failed, state->version,
               error.empty() ? std::string("Cannot unpack the update") : error);
      return;
    }
    fs::remove(paths::fromUtf8(archivePath), ec);
    completeOn(state, UpdatePhase::Staged, state->version, {});
  }).detach();
  return true;
}

bool Updater::writeApplyScript(std::string &scriptPath, std::string &error) const {
  scriptPath.clear();
  error.clear();
  if (state_ == nullptr || state_->version.empty()) {
    // Not gated on done: poll() clears it once the result has been handed over,
    // and the apply press happens after that.
    error = "No update is ready";
    return false;
  }
  UpdateStatus status;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    status = state_->status;
  }
  if (status.phase != UpdatePhase::Staged) {
    error = "No update is ready";
    return false;
  }
  const fs::path work = paths::fromUtf8(state_->paths.workDirectory);
  const fs::path staged = work / kStagedName;
  std::error_code ec;
  if (!fs::is_directory(staged, ec) || ec) {
    error = "The update was not unpacked";
    return false;
  }
  scriptPath = paths::toUtf8(work / "apply-update.sh");
  std::ofstream script(paths::fromUtf8(scriptPath), std::ios::binary | std::ios::trunc);
  if (!script) {
    error = "Cannot write the update script";
    return false;
  }
  // The player still has the pak's executable open, so the script waits for the
  // process to go away before it swaps the folder: a rename of a running
  // directory is fine, a rename of the binary on top of itself is not.
  script << "#!/bin/sh\n"
         << "# Written by MRG Player: swaps in the pak it just unpacked.\n"
         << "target='" << state_->paths.pakDirectory << "'\n"
         << "staged='" << paths::toUtf8(staged) << "'\n"
         << "old=\"$target.old\"\n"
         << "i=0\n"
         << "while ps | grep -q \"[m]rg-player\"; do\n"
         << "  sleep 1\n"
         << "  i=$((i + 1))\n"
         << "  if [ $i -gt 60 ]; then exit 1; fi\n"
         << "done\n"
         << "rm -rf \"$old\"\n"
         << "mv \"$target\" \"$old\" || exit 1\n"
         << "if mv \"$staged\" \"$target\"; then\n"
         << "  rm -rf \"$old\"\n"
         << "else\n"
         << "  rm -rf \"$target\"\n"
         << "  mv \"$old\" \"$target\"\n"
         << "  exit 1\n"
         << "fi\n";
  if (!script) {
    error = "Cannot finish the update script";
    return false;
  }
  return true;
}

} // namespace launcher::util

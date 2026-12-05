#include "util/UpdateScript.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {
namespace fs = std::filesystem;
using launcher::util::launchUpdateApplyScript;
using launcher::util::renderUpdateApplyScript;

bool check(bool condition, const std::string &message) {
  if (!condition)
    std::cerr << "FAIL: " << message << '\n';
  return condition;
}

void writeText(const fs::path &path, const std::string &text) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << text;
}

bool pathExists(const fs::path &path) {
  std::error_code error;
  return fs::exists(path, error) && !error;
}
} // namespace

int main() {
  bool ok = true;
  const std::string script = renderUpdateApplyScript(
      "/tmp/pack's dir", "/tmp/stage's dir");
  ok &= check(script.find("target='/tmp/pack'\\''s dir'\n") !=
                  std::string::npos,
              "the target path is one quoted shell word");
  ok &= check(script.find("staged='/tmp/stage'\\''s dir'\n") !=
                  std::string::npos,
              "the staged path is one quoted shell word");

#if !defined(_WIN32)
  const auto nonce = std::chrono::steady_clock::now()
                         .time_since_epoch()
                         .count();
  const fs::path root = fs::temp_directory_path() /
                        ("mrg-update-script-" + std::to_string(nonce));
  std::error_code error;
  fs::remove_all(root, error);
  fs::create_directories(root, error);
  ok &= check(!error, "create the test directory");
  if (!ok)
    return 1;

  const fs::path target = root / "pack's space;$(touch INJECTED);#";
  const fs::path work =
      root / "work's space;$(touch WORK_INJECTED);#";
  const fs::path staged = work / "MRGPlayer.new";
  fs::create_directories(target, error);
  fs::create_directories(staged, error);
  writeText(target / "old.txt", "old");
  writeText(staged / "new.txt", "new");

  // Keep the swap script from waiting on whatever test runner happens to be
  // active. The real script only needs ps to report no running player.
  const fs::path bin = root / "bin";
  fs::create_directories(bin, error);
  writeText(bin / "ps", "#!/bin/sh\nexit 0\n");
  fs::permissions(bin / "ps", fs::perms::owner_exec, fs::perm_options::add);

  const fs::path previousDirectory = fs::current_path();
  const char *previousPath = std::getenv("PATH");
  const std::string savedPath = previousPath != nullptr ? previousPath : "";
  fs::current_path(root, error);
  const std::string testPath = bin.string() + ":" + savedPath;
  setenv("PATH", testPath.c_str(), 1);

  std::string launchError;
  const fs::path scriptPath = work / "apply-update.sh";
  writeText(scriptPath,
            renderUpdateApplyScript(target.string(), staged.string()));
  ok &= check(launchUpdateApplyScript(scriptPath.string(), launchError),
              "launch the script: " + launchError);
  bool swapped = false;
  for (int attempt = 0; attempt < 150; ++attempt) {
    if (pathExists(target / "new.txt") &&
        !pathExists(target.string() + ".old") && !pathExists(staged)) {
      swapped = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  fs::current_path(previousDirectory, error);
  setenv("PATH", savedPath.c_str(), 1);
  ok &= check(swapped, "the staged pak replaces the target pak");
  ok &= check(pathExists(target / "new.txt") && !pathExists(target / "old.txt"),
              "the target contains only the new pak");
  ok &= check(!pathExists(target.string() + ".old"),
              "the previous pak is removed after a successful swap");
  ok &= check(!pathExists(staged), "the staged directory is moved away");
  ok &= check(!pathExists(root / "INJECTED"),
              "the target path cannot inject shell commands");
  ok &= check(!pathExists(root / "WORK_INJECTED"),
              "the staged path cannot inject shell commands");

  fs::remove_all(root, error);
#endif

  if (!ok)
    return 1;
  std::cout << "update script tests passed\n";
  return 0;
}

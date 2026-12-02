#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "app/LaunchPlan.hpp"

namespace {
namespace fs = std::filesystem;

using launcher::GameExit;
using launcher::LaunchMode;
using launcher::LaunchOptions;
using launcher::LaunchPlan;

bool check(bool condition, const char *message) {
  if (!condition)
    std::cerr << "FAIL: " << message << '\n';
  return condition;
}

// The smallest file the NES reader accepts. Its content id is what an import
// would assign, so the plan can be checked without a card or a library.
std::vector<std::uint8_t> makeRom(std::uint8_t fill) {
  std::vector<std::uint8_t> bytes(16 + 16384, fill);
  bytes[0] = 'N';
  bytes[1] = 'E';
  bytes[2] = 'S';
  bytes[3] = 0x1a;
  bytes[4] = 1;
  bytes[5] = 0;
  return bytes;
}

bool writeRom(const fs::path &path, const std::vector<std::uint8_t> &bytes) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  return output.good() &&
         static_cast<bool>(output.write(
             reinterpret_cast<const char *>(bytes.data()),
             static_cast<std::streamsize>(bytes.size())));
}

} // namespace

int main() {
  bool ok = true;

  {
    const LaunchPlan plan = launcher::makeLaunchPlan(LaunchOptions{});
    ok &= check(plan.mode == LaunchMode::Launcher,
                "no ROM keeps the library launch mode");
    ok &= check(plan.exitAfterGame == GameExit::ReturnToLibrary,
                "the library returns to the library after a game");
    ok &= check(!plan.directGame(), "no ROM is not a direct launch");
    ok &= check(!plan.game.has_value(), "no ROM has no startup game");
    ok &= check(plan.error.empty(), "no ROM is not an error");
  }

  const fs::path rom = fs::temp_directory_path() /
                       "mrg-launch-plan-test.nes";
  const fs::path missing = fs::temp_directory_path() /
                           "mrg-launch-plan-missing.nes";
  std::error_code ignored;
  fs::remove(rom, ignored);
  fs::remove(missing, ignored);
  ok &= check(writeRom(rom, makeRom(0)), "the test ROM is written");

  {
    LaunchOptions options;
    options.romPath = rom.string();
    const LaunchPlan plan = launcher::makeLaunchPlan(options);
    ok &= check(plan.mode == LaunchMode::Launcher,
                "a ROM without direct launch stays in the library");
    ok &= check(plan.exitAfterGame == GameExit::ReturnToLibrary,
                "the library still returns to the library");
    ok &= check(!plan.game.has_value(),
                "the library plan does not start the ROM");
  }

  {
    LaunchOptions options;
    options.directGame = true;
    options.romPath = rom.string();
    const LaunchPlan plan = launcher::makeLaunchPlan(options);
    ok &= check(plan.mode == LaunchMode::DirectGame,
                "a ROM selects the direct launch mode");
    ok &= check(plan.exitAfterGame == GameExit::QuitApplication,
                "a direct game quits to the desktop");
    ok &= check(plan.directGame() && plan.quitsAfterGame(),
                "the plan exposes its mode and exit policy");
    ok &= check(plan.error.empty(), "an existing ROM has no error");
    ok &= check(plan.game.has_value(), "an existing ROM has a startup game");
    if (plan.game) {
      ok &= check(plan.game->filePath == rom.string(),
                  "the startup game keeps the ROM path");
      ok &= check(plan.game->platform == launcher::game::GamePlatform::Nes,
                  "the startup game knows its platform");
      ok &= check(!plan.game->id.empty(), "the startup game has a content id");
      ok &= check(!plan.game->title.empty(), "the startup game has a title");
    }
  }

  {
    LaunchOptions options;
    options.directGame = true;
    options.romPath = missing.string();
    const LaunchPlan plan = launcher::makeLaunchPlan(options);
    ok &= check(plan.mode == LaunchMode::DirectGame,
                "a missing ROM still selects direct launch");
    ok &= check(plan.quitsAfterGame(),
                "a failed direct launch still owns the exit policy");
    ok &= check(!plan.game.has_value(),
                "a missing ROM has no startup game");
    ok &= check(plan.error == "Cannot open ROM: " + missing.string(),
                "a missing ROM reports why and names the path");
  }

  fs::remove(rom, ignored);
  fs::remove(missing, ignored);

  if (!ok)
    return 1;
  std::cout << "launch-plan checks passed\n";
  return 0;
}

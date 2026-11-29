#include <SDL.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "config/AppPaths.hpp"
#include "config/DataLayout.hpp"

namespace fs = std::filesystem;

namespace {

// A path list is separated the way the host names one, and on Windows the colon
// belongs to the drive letter.
#if defined(_WIN32)
constexpr char kPathListSeparator = ';';
#else
constexpr char kPathListSeparator = ':';
#endif

int failures = 0;

bool check(bool condition, const std::string &what) {
  if (!condition) {
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
  }
  return condition;
}

void setEnvironment(const char *name, const std::string &value) {
#if defined(_WIN32)
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

void writeFile(const fs::path &path, const std::string &text) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  std::ofstream stream(path, std::ios::binary);
  stream << text;
}

bool samePath(const fs::path &left, const fs::path &right) {
  return left.lexically_normal() == right.lexically_normal();
}

} // namespace

int main() {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() / ("mrg-data-layout-" + std::to_string(nonce));
  const fs::path data = root / "data";
  const fs::path card = root / "card";
  std::error_code ec;
  fs::create_directories(data, ec);
  fs::create_directories(card, ec);
  if (!check(!ec, "create the scratch data root"))
    return 1;

  setEnvironment("MRG_DATA_DIR", data.string());
  setEnvironment("MRG_CARD_ROOT", card.string());

  // A staged ROM copy a crash left behind is dropped, and the cache folder with
  // it; a run stages the copy it needs again.
  writeFile(data / "rom-cache" / "staged.nes", "staged");
  launcher::config::clearRomCache();
  check(!fs::exists(data / "rom-cache"), "the staged ROM copy survived the clean-up");

  // Nothing outside rom-cache may be touched by that clean-up.
  writeFile(data / "library" / "metadata.tsv", "MRG_LIBRARY_METADATA_V1\n");
  launcher::config::clearRomCache();
  check(fs::is_regular_file(data / "library" / "metadata.tsv"),
        "the clean-up reached outside rom-cache");

  // Box art lands on the card, not inside the pak: the card's Imgs/ comes first
  // and the pak's own folder is never a write target.
  const fs::path otherRoms = root / "extra" / "Roms";
  const std::string romList = (card / "Roms").string() + kPathListSeparator +
                              otherRoms.string() + kPathListSeparator +
                              launcher::config::executableDirectory() + "roms";
  setEnvironment("MRG_ROM_DIRS", romList);
  const std::vector<std::string> covers = launcher::config::coverDirectories();
  check(!covers.empty() && samePath(fs::path(covers.front()), card / "Imgs"),
        "the card's Imgs/ is not the first place a cover is written");
  bool sawBesideRomTree = false;
  bool sawInsidePak = false;
  const fs::path pakImgs = fs::path(launcher::config::executableDirectory()) / "Imgs";
  for (const std::string &entry : covers) {
    if (samePath(fs::path(entry), root / "extra" / "Imgs"))
      sawBesideRomTree = true;
    if (samePath(fs::path(entry), pakImgs))
      sawInsidePak = true;
  }
  check(sawBesideRomTree, "an Imgs/ folder beside an added ROM tree is not searched");
  check(!sawInsidePak, "a cover may be written inside the pak");

  // A desktop has no card, so the data root stands in for one and the cover goes
  // beside the Roms/ tree that sits there.
  setEnvironment("MRG_ROM_DIRS", "");
  setEnvironment("MRG_CARD_ROOT", "");
  const std::vector<std::string> desktopCovers = launcher::config::coverDirectories();
  check(!desktopCovers.empty() && samePath(fs::path(desktopCovers.front()), data / "Imgs"),
        "a desktop does not write a cover beside its Roms/ tree");

  fs::remove_all(root, ec);
  if (failures == 0)
    std::cout << "data-layout: ok\n";
  else
    std::cerr << failures << " data layout checks failed\n";
  return failures == 0 ? 0 : 1;
}

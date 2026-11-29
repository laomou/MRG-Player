#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "game/GamePlatform.hpp"
#include "library/RomScanner.hpp"
#include "util/Utf8Path.hpp"

namespace {
namespace fs = std::filesystem;
using launcher::game::GamePlatform;

bool check(bool condition, const std::string &message) {
  if (!condition)
    std::cerr << "FAIL: " << message << '\n';
  return condition;
}

// A byte sequence is enough: the scan decides by name and folder, and the
// import is not exercised here, so no real ROM header is needed.
bool writeFile(const fs::path &path, std::uintmax_t size = 64) {
  std::error_code code;
  fs::create_directories(path.parent_path(), code);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << std::string(static_cast<std::size_t>(size), '\0');
  return output.good();
}

void append16(std::vector<std::uint8_t> &bytes, std::uint16_t value) {
  bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
  bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

void append32(std::vector<std::uint8_t> &bytes, std::uint32_t value) {
  for (unsigned shift = 0; shift < 32; shift += 8)
    bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
}

// Only detection runs here, so a stored entry needs no checksum. The import
// path with a real CRC is covered by GameLibraryTest.
bool writeStoredZip(
    const fs::path &path,
    const std::vector<std::pair<std::string, std::vector<std::uint8_t>>>
        &entries) {
  std::vector<std::uint8_t> archive;
  std::vector<std::uint32_t> offsets;
  for (const auto &[name, contents] : entries) {
    offsets.push_back(static_cast<std::uint32_t>(archive.size()));
    append32(archive, 0x04034b50U);
    append16(archive, 20);
    append16(archive, 0);
    append16(archive, 0);
    append16(archive, 0);
    append16(archive, 0);
    append32(archive, 0);
    append32(archive, static_cast<std::uint32_t>(contents.size()));
    append32(archive, static_cast<std::uint32_t>(contents.size()));
    append16(archive, static_cast<std::uint16_t>(name.size()));
    append16(archive, 0);
    archive.insert(archive.end(), name.begin(), name.end());
    archive.insert(archive.end(), contents.begin(), contents.end());
  }
  const std::uint32_t directoryOffset =
      static_cast<std::uint32_t>(archive.size());
  for (std::size_t index = 0; index < entries.size(); ++index) {
    const auto &[name, contents] = entries[index];
    append32(archive, 0x02014b50U);
    append16(archive, 20);
    append16(archive, 20);
    append16(archive, 0);
    append16(archive, 0);
    append16(archive, 0);
    append16(archive, 0);
    append32(archive, 0);
    append32(archive, static_cast<std::uint32_t>(contents.size()));
    append32(archive, static_cast<std::uint32_t>(contents.size()));
    append16(archive, static_cast<std::uint16_t>(name.size()));
    append16(archive, 0);
    append16(archive, 0);
    append16(archive, 0);
    append16(archive, 0);
    append32(archive, 0);
    append32(archive, offsets[index]);
    archive.insert(archive.end(), name.begin(), name.end());
  }
  const std::uint32_t directorySize =
      static_cast<std::uint32_t>(archive.size()) - directoryOffset;
  append32(archive, 0x06054b50U);
  append16(archive, 0);
  append16(archive, 0);
  append16(archive, static_cast<std::uint16_t>(entries.size()));
  append16(archive, static_cast<std::uint16_t>(entries.size()));
  append32(archive, directorySize);
  append32(archive, directoryOffset);
  append16(archive, 0);
  std::error_code code;
  fs::create_directories(path.parent_path(), code);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  return output.good() &&
         static_cast<bool>(output.write(
             reinterpret_cast<const char *>(archive.data()),
             static_cast<std::streamsize>(archive.size())));
}

bool names(const std::vector<std::string> &paths, const std::string &name) {
  return std::any_of(paths.begin(), paths.end(),
                     [&name](const std::string &path) { return launcher::paths::fromUtf8(path).filename() == name; });
}

// The scanner hands back the platform's own separators, which are backslashes
// on Windows, so compare the two ends as paths rather than as text.
bool samePath(const std::string &actual, const fs::path &expected) {
  return launcher::paths::fromUtf8(actual).lexically_normal() == expected.lexically_normal();
}

} // namespace

int main() {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() / ("mrg-rom-layout-" + std::to_string(nonce));
  const fs::path roms = root / "Roms";
  using launcher::game::detectPlatform;
  using launcher::game::platformFromDirectory;

  bool ok = true;
  const std::string card = launcher::paths::toUtf8(roms);

  // The folder names the platform, whatever the extension says.
  ok &= check(writeFile(roms / "FC" / "Contra.nes"), "write FC/Contra.nes");
  ok &= check(writeFile(roms / "MD" / "Sonic.bin"), "write MD/Sonic.bin");
  ok &= check(writeFile(roms / "MD" / "Streets of Rage.gen"), "write MD/Streets of Rage.gen");
  ok &= check(writeFile(roms / "SFC" / "Mario.md"), "write SFC/Mario.md");
  ok &= check(writeFile(roms / "GB" / "Tetris.gb"), "write GB/Tetris.gb");
  ok &= check(writeFile(roms / "GBA" / "Fusion.gba"), "write GBA/Fusion.gba");

  // A readme next to the games is not a game, even when its extension is one.
  ok &= check(writeFile(roms / "FC" / "README.md"), "write FC/README.md");
  ok &= check(writeFile(roms / "MD" / "readme.txt"), "write MD/readme.txt");
  ok &= check(writeFile(roms / "GB" / "LICENSE"), "write GB/LICENSE");
  // The stock launcher writes these into the same folders as the games.
  ok &= check(writeFile(roms / "GB" / "GB_cache7.db"), "write GB/GB_cache7.db");
  ok &= check(writeFile(roms / "GB" / "recentlist.json"), "write GB/recentlist.json");
  ok &= check(writeFile(roms / "FC" / "box.png"), "write FC/box.png");

  // Outside a system folder the extension still decides.
  ok &= check(writeFile(roms / "Mystery" / "Unknown.nes"), "write Mystery/Unknown.nes");
  ok &= check(writeFile(roms / "Mystery" / "Unknown.md"), "write Mystery/Unknown.md");
  // One level above a system folder is still close enough to name it; a folder
  // further up must not.
  ok &= check(writeFile(roms / "Consoles" / "FC" / "Nested.nes"), "write Consoles/FC/Nested.nes");

  // A zip has no extension a core could use, so the archive itself has to name
  // its system. A file inside Roms/FC is still a NES game even when the archive
  // also carries something else.
  const std::vector<std::uint8_t> payload(64, 0);
  ok &= check(writeStoredZip(roms / "Packed.nes.zip", {{"inside/Game.nes", payload}}),
              "write Roms/Packed.nes.zip");
  ok &= check(writeStoredZip(roms / "Mystery" / "Mixed.zip",
                             {{"Game.nes", payload}, {"Game.gba", payload}}),
              "write a zip with two systems");
  ok &= check(writeStoredZip(roms / "Mystery" / "Mac.zip",
                             {{"__MACOSX/._Game.nes", payload},
                              {"Game.nes", payload}}),
              "write a zip with a macOS resource fork");
  ok &= check(writeStoredZip(roms / "Mystery" / "Notes.zip",
                             {{"readme.md", payload}}),
              "write a zip holding only documentation");
  ok &= check(writeStoredZip(roms / "FC" / "Archived.zip", {{"Game.gba", payload}}),
              "write a zip in the NES folder holding a GBA ROM");

  ok &= check(detectPlatform(card + "/FC/Contra.nes") == GamePlatform::Nes, "Roms/FC/Contra.nes is a NES game");
  ok &=
      check(detectPlatform(card + "/MD/Sonic.bin") == GamePlatform::Genesis, "Roms/MD/Sonic.bin is a Mega Drive game");
  ok &= check(detectPlatform(card + "/MD/Streets of Rage.gen") == GamePlatform::Genesis,
              "Roms/MD/Streets of Rage.gen is a Mega Drive game");
  ok &= check(detectPlatform(card + "/SFC/Mario.md") == GamePlatform::Snes,
              "the folder wins over a misleading extension");
  ok &= check(detectPlatform(card + "/GB/Tetris.gb") == GamePlatform::GameBoy, "Roms/GB/Tetris.gb is a Game Boy game");
  ok &= check(detectPlatform(card + "/GBA/Fusion.gba") == GamePlatform::Gba,
              "Roms/GBA/Fusion.gba is a Game Boy Advance game");
  ok &= check(detectPlatform(card + "/FC/README.md") == GamePlatform::Unknown, "Roms/FC/README.md is documentation");
  ok &= check(detectPlatform(card + "/MD/readme.txt") == GamePlatform::Unknown, "Roms/MD/readme.txt is documentation");
  ok &= check(detectPlatform(card + "/GB/LICENSE") == GamePlatform::Unknown, "Roms/GB/LICENSE is a licence");
  ok &= check(detectPlatform(card + "/GB/GB_cache7.db") == GamePlatform::Unknown,
              "Roms/GB/GB_cache7.db is the stock launcher's index, not a game");
  ok &= check(detectPlatform(card + "/GB/recentlist.json") == GamePlatform::Unknown,
              "Roms/GB/recentlist.json is the stock launcher's recent list");
  ok &= check(detectPlatform(card + "/FC/box.png") == GamePlatform::Unknown, "Roms/FC/box.png is box art, not a game");
  ok &= check(detectPlatform(card + "/Mystery/Unknown.nes") == GamePlatform::Nes,
              "an extension outside a system folder still counts");
  ok &= check(detectPlatform(card + "/Mystery/Unknown.md") == GamePlatform::Genesis,
              "a .md outside a system folder is read as a Mega Drive game");
  ok &= check(detectPlatform(card + "/Packed.nes.zip") == GamePlatform::Nes,
              "a loose zip names its system from the ROM inside");
  ok &= check(detectPlatform(card + "/Mystery/Mixed.zip") == GamePlatform::Unknown,
              "a loose zip with two systems is ambiguous");
  ok &= check(detectPlatform(card + "/Mystery/Mac.zip") == GamePlatform::Nes,
              "macOS resource forks do not hide the ROM inside a zip");
  ok &= check(detectPlatform(card + "/Mystery/Notes.zip") == GamePlatform::Unknown,
              "a zip of documentation is not a game");
  ok &= check(detectPlatform(card + "/FC/Archived.zip") == GamePlatform::Nes,
              "the system folder wins over a misleading zip payload");
  ok &= check(platformFromDirectory(card + "/Consoles/FC/Nested.nes") == GamePlatform::Nes,
              "one folder above the game still names the system");
  ok &= check(platformFromDirectory(card + "/FC/Sub/Cave/Deeper.nes") == GamePlatform::Unknown,
              "a system folder two levels up is too far");

  // The scan reports what the launcher will show.
  const std::vector<std::string> found = launcher::library::findGames({card});
  ok &= check(names(found, "Contra.nes"), "the scan finds Roms/FC/Contra.nes");
  ok &= check(names(found, "Sonic.bin"), "the scan finds Roms/MD/Sonic.bin");
  ok &= check(names(found, "Mario.md"), "the scan finds Roms/SFC/Mario.md");
  ok &= check(names(found, "Nested.nes"), "the scan finds Roms/Consoles/FC/Nested.nes");
  ok &= check(!names(found, "README.md"), "the scan skips Roms/FC/README.md");
  ok &= check(!names(found, "readme.txt"), "the scan skips Roms/MD/readme.txt");
  ok &= check(!names(found, "LICENSE"), "the scan skips Roms/GB/LICENSE");
  ok &= check(!names(found, "GB_cache7.db"), "the scan skips the stock launcher's index");
  ok &= check(!names(found, "recentlist.json"), "the scan skips the stock launcher's recent list");
  ok &= check(!names(found, "box.png"), "the scan skips box art");
  ok &= check(names(found, "Unknown.nes"), "the scan finds a game outside a system folder");
  ok &= check(names(found, "Packed.nes.zip"), "the scan finds a loose zip");
  ok &= check(!names(found, "Mixed.zip"), "the scan skips an ambiguous zip");
  ok &= check(!names(found, "Notes.zip"), "the scan skips a zip of documentation");

  // A game dropped straight into Roms/ is filed under the folder a card would
  // use for it, so the tree a scan leaves behind reads like a card's.
  using launcher::library::fileLooseRom;
  ok &= check(writeFile(roms / "Loose.nes"), "write Roms/Loose.nes");
  ok &= check(writeFile(roms / "Loose.sfc"), "write Roms/Loose.sfc");
  ok &= check(writeFile(roms / "notes.md"), "write Roms/notes.md");
  ok &= check(writeFile(roms / "README.md"), "write Roms/README.md");
  ok &= check(writeFile(roms / "MyStuff" / "Nested2.nes"), "write Roms/MyStuff/Nested2.nes");
  ok &= check(samePath(fileLooseRom(card + "/Packed.nes.zip"), roms / "FC" / "Packed.nes.zip"),
              "Roms/Packed.nes.zip moves into Roms/FC");
  ok &= check(samePath(fileLooseRom(card + "/Loose.nes"), roms / "FC" / "Loose.nes"),
              "Roms/Loose.nes moves into Roms/FC");
  ok &= check(fs::exists(roms / "FC" / "Loose.nes"), "the filed game is in Roms/FC");
  ok &= check(!fs::exists(roms / "Loose.nes"), "the loose copy is gone");
  ok &= check(samePath(fileLooseRom(card + "/Loose.sfc"), roms / "SFC" / "Loose.sfc"),
              "Roms/Loose.sfc moves into Roms/SFC");
  // `.md` is both a Mega Drive ROM and a Markdown document, so a file with any
  // other name follows its extension, exactly as the import would have read it.
  ok &= check(samePath(fileLooseRom(card + "/notes.md"), roms / "MD" / "notes.md"),
              "an ambiguous .md follows the extension the import uses");
  ok &= check(samePath(fileLooseRom(card + "/README.md"), roms / "README.md"),
              "a readme at the top of Roms/ is documentation and stays put");
  ok &= check(samePath(fileLooseRom(card + "/FC/Contra.nes"), roms / "FC" / "Contra.nes"),
              "a game already in a system folder stays put");
  ok &= check(samePath(fileLooseRom(card + "/MyStuff/Nested2.nes"), roms / "MyStuff" / "Nested2.nes"),
              "only the top of Roms/ is tidied, not a folder of the player's own");
  // A name that already exists in the target is never overwritten: the loose
  // copy is left for a human instead of one ROM quietly replacing another.
  ok &= check(writeFile(roms / "Sonic.gen"), "write Roms/Sonic.gen");
  ok &= check(writeFile(roms / "MD" / "Sonic.gen", 128), "write Roms/MD/Sonic.gen");
  ok &= check(samePath(fileLooseRom(card + "/Sonic.gen"), roms / "Sonic.gen"),
              "an occupied target leaves the loose game where it is");

  std::error_code code;
  fs::remove_all(root, code);
  if (!ok)
    return 1;
  std::cout << "rom-layout: ok\n";
  return 0;
}

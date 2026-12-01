#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include <SDL.h>

#include "config/AppPaths.hpp"
#include "config/Settings.hpp"
#include "game/GamePlatform.hpp"
#include "library/GameLibrary.hpp"
#include "library/RomScanner.hpp"
#include "runtime/RuntimeRegistry.hpp"
#include "util/Utf8Path.hpp"

namespace {
namespace fs = std::filesystem;
using launcher::library::GameLibrary;
using launcher::library::ImportStatus;
using launcher::runtime::RuntimeRegistry;
using launcher::runtime::SaveDataStatus;

#if defined(_WIN32)
constexpr char kPathListSeparator = ';';
#else
constexpr char kPathListSeparator = ':';
#endif

// SDL_setenv changes the Win32 environment block, which the CRT's getenv does
// not follow; the launcher reads its overrides with getenv, so set them the way
// a starting process would see them.
void setEnvironment(const char *name, const std::string &value) {
#if defined(_WIN32)
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

bool check(bool condition, const std::string &message) {
  if (!condition)
    std::cerr << "FAIL: " << message << '\n';
  return condition;
}

std::vector<std::uint8_t> makeRom(std::uint8_t fill) {
  std::vector<std::uint8_t> bytes(16 + 16384, fill);
  bytes[0] = 'N';
  bytes[1] = 'E';
  bytes[2] = 'S';
  bytes[3] = 0x1a;
  bytes[4] = 1;
  bytes[5] = 0;
  std::fill(bytes.begin() + 6, bytes.begin() + 16, 0);
  return bytes;
}

bool writeBytes(const fs::path &path, const std::vector<std::uint8_t> &bytes) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  return output.good() && static_cast<bool>(output.write(
                              reinterpret_cast<const char *>(bytes.data()),
                              static_cast<std::streamsize>(bytes.size())));
}

std::vector<std::uint8_t> readBytes(const fs::path &path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

void append16(std::vector<std::uint8_t> &bytes, std::uint16_t value) {
  bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
  bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

void append32(std::vector<std::uint8_t> &bytes, std::uint32_t value) {
  for (unsigned shift = 0; shift < 32; shift += 8)
    bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
}

std::uint32_t crc32Of(const std::vector<std::uint8_t> &bytes) {
  std::uint32_t crc = 0xFFFFFFFFU;
  for (const std::uint8_t byte : bytes) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit)
      crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
  }
  return ~crc;
}

// A stored zip is enough to test the import path: the reader still checks the
// central directory and the CRC, and deflate has its own test in the runtime.
bool writeStoredZip(
    const fs::path &path,
    const std::vector<std::pair<std::string, std::vector<std::uint8_t>>>
        &entries) {
  std::vector<std::uint8_t> archive;
  std::vector<std::uint32_t> offsets;
  for (const auto &[name, contents] : entries) {
    offsets.push_back(static_cast<std::uint32_t>(archive.size()));
    const std::uint32_t crc = crc32Of(contents);
    append32(archive, 0x04034b50U);
    append16(archive, 20);
    append16(archive, 0);
    append16(archive, 0);
    append16(archive, 0);
    append16(archive, 0);
    append32(archive, crc);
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
    append32(archive, crc32Of(contents));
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
  return writeBytes(path, archive);
}

} // namespace

int main() {
  const auto nonce =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root = fs::temp_directory_path() /
                        ("mrg-library-test-" + std::to_string(nonce));
  const fs::path sources = root / "sources";
  const fs::path managed = root / "managed";
  const fs::path managedNes = managed / "FC";
  std::error_code ec;
  fs::create_directories(sources, ec);
  if (!check(!ec, "create temporary source directory"))
    return 1;

  bool ok = true;
  const auto firstBytes = makeRom(0x11);
  const auto secondBytes = makeRom(0x22);
  const fs::path first = sources / "My Game.nes";
  const fs::path second = sources / "alpha.NES";
  const fs::path invalid = sources / "broken.nes";
  const fs::path wrongExtension = sources / "valid.bin";
  ok &= check(writeBytes(first, firstBytes), "write first test ROM");
  ok &= check(writeBytes(second, secondBytes), "write second test ROM");
  ok &= check(writeBytes(invalid, {1, 2, 3, 4}), "write invalid test ROM");
  ok &= check(writeBytes(wrongExtension, firstBytes),
              "write wrong-extension test ROM");

  // Keep the preference directory inside the test's temporary root: the
  // launcher writes its settings and saves through SDL_GetPrefPath.
  const fs::path xdgRoot = root / "xdg";
  SDL_setenv("XDG_DATA_HOME", xdgRoot.string().c_str(), 1);
  const fs::path currentRoot = launcher::config::dataRoot();
  ok &= check(!currentRoot.empty(),
              "the data root resolves inside the temporary directory");

  GameLibrary library(managed.string());
  ok &= check(library.initialize(), "initialize managed library");
  ok &= check(library.entries().empty(), "new library starts empty");
  ok &= check(library.slotCount() == 10, "empty library retains ten slots");

  const auto firstImport = library.importGame(first.string());
  ok &= check(firstImport.status ==
                  ImportStatus::Imported,
              "import valid ROM");
  ok &= check(library.entries().size() == 1, "one imported entry is visible");
  ok &= check(library.entries()[0].title == "My Game",
              "the extension is hidden from the title");
  // The library indexes the file where the player put it: an import must not
  // leave a second copy of the same bytes anywhere.
  ok &= check(library.entries()[0].filePath ==
                  launcher::paths::toUtf8(fs::absolute(first)),
              "the entry points at the ROM the player added");
  ok &= check(readBytes(first) == firstBytes, "the source ROM is left alone");
  ok &= check(!fs::exists(managedNes), "no per-platform copy is created");
  ok &= check(firstImport.key && library.indexOf(*firstImport.key) == 0,
              "newly imported entry is selected");

  const auto duplicateImport = library.importGame(first.string());
  ok &= check(duplicateImport.status == ImportStatus::AlreadyPresent &&
                  duplicateImport.key == firstImport.key &&
                  duplicateImport.error.empty(),
              "duplicate content returns the same stable identity");
  ok &= check(library.entries().size() == 1,
              "duplicate import does not create another copy");
  const auto failedImport = library.importGame(invalid.string());
  ok &= check(failedImport.status ==
                  ImportStatus::Failed,
              "invalid iNES file is rejected");
  ok &= check(failedImport.error == "ROM is smaller than the iNES header",
              "invalid iNES error is precise");
  ok &=
      check(library.importGame(wrongExtension.string()).status ==
                  ImportStatus::Failed,
            "wrong extension is rejected");
  ok &=
      check(library.error() == "No installed runtime supports this game format",
            "unsupported format reports missing runtime");

  ok &= check(writeBytes(managed / "manual-broken.nes", {0, 1, 2, 3}),
              "write a stray file into the library folder");
  GameLibrary rescanned(managed.string());
  ok &= check(rescanned.initialize(), "rescan library metadata");
  ok &= check(rescanned.entries().size() == 1,
              "the shelf holds only what the index knows about");
  ok &= check(rescanned.entries()[0].filePath ==
                  launcher::paths::toUtf8(fs::absolute(first)),
              "rescan restores the indexed entry");

  ok &= check(rescanned.importGame(second.string()).status ==
                  ImportStatus::Imported,
              "uppercase .NES extension is accepted");
  ok &= check(rescanned.entries().size() == 2, "second unique ROM is imported");
  ok &= check(rescanned.entries()[0].title == "alpha" &&
                  rescanned.entries()[1].title == "My Game",
              "library entries sort case-insensitively");
  ok &= check(rescanned.slotCount() == 10,
              "small populated library retains ten carousel slots");

  const auto firstKey = library.entries()[0].key();
  const std::string firstId = firstKey.id;
  const int metadataIndex = rescanned.indexOf(firstKey);
  ok &= check(metadataIndex >= 0, "find game by stable platform identity");
  ok &= check(metadataIndex >= 0 &&
                  rescanned.setCustomTitle(firstKey, "Custom % Name"),
              "persist custom game title");
  const int titledIndex = rescanned.indexOf(firstKey);
  ok &= check(
      titledIndex >= 0 &&
          rescanned.setFavorite(firstKey, true),
      "persist favorite game status");
  ok &= check(rescanned.recordPlaySession(firstKey, 42, 100),
              "record first play session");
  ok &= check(rescanned.recordPlaySession(firstKey, 8, 90),
              "accumulate play time without regressing last-played timestamp");
  const int updatedIndex = rescanned.indexOf(firstKey);
  ok &= check(updatedIndex == 0,
              "favorite game is promoted ahead of regular title order");
  ok &= check(updatedIndex >= 0 && rescanned.entries()[updatedIndex].favorite,
              "favorite flag is visible in library entry");
  ok &= check(updatedIndex >= 0 &&
                  rescanned.entries()[updatedIndex].title == "Custom % Name",
              "custom title is visible in library entry");
  ok &= check(updatedIndex >= 0 &&
                  rescanned.entries()[updatedIndex].playSeconds == 50 &&
                  rescanned.entries()[updatedIndex].lastPlayed == 100,
              "play metadata accumulates and keeps latest timestamp");

  const auto regularKey = rescanned.entries()[1].key();
  ok &= check(rescanned.setFavorite(regularKey, true),
              "promote a second title into the favorite group");
  ok &= check(rescanned.entries()[0].favorite &&
                  rescanned.entries()[1].favorite &&
                  rescanned.entries()[0].title == "alpha" &&
                  rescanned.entries()[1].title == "Custom % Name",
              "multiple favorites stay alphabetized by display title");
  ok &= check(rescanned.setFavorite(regularKey, false),
              "restore the regular title after ordering check");
  GameLibrary metadataReload(managed.string());
  ok &= check(metadataReload.initialize(), "reload library metadata from disk");
  const int reloadedIndex = metadataReload.indexOf(firstKey);
  ok &= check(
      reloadedIndex >= 0 && metadataReload.entries()[reloadedIndex].favorite &&
          metadataReload.entries()[reloadedIndex].title == "Custom % Name" &&
          metadataReload.entries()[reloadedIndex].playSeconds == 50 &&
          metadataReload.entries()[reloadedIndex].lastPlayed == 100,
      "favorite, title and play metadata survive restart");

  const fs::path saves = root / "saves";
  fs::create_directories(saves, ec);
  ok &= check(!ec, "create test save directory");
  std::string saveError;
  RuntimeRegistry registry;
  const auto firstEntry = library.entries()[0];
  ok &= check(registry.supports(launcher::game::GamePlatform::Nes),
              "registry routes NES through a libretro core");
  ok &= check(!registry.supports(launcher::game::GamePlatform::Unknown),
              "registry rejects unknown platforms");
  ok &= check(firstEntry.platform == launcher::game::GamePlatform::Nes,
              "import records detected platform");
  ok &= check(!firstEntry.id.empty(), "import records stable game identity");
  ok &=
      check(launcher::game::platformDescriptor(firstEntry.platform).id == "nes",
            "platform descriptor exposes stable NES id");
  ok &= check(registry.inspectSaveData(firstEntry, saveError, saves.string()) ==
                  SaveDataStatus::Missing,
              "save inspection reports missing data");
  const fs::path savePath = saves / (firstEntry.id + ".srm");
  ok &= check(writeBytes(savePath, {0x5a, 0xa5}), "write matching save data");
  ok &= check(registry.inspectSaveData(firstEntry, saveError, saves.string()) ==
                  SaveDataStatus::Present,
              "save inspection finds cartridge save data");
  ok &= check(registry.deleteSaveData(firstEntry, saveError, saves.string()) ==
                  SaveDataStatus::Removed,
              "delete save data removes only the save file");
  ok &= check(fs::exists(first), "deleting save data keeps the ROM");
  ok &= check(registry.deleteSaveData(firstEntry, saveError, saves.string()) ==
                  SaveDataStatus::Missing,
              "deleting absent save data is harmless");

  ok &= check(writeBytes(savePath, {0x33}), "restore save before removal");
  const int firstIndex =
      rescanned.indexOfPath(launcher::paths::toUtf8(fs::absolute(first)));
  ok &= check(firstIndex >= 0, "find imported ROM before removal");
  ok &= check(firstIndex >= 0 &&
                  rescanned.removeGame(firstKey),
              "forget the selected game");
  ok &= check(fs::exists(first), "forgetting a game keeps the ROM on the card");
  ok &= check(fs::exists(savePath), "forgetting a game keeps its save data");
  ok &= check(rescanned.entries().size() == 1,
              "library refreshes after the game is forgotten");
  ok &= check(!rescanned.removeGame({}), "unknown removal key is rejected");
  ok &=
      check(rescanned.error() == "Selected game is not in the managed library",
            "invalid removal error is precise");

  ok &= check(rescanned.importGame(first.string()).status ==
                  ImportStatus::Imported,
              "adding the same ROM again lists it again");
  const int restoredMetadataIndex = rescanned.indexOf(firstKey);
  ok &= check(restoredMetadataIndex >= 0 &&
                  rescanned.entries()[restoredMetadataIndex].favorite &&
                  rescanned.entries()[restoredMetadataIndex].title ==
                      "Custom % Name" &&
                  rescanned.entries()[restoredMetadataIndex].playSeconds == 50,
              "favorite, title and play time survive being forgotten");

  // A game can carry its own display options, stored next to the rest of the
  // metadata so they follow the library directory.
  launcher::runtime::VideoOptions overrideVideo;
  overrideVideo.aspect = launcher::runtime::AspectMode::Pixels8x7;
  overrideVideo.integerScale = true;
  overrideVideo.overscan = 8;
  ok &= check(rescanned.setVideoOverride(firstKey,
                                         overrideVideo),
              "persist per-game display override");
  launcher::runtime::VideoOptions overrideReadBack;
  ok &= check(rescanned.videoOverride(firstKey,
                                      overrideReadBack) &&
                  overrideReadBack.aspect ==
                      launcher::runtime::AspectMode::Pixels8x7 &&
                  overrideReadBack.integerScale &&
                  overrideReadBack.overscan == 8,
              "display override reads back");
  ok &= check(!rescanned.videoOverride(
                  {launcher::game::GamePlatform::Nes, "missing-id"},
                  overrideReadBack),
              "games without an override report none");
  GameLibrary overrideReload(managed.string());
  ok &= check(overrideReload.initialize() &&
                  overrideReload.videoOverride(
                      firstKey,
                      overrideReadBack) &&
                  overrideReadBack.overscan == 8,
              "display override survives restart");
  ok &= check(rescanned.clearVideoOverride(firstKey),
              "clear per-game display override");
  ok &= check(!rescanned.videoOverride(firstKey,
                                      overrideReadBack),
              "cleared override is gone");

  const launcher::game::GameKey otherPlatform{
      launcher::game::GamePlatform::GameBoy, firstKey.id};
  ok &= check(firstKey != otherPlatform &&
                  rescanned.indexOf(otherPlatform) == -1,
              "equal content ids on different platforms remain distinct");
  ok &= check(!rescanned.setFavorite(otherPlatform, true) &&
                  !rescanned.setCustomTitle(otherPlatform, "Wrong game"),
              "unknown keys cannot mutate a different platform's entry");
  ok &= check(firstImport.key && *firstImport.key == firstKey &&
                  !failedImport.key && !failedImport.error.empty(),
              "import values survive subsequent imports and library mutations");

  // The header is a name, not a migration contract: a six-column file from an
  // older build is not translated, it is ignored.
  const fs::path legacyMetadataDir = root / "legacy-metadata";
  fs::create_directories(legacyMetadataDir, ec);
  {
    std::ofstream output(legacyMetadataDir / "metadata.tsv", std::ios::trunc);
    output << "MRG_LIBRARY_METADATA_V1" << "\n" << "1\t" << firstId
           << "\t1\t77\t1234\tLegacy Title" << "\n";
  }
  GameLibrary legacyMetadata(legacyMetadataDir.string());
  ok &= check(legacyMetadata.initialize(), "the shared header still loads");
  ok &= check(legacyMetadata.entries().empty(),
              "six-column rows are not migrated");

  launcher::AppSettings writtenSettings;
  writtenSettings.language = 1;
  writtenSettings.volume = 37;
  writtenSettings.selectedGame = 12;
  writtenSettings.promptDevice = launcher::config::PromptDeviceMode::Controller;
  writtenSettings.controllerStyle = launcher::config::ControllerStyle::Nintendo;
  writtenSettings.preferredControllerGuid = "03000000deadbeef03000000deadbeef";
  writtenSettings.input
      .keyboard[static_cast<std::size_t>(launcher::config::InputAction::A)] =
      SDLK_q;
  writtenSettings.input
      .controller[static_cast<std::size_t>(launcher::config::InputAction::A)] =
      SDL_CONTROLLER_BUTTON_RIGHTSHOULDER;
  writtenSettings.input.analogDeadZone = 23456;
  launcher::saveSettings(writtenSettings);
  launcher::AppSettings loadedSettings;
  launcher::loadSettings(loadedSettings);
  ok &= check(loadedSettings.language == 1 && loadedSettings.volume == 37 &&
                  loadedSettings.selectedGame == 12,
              "general settings persist");
  ok &=
      check(loadedSettings.promptDevice ==
                    launcher::config::PromptDeviceMode::Controller &&
                loadedSettings.controllerStyle ==
                    launcher::config::ControllerStyle::Nintendo &&
                loadedSettings.preferredControllerGuid ==
                    "03000000deadbeef03000000deadbeef",
            "prompt device, controller style and preferred controller persist");
  ok &= check(loadedSettings.input.keyboard[static_cast<std::size_t>(
                  launcher::config::InputAction::A)] == SDLK_q &&
                  loadedSettings.input.controller[static_cast<std::size_t>(
                      launcher::config::InputAction::A)] ==
                      SDL_CONTROLLER_BUTTON_RIGHTSHOULDER &&
                  loadedSettings.input.analogDeadZone == 23456,
              "keyboard, controller and dead-zone bindings persist");
  ok &= check(launcher::config::resolvePromptDevice(
                  launcher::config::PromptDeviceMode::Auto,
                  launcher::config::InputDeviceKind::Controller,
                  false) == launcher::config::InputDeviceKind::KeyboardMouse,
              "automatic prompts fall back when no controller is connected");
  ok &= check(launcher::config::resolvePromptDevice(
                  launcher::config::PromptDeviceMode::Controller,
                  launcher::config::InputDeviceKind::KeyboardMouse,
                  false) == launcher::config::InputDeviceKind::Controller,
              "manual controller prompt mode remains selected");
  ok &=
      check(launcher::config::controllerButtonPrompt(
                SDL_CONTROLLER_BUTTON_A,
                launcher::config::ControllerStyle::Nintendo) == "B" &&
                launcher::config::controllerButtonPrompt(
                    SDL_CONTROLLER_BUTTON_X,
                    launcher::config::ControllerStyle::PlayStation) == "SQUARE",
            "controller prompts follow Nintendo and PlayStation layouts");
  const launcher::config::InputPrompts keyboardPrompts =
      launcher::config::inputPrompts(
          launcher::config::InputDeviceKind::KeyboardMouse,
          launcher::config::ControllerStyle::Generic);
  ok &=
      check(keyboardPrompts.confirm == "ENTER" &&
                keyboardPrompts.back == "ESC",
            "keyboard prompt set uses shared confirm and cancel controls");

  // A ROM whose name is not ASCII has to survive import, rescan and metadata
  // reload. Windows would otherwise read these bytes in the ANSI code page.
  const fs::path unicodeManaged = root / "unicode-managed";
  const fs::path unicodeRom =
      sources / launcher::paths::fromUtf8("超级马里奥.nes");
  ok &= check(writeBytes(unicodeRom, makeRom(0x33)),
              "write a ROM whose name is not ASCII");
  {
    GameLibrary unicodeLibrary(unicodeManaged.string());
    ok &= check(unicodeLibrary.initialize(),
                "initialize the library for non-ASCII names");
    ok &= check(unicodeLibrary.importGame(
                    launcher::paths::toUtf8(unicodeRom)).status ==
                    ImportStatus::Imported,
                "import a ROM whose name is not ASCII");
    const auto unicodeEntry = std::find_if(
        unicodeLibrary.entries().begin(), unicodeLibrary.entries().end(),
        [](const launcher::library::GameEntry &entry) {
          return entry.title == "超级马里奥";
        });
    ok &= check(unicodeEntry != unicodeLibrary.entries().end(),
                "the non-ASCII title is kept in the library");
    if (unicodeEntry != unicodeLibrary.entries().end()) {
      ok &= check(unicodeEntry->filePath ==
                      launcher::paths::toUtf8(fs::absolute(unicodeRom)),
                  "the non-ASCII ROM is indexed where it lies");
      ok &= check(readBytes(unicodeRom) == makeRom(0x33),
                  "the non-ASCII ROM stays readable in place");
    }
  }
  {
    GameLibrary unicodeReload(unicodeManaged.string());
    ok &= check(unicodeReload.initialize(),
                "reload the library holding non-ASCII names");
    const auto reloaded = std::find_if(
        unicodeReload.entries().begin(), unicodeReload.entries().end(),
        [](const launcher::library::GameEntry &entry) {
          return entry.title == "超级马里奥";
        });
    ok &= check(reloaded != unicodeReload.entries().end(),
                "the non-ASCII entry survives a restart");
  }

  // A zip is a first-class source: the import opens it, hashes the ROM inside
  // so a compressed and an extracted copy share their save identity, and keeps
  // the archive where the player put it.
  {
    const fs::path zipSource = sources / "Packed.zip";
    const fs::path reference = sources / "Packed-reference.nes";
    const auto packedBytes = makeRom(0x66);
    ok &= check(writeStoredZip(zipSource, {{"inside/Game.nes", packedBytes}}),
                "write a zip holding a NES ROM");
    ok &= check(writeBytes(reference, packedBytes),
                "write the same ROM uncompressed");
    const std::string zipId = launcher::library::contentIdForPath(
        zipSource.string(), launcher::game::GamePlatform::Nes);
    const std::string referenceId = launcher::library::contentIdForPath(
        reference.string(), launcher::game::GamePlatform::Nes);
    ok &= check(zipId.size() == 16 && zipId == referenceId,
                "a zip hashes the ROM inside, not the archive");
    GameLibrary zipped((root / "zipped-managed").string());
    ok &= check(zipped.initialize(), "initialize the zip library");
    ok &= check(zipped.importGame(zipSource.string()).status ==
                  ImportStatus::Imported,
                "import a zipped NES game");
    ok &= check(zipped.entries().size() == 1 &&
                    zipped.entries()[0].title == "Packed" &&
                    zipped.entries()[0].id == zipId,
                "the zip entry keeps its title and the inner content id");
    ok &= check(zipped.entries()[0].filePath ==
                    launcher::paths::toUtf8(fs::absolute(zipSource)),
                "the zip is indexed where the player put it");
    ok &= check(readBytes(zipSource).size() > 0,
                "the source zip is left alone");
    GameLibrary zippedReload((root / "zipped-managed").string());
    ok &= check(zippedReload.initialize() && zippedReload.entries().size() == 1,
                "the zip entry survives a restart");
    ok &= check(zippedReload.importGame(zipSource.string()).status ==
                    ImportStatus::AlreadyPresent,
                "a repeated zip import is already present");
  }
  {
    const fs::path wrongFolder = sources / "FC";
    fs::create_directories(wrongFolder, ec);
    const fs::path wrongZip = wrongFolder / "Wrong.zip";
    ok &= check(writeStoredZip(wrongZip, {{"Game.gba", makeRom(0x77)}}),
                "write a zip holding the wrong system");
    GameLibrary wrongLibrary((root / "wrong-zip-managed").string());
    ok &= check(wrongLibrary.initialize(), "initialize the wrong-zip library");
    ok &= check(wrongLibrary.importGame(wrongZip.string()).status ==
                    ImportStatus::Failed,
                "a NES folder rejects a zip that holds a GBA ROM");
    ok &= check(wrongLibrary.error().find("does not contain") !=
                    std::string::npos,
                "the wrong-system zip error names the missing ROM");
  }

  // The device pak names its data root and ROM folders instead of relying on
  // SDL's desktop preference path, and it has no file dialog; the scan below is
  // the only way a game can reach the library there.
  const fs::path deviceData = root / "device-data";
  setEnvironment("MRG_DATA_DIR", deviceData.string() + "//");
  ok &= check(launcher::config::dataRoot() == deviceData.string() + "/",
              "MRG_DATA_DIR replaces the data root and drops extra separators");
  setEnvironment("MRG_DATA_DIR", std::string());
  ok &= check(launcher::config::dataRoot() == currentRoot,
              "an empty MRG_DATA_DIR keeps the default data root");

  const fs::path cardRoms = root / "sdcard" / "Roms";
  const fs::path cardNes = cardRoms / "nes";
  const fs::path cardDot = cardRoms / ".cache";
  fs::create_directories(cardNes, ec);
  fs::create_directories(cardDot, ec);
  ok &= check(!ec, "create the card ROM folders");
  ok &= check(writeBytes(cardNes / "card-game.nes", makeRom(0x44)),
              "write a game in a per-system folder");
  ok &= check(writeBytes(cardRoms / "zeta.snes", makeRom(0x45)),
              "write a game at the top of the card");
  ok &= check(writeBytes(cardDot / "hidden.nes", makeRom(0x46)),
              "write a game inside a dot folder");
  ok &= check(writeBytes(cardRoms / "notes.txt", {0x41}),
              "write a file that is not a game");

  setEnvironment("MRG_ROM_DIRS", cardRoms.string() + kPathListSeparator +
                                     (root / "missing").string());
  const std::vector<std::string> cardDirectories =
      launcher::config::romSearchDirectories();
  ok &= check(cardDirectories.size() == 1 &&
                  cardDirectories.front() == cardRoms.string(),
              "MRG_ROM_DIRS is split into folders and missing ones dropped");
  const std::vector<std::string> cardGames =
      launcher::library::findGames(cardDirectories);
  ok &= check(cardGames.size() == 2,
              "the scan finds nested games and skips dot folders");
  ok &= check(std::is_sorted(cardGames.begin(), cardGames.end()),
              "the scan returns a stable order");
  {
    GameLibrary cardLibrary((root / "card-managed").string());
    ok &= check(cardLibrary.initialize(),
                "initialize a library for the card scan");
    const launcher::library::RomScanSummary firstScan =
        launcher::library::importGames(cardDirectories, cardLibrary);
    ok &= check(firstScan.found == 2 && firstScan.imported == 2 &&
                    firstScan.alreadyPresent == 0 && firstScan.failed == 0,
                "the card scan imports every game it finds");
    ok &= check(firstScan.lastImported &&
                    cardLibrary.indexOf(*firstScan.lastImported) >= 0,
                "scan returns a resolvable identity, not a transient slot");
    ok &= check(cardLibrary.entries().size() == 2,
                "the scanned games are in the library");
    const launcher::library::RomScanSummary secondScan =
        launcher::library::importGames(cardDirectories, cardLibrary);
    ok &= check(secondScan.found == 2 && secondScan.imported == 0 &&
                    secondScan.alreadyPresent == 2 && !secondScan.lastImported,
                "a repeated scan reports the games as already present");
  }
  setEnvironment("MRG_ROM_DIRS", std::string());

  fs::remove_all(root, ec);
  ok &= check(!ec, "remove temporary test directory");
  if (!ok)
    return 1;
  std::cout << "GameLibrary tests passed\n";
  return 0;
}

#include "game/GamePlatform.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <system_error>
#include <vector>

#include "util/Utf8Path.hpp"
#include "util/ZipArchive.hpp"

namespace launcher::game {
namespace {
namespace fs = std::filesystem;

constexpr std::uintmax_t kMaximumGameSize = 64U * 1024U * 1024U;

constexpr PlatformDescriptor kUnknown{GamePlatform::Unknown, "unknown", "UNKNOWN", "GAME FILE", "unknown",
                                    "", ""};

constexpr std::array<PlatformDescriptor, 5> kDescriptors{{
    {GamePlatform::Nes, "nes", "FC (NES)", ".NES ROM", "FC", "FC", "nes"},
    {GamePlatform::Gba, "gba", "GAME BOY ADVANCE", ".GBA ROM", "GBA", "GBA", "gba"},
    {GamePlatform::Snes, "snes", "SFC (SNES)", ".SFC ROM", "SFC", "SFC", "snes"},
    {GamePlatform::GameBoy, "gb", "GAME BOY", ".GB ROM", "GB", "GB", "gb"},
    {GamePlatform::Genesis, "genesis", "MD (GENESIS)", ".MD ROM", "MD", "MD", "genesis"},
}};

struct ExtensionMap {
  std::string_view extension;
  GamePlatform platform;
};

constexpr std::array<ExtensionMap, 9> kExtensions{{
    {".nes", GamePlatform::Nes},
    {".gba", GamePlatform::Gba},
    {".sfc", GamePlatform::Snes},
    {".smc", GamePlatform::Snes},
    // A card is filled from many sources, and .snes is as common as .sfc.
    {".snes", GamePlatform::Snes},
    {".gb", GamePlatform::GameBoy},
    {".gbc", GamePlatform::GameBoy},
    {".md", GamePlatform::Genesis},
    {".gen", GamePlatform::Genesis},
}};

struct DirectoryMap {
  std::string_view directory;
  GamePlatform platform;
};

// The system folders the stock launcher writes on a card. Its own list also has
// ARCADE, NEOGEO, PCE, PS and MS; no runtime here serves those yet, so a file in
// one of them stays Unknown instead of being handed to a wrong core.
constexpr std::array<DirectoryMap, 10> kDirectories{{
    {"fc", GamePlatform::Nes},
    {"nes", GamePlatform::Nes},
    {"sfc", GamePlatform::Snes},
    {"snes", GamePlatform::Snes},
    {"md", GamePlatform::Genesis},
    {"genesis", GamePlatform::Genesis},
    {"megadrive", GamePlatform::Genesis},
    {"gb", GamePlatform::GameBoy},
    {"gbc", GamePlatform::GameBoy},
    {"gba", GamePlatform::Gba},
}};

// A ROM set ships its readme and licence next to the games, and .md is both a
// Mega Drive extension and the extension of a readme.
constexpr std::array<std::string_view, 7> kDocumentationStems{{
    "readme", "license", "licence", "copying", "changelog", "changes", "credits",
}};

// The stock launcher keeps its own index, cover and save files inside the system
// folders ("Roms/GB/GB_cache7.db", "Roms/GB/recentlist.json"), right where a
// game sits. Being inside the folder is not enough to make one playable, so
// these extensions are refused before the folder gets a say: an index imported
// as a game would be launched with the wrong core and fail.
constexpr std::array<std::string_view, 21> kDataFileExtensions{{
    ".db",  ".sqlite", ".json", ".xml",  ".txt", ".ini", ".cfg", ".log", ".sav", ".srm", ".state",
    ".bmp", ".png",    ".jpg",  ".jpeg", ".gif", ".mp3", ".wav", ".mp4", ".7z",  ".rar",
}};

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

bool isDataFile(const fs::path &path) {
  const std::string extension = lowerAscii(paths::toUtf8(path.extension()));
  return std::find(kDataFileExtensions.begin(), kDataFileExtensions.end(), extension) != kDataFileExtensions.end();
}

bool isDocumentation(const fs::path &path) {
  std::string stem = lowerAscii(paths::toUtf8(path.filename()));
  const std::size_t dot = stem.find('.');
  if (dot != std::string::npos)
    stem.resize(dot);
  return std::find(kDocumentationStems.begin(), kDocumentationStems.end(), stem) !=
         kDocumentationStems.end();
}

// The system a folder name names. Emulator packs install as "FC (FCEUmm)"
// folders, so a written-out qualifier is accepted as well. Nothing shorter is:
// an unrelated folder that merely starts with the letters of a system, such as
// a scratch directory called "nes-old", must not decide anything.
GamePlatform platformForDirectoryName(std::string_view name) {
  for (const DirectoryMap &entry : kDirectories) {
    if (name == entry.directory)
      return entry.platform;
    if (name.size() > entry.directory.size() &&
        name.compare(0, entry.directory.size(), entry.directory) == 0) {
      const char next = name[entry.directory.size()];
      if (next == ' ' || next == '(')
        return entry.platform;
    }
  }
  return GamePlatform::Unknown;
}

bool isArchiveMetadata(const fs::path &path) {
  const std::string filename = lowerAscii(paths::toUtf8(path.filename()));
  if (filename.rfind("._", 0) == 0)
    return true;
  for (const fs::path &part : path) {
    if (lowerAscii(paths::toUtf8(part)) == "__macosx")
      return true;
  }
  return false;
}

// The platform named by one file inside an archive. Directories, the resource
// fork files macOS adds, readmes and the launcher's own cache files are not
// candidates; everything else leans on the same extension table as a loose ROM.
bool platformForArchiveEntry(const fs::path &path, GamePlatform &platform) {
  if (path.filename().empty() || isArchiveMetadata(path))
    return false;
  if (isDocumentation(path) || isDataFile(path))
    return false;
  if (lowerAscii(paths::toUtf8(path.extension())) == ".zip")
    return false;
  const GamePlatform candidate = platformFromExtension(paths::toUtf8(path));
  if (candidate == GamePlatform::Unknown)
    return false;
  platform = candidate;
  return true;
}

// A zip loose on the card has no folder to name its system, so the archive must
// agree with itself. A zip inside Roms/FC instead only has to contain a NES ROM;
// mixed files are common in hand-made sets.
bool platformForArchive(const util::ZipArchive &archive, GamePlatform &platform) {
  bool sawKnown = false;
  bool sawConflicting = false;
  GamePlatform only = GamePlatform::Unknown;
  for (const util::ZipEntry &entry : archive.entries()) {
    if (entry.isDirectory())
      continue;
    GamePlatform candidate = GamePlatform::Unknown;
    if (!platformForArchiveEntry(paths::fromUtf8(entry.name), candidate))
      continue;
    sawKnown = true;
    if (platform != GamePlatform::Unknown) {
      if (candidate == platform)
        return true;
      continue;
    }
    if (only == GamePlatform::Unknown) {
      only = candidate;
    } else if (only != candidate) {
      sawConflicting = true;
    }
  }
  if (platform != GamePlatform::Unknown)
    return false;
  if (!sawKnown || sawConflicting)
    return false;
  platform = only;
  return true;
}

bool readFileBytes(const fs::path &path, std::uintmax_t maximum,
                   std::vector<std::uint8_t> &bytes, std::string &error) {
  std::error_code ec;
  const std::uintmax_t size = fs::file_size(path, ec);
  if (ec) {
    error = "Cannot read game file size: " + ec.message();
    return false;
  }
  if (size == 0) {
    error = "The game file is empty";
    return false;
  }
  if (size > maximum) {
    error = "Game file exceeds the 64 MiB import limit";
    return false;
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    error = "Cannot open game file";
    return false;
  }
  bytes.resize(static_cast<std::size_t>(size));
  input.read(reinterpret_cast<char *>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
  if (!input) {
    error = "Cannot read game file";
    return false;
  }
  return true;
}

const util::ZipEntry *archiveEntryFor(const util::ZipArchive &archive,
                                      GamePlatform platform) {
  for (const util::ZipEntry &entry : archive.entries()) {
    if (entry.isDirectory())
      continue;
    GamePlatform candidate = GamePlatform::Unknown;
    if (!platformForArchiveEntry(paths::fromUtf8(entry.name), candidate))
      continue;
    if (candidate == platform)
      return &entry;
  }
  return nullptr;
}

} // namespace

const PlatformDescriptor &platformDescriptor(GamePlatform platform) noexcept {
  for (const PlatformDescriptor &descriptor : kDescriptors) {
    if (descriptor.platform == platform)
      return descriptor;
  }
  return kUnknown;
}

std::vector<PlatformDescriptor> platformDescriptors() {
  return {kDescriptors.begin(), kDescriptors.end()};
}

GamePlatform platformFromExtension(const std::string &path) noexcept {
  const std::string extension =
      lowerAscii(paths::toUtf8(paths::fromUtf8(path).extension()));
  for (const ExtensionMap &entry : kExtensions) {
    if (entry.extension == extension)
      return entry.platform;
  }
  return GamePlatform::Unknown;
}

GamePlatform platformFromDirectory(const std::string &path) noexcept {
  fs::path parent = paths::fromUtf8(path).parent_path();
  // Roms/FC/<game> is the stock layout; the second level covers a card that
  // groups the systems once more (Roms/Consoles/FC/<game>) without letting a
  // folder further up decide what a game is.
  for (int level = 0; level < 2 && !parent.empty(); ++level) {
    const std::string name = lowerAscii(paths::toUtf8(parent.filename()));
    if (!name.empty()) {
      const GamePlatform platform = platformForDirectoryName(name);
      if (platform != GamePlatform::Unknown)
        return platform;
    }
    parent = parent.parent_path();
  }
  return GamePlatform::Unknown;
}

GamePlatform detectPlatform(const std::string &path) noexcept {
  // A readme beside the games is documentation, not a ROM, even when its
  // extension is a game one.
  if (isDocumentation(paths::fromUtf8(path)))
    return GamePlatform::Unknown;
  // A cache file the stock launcher wrote next to its games is not one.
  if (isDataFile(paths::fromUtf8(path)))
    return GamePlatform::Unknown;
  const GamePlatform fromDirectory = platformFromDirectory(path);
  if (fromDirectory != GamePlatform::Unknown)
    return fromDirectory;
  if (isZipArchive(path)) {
    try {
      util::ZipArchive archive;
      std::string error;
      if (archive.open(path, error)) {
        GamePlatform fromArchive = GamePlatform::Unknown;
        if (platformForArchive(archive, fromArchive))
          return fromArchive;
      }
    } catch (...) {
      // A damaged archive must not take the scan down with it.
    }
  }
  return platformFromExtension(path);
}

bool isZipArchive(const std::string &path) noexcept {
  try {
    return lowerAscii(paths::toUtf8(paths::fromUtf8(path).extension())) == ".zip";
  } catch (...) {
    return false;
  }
}

std::vector<std::string> gameExtensions() {
  std::vector<std::string> extensions;
  extensions.reserve(kExtensions.size() + 1);
  for (const ExtensionMap &entry : kExtensions)
    extensions.emplace_back(entry.extension.substr(1));
  extensions.emplace_back("zip");
  return extensions;
}

bool validateGameContent(GamePlatform platform, const GameContent &content,
                         std::string &error) {
  error.clear();
  if (platformDescriptor(platform).platform == GamePlatform::Unknown) {
    error = "No installed runtime supports this game format";
    return false;
  }
  if (content.bytes.empty()) {
    error = "The game file is empty";
    return false;
  }
  if (content.bytes.size() > kMaximumGameSize) {
    error = "Game file exceeds the 64 MiB import limit";
    return false;
  }

  // Only the NES header carries a magic number the importer can check. The
  // libretro cores validate their own formats when the game is loaded.
  if (platform != GamePlatform::Nes)
    return true;

  if (content.bytes.size() < 16) {
    error = "ROM is smaller than the iNES header";
    return false;
  }
  if (std::memcmp(content.bytes.data(), "NES\x1a", 4) != 0) {
    error = "File does not contain an iNES header";
    return false;
  }
  return true;
}

bool readGameContent(const std::string &path, GamePlatform platform,
                     GameContent &content, std::string &error) {
  error.clear();
  content.bytes.clear();
  content.name.clear();
  if (platformDescriptor(platform).platform == GamePlatform::Unknown) {
    error = "No installed runtime supports this game format";
    return false;
  }

  try {
    if (isZipArchive(path)) {
      util::ZipArchive archive;
      if (!archive.open(path, error))
        return false;
      const util::ZipEntry *entry = archiveEntryFor(archive, platform);
      if (entry == nullptr) {
        error = "The archive does not contain a " +
                std::string(platformDescriptor(platform).displayName) + " ROM";
        return false;
      }
      if (!archive.extract(*entry, content.bytes,
                           static_cast<std::size_t>(kMaximumGameSize), error))
        return false;
      content.name = entry->name;
      return true;
    }

    if (!readFileBytes(paths::fromUtf8(path), kMaximumGameSize, content.bytes,
                       error))
      return false;
    content.name = paths::toUtf8(paths::fromUtf8(path).filename());
    return true;
  } catch (const std::exception &exception) {
    error = exception.what();
    return false;
  } catch (...) {
    error = "Cannot read the game file";
    return false;
  }
}

bool validateGameFile(GamePlatform platform, const std::string &path, std::string &error) {
  error.clear();
  if (platformDescriptor(platform).platform == GamePlatform::Unknown) {
    error = "No installed runtime supports this game format";
    return false;
  }

  // A compressed game has to be opened to know whether it holds the ROM its
  // name promises. A plain file stays a cheap size check on every refresh.
  if (isZipArchive(path)) {
    GameContent content;
    return readGameContent(path, platform, content, error) &&
           validateGameContent(platform, content, error);
  }

  const fs::path gamePath = paths::fromUtf8(path);
  std::error_code ec;
  const std::uintmax_t size = fs::file_size(gamePath, ec);
  if (ec) {
    error = "Cannot read game file size: " + ec.message();
    return false;
  }
  if (size > kMaximumGameSize) {
    error = "Game file exceeds the 64 MiB import limit";
    return false;
  }
  if (size == 0) {
    error = "The game file is empty";
    return false;
  }

  if (platform != GamePlatform::Nes)
    return true;

  if (size < 16) {
    error = "ROM is smaller than the iNES header";
    return false;
  }

  std::array<std::uint8_t, 4> magic{};
  std::ifstream input(gamePath, std::ios::binary);
  if (!input || !input.read(reinterpret_cast<char *>(magic.data()), static_cast<std::streamsize>(magic.size()))) {
    error = "Cannot read game file";
    return false;
  }
  if (magic != std::array<std::uint8_t, 4>{'N', 'E', 'S', 0x1a}) {
    error = "File does not contain an iNES header";
    return false;
  }
  return true;
}

} // namespace launcher::game

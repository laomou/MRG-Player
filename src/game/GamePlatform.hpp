#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace launcher::game {

// A platform is a console family rather than a specific emulator: the built-in
// core serves the NES, and the libretro back end serves the rest. Values are
// persisted in the library metadata as integers, so new platforms may only be
// appended.
enum class GamePlatform { Unknown, Nes, Gba, Snes, GameBoy, Genesis };

struct PlatformDescriptor {
  GamePlatform platform = GamePlatform::Unknown;
  std::string_view id;
  std::string_view displayName;
  std::string_view fileTypeLabel;
  std::string_view managedDirectory;
  // The folder a card uses for this system, as the stock launcher names it, or
  // empty when it has none. The launcher's own folders are named the same way,
  // so one system has one name everywhere a player can see it.
  std::string_view cardDirectory;
  // What an earlier build called the managed folder, before it used the card's
  // names. Kept so the data a player already owns can be moved once instead of
  // being orphaned.
  std::string_view legacyManagedDirectory;
};

[[nodiscard]] const PlatformDescriptor &platformDescriptor(GamePlatform platform) noexcept;
// Every platform the launcher imports, in the order they are listed. A copy, so
// the table stays private to the file that owns it.
[[nodiscard]] std::vector<PlatformDescriptor> platformDescriptors();
[[nodiscard]] GamePlatform platformFromExtension(const std::string &path) noexcept;
// The platform the enclosing folders name, or Unknown when they name none.
[[nodiscard]] GamePlatform platformFromDirectory(const std::string &path) noexcept;
// The platform of a file: its system folder first, its extension second, and
// Unknown for the documentation a ROM set ships beside its games.
[[nodiscard]] GamePlatform detectPlatform(const std::string &path) noexcept;
[[nodiscard]] bool validateGameFile(GamePlatform platform, const std::string &path, std::string &error);

// A game as the runtime needs it: the bytes the core receives, plus the name of
// the file those bytes came from. For a zip that name is the ROM inside the
// archive, so staging a copy keeps the extension the core expects instead of
// handing it a .zip.
struct GameContent {
  std::vector<std::uint8_t> bytes;
  std::string name;
};

[[nodiscard]] bool isZipArchive(const std::string &path) noexcept;
// Read the ROM bytes from a plain file or from a zip. A zip must hold exactly
// the system its folder names, or a single recognized ROM when it is loose.
[[nodiscard]] bool readGameContent(const std::string &path, GamePlatform platform,
                                   GameContent &content, std::string &error);
// The checks a core cannot do before it sees the bytes: the size cap and the
// iNES magic. Kept separate so the library can validate without loading every
// plain ROM into memory on each refresh.
[[nodiscard]] bool validateGameContent(GamePlatform platform,
                                       const GameContent &content,
                                       std::string &error);
// Every file extension the importers accept, without the leading dot.
[[nodiscard]] std::vector<std::string> gameExtensions();

} // namespace launcher::game

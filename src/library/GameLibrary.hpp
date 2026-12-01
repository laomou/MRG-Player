#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "game/GameKey.hpp"
#include "runtime/VideoOptions.hpp"

namespace launcher::library {

struct GameEntry {
  std::string id;
  std::string title;
  std::string filePath;
  game::GamePlatform platform = game::GamePlatform::Unknown;
  bool favorite = false;
  std::uint64_t playSeconds = 0;
  std::int64_t lastPlayed = 0;

  [[nodiscard]] game::GameKey key() const { return {platform, id}; }
};

enum class ImportStatus { Imported, AlreadyPresent, Failed };

// A result owns its identity and diagnostic across subsequent library changes.
struct ImportResult {
  ImportStatus status = ImportStatus::Failed;
  std::optional<game::GameKey> key;
  std::string error;
};

// The id an import would give this file. Opening a ROM straight from the card
// reuses it, so the same game keeps one save file, one cover and one play-time
// record whether it is started from the library or from the desktop.
[[nodiscard]] std::string contentIdForPath(const std::string &path,
                                          game::GamePlatform platform);

// The name to show for a file outside the library: the stem with the content-id
// suffix of an imported copy removed.
[[nodiscard]] std::string titleForPath(const std::string &path);

class GameLibrary {
public:
  explicit GameLibrary(std::string directoryOverride = {});

  bool initialize();
  [[nodiscard]] ImportResult importGame(const std::string &sourcePath);
  bool removeGame(const game::GameKey &key);
  bool setFavorite(const game::GameKey &key, bool favorite);
  bool setCustomTitle(const game::GameKey &key, std::string title);
  bool recordPlaySession(const game::GameKey &key, std::uint64_t seconds,
                         std::int64_t lastPlayed);

  // Per-game video overrides fall back to the global settings when absent.
  [[nodiscard]] bool videoOverride(
      const game::GameKey &key, runtime::VideoOptions &options) const noexcept;
  bool setVideoOverride(const game::GameKey &key,
                        const runtime::VideoOptions &options);
  bool clearVideoOverride(const game::GameKey &key);

  // Favorites lead the shelf; each priority group is ordered case-insensitively
  // by display title. Platform and identity only break equal-title ties.
  [[nodiscard]] const std::vector<GameEntry> &entries() const noexcept;
  [[nodiscard]] std::size_t slotCount() const noexcept;
  [[nodiscard]] const std::string &directory() const noexcept;
  [[nodiscard]] std::string_view error() const noexcept;
  [[nodiscard]] int indexOfPath(const std::string &path) const noexcept;
  [[nodiscard]] int indexOf(const game::GameKey &key) const noexcept;
  // True when this exact file is already indexed and has not changed since it
  // was last checked. A scan uses it to skip a game whose bytes are known: the
  // import would have to read and decompress the whole thing to notice that it
  // is already in the library.
  [[nodiscard]] bool knowsUnchangedFile(const std::string &path) const;

private:
  struct Metadata {
    bool favorite = false;
    std::uint64_t playSeconds = 0;
    std::int64_t lastPlayed = 0;
    bool hasVideoOverride = false;
    runtime::VideoOptions video;
    std::string customTitle;
    // Where the ROM lives. The library indexes files, it does not copy them, so
    // the path is the only thing tying an entry to the bytes on the card.
    std::string path;
    // What the file looked like the last time it passed validation. A start
    // re-checks every entry, and checking a zip means inflating the whole ROM
    // inside it, so an unchanged file is recognised by size and mtime and left
    // alone. Zero means "never checked", which forces the one slow pass.
    std::uint64_t validatedSize = 0;
    std::int64_t validatedMtime = 0;
  };

  bool refresh();
  bool loadMetadata();
  bool saveMetadata();
  [[nodiscard]] static std::string metadataKey(const std::string &id,
                                               game::GamePlatform platform);

  std::string directoryOverride_;
  std::string directory_;
  std::string error_;
  std::vector<GameEntry> entries_;
  std::unordered_map<std::string, Metadata> metadata_;
};

} // namespace launcher::library

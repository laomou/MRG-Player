#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "game/GameKey.hpp"
#include "runtime/IGameRuntime.hpp"

namespace launcher {
struct AppSettings;
namespace library {
class GameLibrary;
}
namespace runtime {

struct SessionResult {
  bool ok = false;
  std::string error;
};

struct FinishedSession {
  game::GameKey key;
  std::uint64_t seconds = 0;
  std::string error;
};

// Owns runtime lifetime and records only unpaused wall time. The library must
// outlive the session; finish before destroying SDL's renderer/audio context.
class GameSession final {
public:
  using Factory = std::function<std::unique_ptr<IGameRuntime>(
      game::GamePlatform)>;
  using Clock = std::function<std::uint64_t()>;

  explicit GameSession(library::GameLibrary &library, Factory factory = {},
                       Clock clock = {});
  ~GameSession();
  GameSession(const GameSession &) = delete;
  GameSession &operator=(const GameSession &) = delete;

  // An occupied session rejects replacement. Failed starts leave it empty.
  [[nodiscard]] SessionResult start(const library::GameEntry &entry,
                                    SDL_Renderer *renderer,
                                    const AppSettings &settings);
  void setPaused(bool paused);
  // Stops and records at most once, including a zero-length successful start.
  [[nodiscard]] std::optional<FinishedSession> finish();
  void applySettings(const AppSettings &settings);
  void previewVideo(const VideoOptions &video);

  // Borrowed for frame, input and core commands, not lifecycle operations.
  [[nodiscard]] IGameRuntime *runtime() const noexcept {
    return runtime_.get();
  }
  [[nodiscard]] const game::GameKey &key() const noexcept { return key_; }
  [[nodiscard]] const std::string &title() const noexcept { return title_; }
  [[nodiscard]] const VideoOptions &video() const noexcept { return video_; }

private:
  library::GameLibrary &library_;
  Factory factory_;
  Clock clock_;
  std::unique_ptr<IGameRuntime> runtime_;
  game::GameKey key_;
  std::string title_;
  VideoOptions video_;
  bool paused_ = false;
  std::uint64_t activeSince_ = 0;
  std::uint64_t elapsed_ = 0;
};

} // namespace runtime
} // namespace launcher

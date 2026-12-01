#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

#include "config/Settings.hpp"
#include "library/GameLibrary.hpp"
#include "runtime/GameSession.hpp"

namespace {
using namespace launcher;
struct Observed {
  int stopped = 0;
  int destroyed = 0;
  int pauses = 0;
  bool fail = false;
  bool fast = false;
  bool slow = false;
  bool muted = false;
  int volume = 0;
  int runahead = 0;
  runtime::VideoOptions video;
};

class TestRuntime final : public runtime::IGameRuntime {
public:
  explicit TestRuntime(Observed &observed) : observed_(observed) {}
  ~TestRuntime() override { ++observed_.destroyed; }
  bool load(const library::GameEntry &, SDL_Renderer *, int) override {
    return !observed_.fail;
  }
  void stop() override { ++observed_.stopped; }
  void handleEvent(const SDL_Event &) override {}
  void releaseInput() noexcept override {}
  void update() override {}
  void render(SDL_Renderer *) const override {}
  void setVolume(int volume) noexcept override { observed_.volume = volume; }
  void setMuted(bool muted) noexcept override { observed_.muted = muted; }
  void setInputBindings(const config::InputBindings &) override {}
  void setPaused(bool) noexcept override { ++observed_.pauses; }
  void setFastForward(bool fast) noexcept override { observed_.fast = fast; }
  void setSlowMotion(bool slow) noexcept override { observed_.slow = slow; }
  void setRunaheadFrames(int frames) noexcept override {
    observed_.runahead = frames;
  }
  void setVideoOptions(const runtime::VideoOptions &video) noexcept override {
    observed_.video = video;
  }
  runtime::StateStatus saveState(int, std::string &) override {
    return runtime::StateStatus::Unsupported;
  }
  runtime::StateStatus loadState(int, std::string &) override {
    return runtime::StateStatus::Unsupported;
  }
  bool statePresent(int) const noexcept override { return false; }
  game::GamePlatform platform() const noexcept override {
    return game::GamePlatform::Nes;
  }
  std::string_view name() const noexcept override { return "test"; }
  std::string_view error() const noexcept override { return "load rejected"; }

private:
  Observed &observed_;
};

bool check(bool condition, const char *message) {
  if (!condition)
    std::cerr << "FAIL: " << message << '\n';
  return condition;
}
} // namespace

int main() {
  namespace fs = std::filesystem;
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const auto root = fs::temp_directory_path() /
                    ("mrg-session-" + std::to_string(stamp));
  fs::create_directories(root);
  const auto rom = root / "game.nes";
  std::vector<char> bytes(16 + 16384, 0);
  bytes[0] = 'N';
  bytes[1] = 'E';
  bytes[2] = 'S';
  bytes[3] = 0x1a;
  bytes[4] = 1;
  {
    std::ofstream output(rom, std::ios::binary);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }
  library::GameLibrary library((root / "library").string());
  bool ok = check(library.initialize(), "initialize real library");
  const auto imported = library.importGame(rom.string());
  if (!imported.key) {
    std::cerr << imported.error << '\n';
    return 1;
  }
  const auto entry = library.entries().front();
  Observed observed;
  std::uint64_t now = 0;
  auto factory = [&](game::GamePlatform) {
    return std::make_unique<TestRuntime>(observed);
  };
  AppSettings settings;
  settings.audioMuted = true;
  settings.volume = 37;
  settings.runahead = 2;
  settings.videoOverscan = 99;
  runtime::VideoOptions overrideVideo;
  overrideVideo.overscan = 4;
  ok &= check(library.setVideoOverride(entry.key(), overrideVideo),
              "persist game display override");
  {
    runtime::GameSession session(library, factory, [&] { return now; });
    session.setPaused(true);
    ok &= check(!session.finish(), "idle finish produces no record");
    observed.fail = true;
    const auto failed = session.start(entry, nullptr, settings);
    ok &= check(!failed.ok && failed.error == "load rejected" &&
                    !session.runtime() && session.key().id.empty() &&
                    !session.finish() && observed.stopped == 1,
                "failed load cleans runtime without recording a session");
    observed.fail = false;
    ok &= check(session.start(entry, nullptr, settings).ok,
                "recover from failure and start at clock zero");
    ok &= check(session.key() == entry.key() &&
                    session.title() == entry.title &&
                    observed.volume == 37 && observed.muted &&
                    observed.runahead == 2 && observed.video.overscan == 4,
                "identity and resolved options belong to the session");
    ok &= check(!session.start(entry, nullptr, settings).ok,
                "reject replacement without losing the active game");
    session.runtime()->setFastForward(true);
    session.runtime()->setSlowMotion(true);
    now = 1500;
    session.setPaused(true);
    session.setPaused(true);
    ok &= check(observed.pauses == 1 && !observed.fast && !observed.slow,
                "pause is idempotent and resets playback speed");
    now = 9000;
    session.setPaused(false);
    session.setPaused(false);
    now = 9750;
    const auto finished = session.finish();
    ok &= check(finished && finished->key == entry.key() &&
                    finished->seconds == 2 && finished->error.empty() &&
                    !session.runtime() && session.key().id.empty(),
                "finish accumulates segments before truncating seconds");
    ok &= check(!session.finish() && observed.stopped == 2 &&
                    observed.destroyed == 2,
                "repeated finish neither stops nor records twice");
    ok &= check(library.entries().front().playSeconds == 2,
                "pause duration is excluded from persistent play time");
    ok &= check(session.start(entry, nullptr, settings).ok,
                "finished session can start another game");
    runtime::VideoOptions preview;
    preview.overscan = 8;
    session.previewVideo(preview);
    ok &= check(session.video().overscan == 8 && observed.video.overscan == 8,
                "temporary preview reaches the runtime");
    session.applySettings(settings);
    ok &= check(session.video().overscan == 4,
                "reapplying settings restores persisted override");
    ok &= check(library.clearVideoOverride(entry.key()), "clear override");
    session.applySettings(settings);
    ok &= check(session.video().overscan == runtime::kMaxOverscan,
                "global display settings are clamped without an override");
    now += 3100;
    session.setPaused(true);
    now += 10000;
  }
  ok &= check(observed.stopped == 3 && observed.destroyed == 3 &&
                  library.entries().front().playSeconds == 5,
              "destruction finishes a paused session exactly once");
  library::GameLibrary reloaded((root / "library").string());
  ok &= check(reloaded.initialize() &&
                  reloaded.entries().front().playSeconds == 5,
              "session statistics survive reload");
  runtime::GameSession unsupported(library);
  auto unknown = entry;
  unknown.platform = game::GamePlatform::Unknown;
  ok &= check(!unsupported.start(unknown, nullptr, settings).ok &&
                  !unsupported.finish(),
              "default factory rejects unknown format");
  fs::remove_all(root);
  return ok ? 0 : 1;
}

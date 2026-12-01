#include "runtime/GameSession.hpp"

#include <algorithm>
#include <ctime>
#include <utility>

#include "config/Settings.hpp"
#include "library/GameLibrary.hpp"
#include "runtime/RuntimeRegistry.hpp"

namespace launcher::runtime {

GameSession::GameSession(library::GameLibrary &library, Factory factory,
                         Clock clock)
    : library_(library), factory_(std::move(factory)),
      clock_(std::move(clock)) {
  if (!factory_)
    factory_ = [](game::GamePlatform platform) {
      return RuntimeRegistry{}.create(platform);
    };
  if (!clock_)
    clock_ = [] { return SDL_GetTicks64(); };
}

GameSession::~GameSession() { (void)finish(); }

SessionResult GameSession::start(const library::GameEntry &entry,
                                 SDL_Renderer *renderer,
                                 const AppSettings &settings) {
  if (runtime_)
    return {false, "A game session is already running"};
  if (entry.filePath.empty())
    return {false, "Choose a ROM before starting a game"};
  auto next = factory_(entry.platform);
  if (!next)
    return {false, "No installed runtime supports this platform"};
  next->setInputBindings(settings.input);
  if (!next->load(entry, renderer, settings.volume)) {
    const std::string error(next->error());
    next->stop();
    return {false, error};
  }
  key_ = entry.key();
  title_ = entry.title;
  runtime_ = std::move(next);
  applySettings(settings);
  elapsed_ = 0;
  paused_ = false;
  activeSince_ = clock_();
  return {true, {}};
}

void GameSession::setPaused(bool paused) {
  if (!runtime_ || paused_ == paused)
    return;
  const auto now = clock_();
  if (paused) {
    elapsed_ += now - activeSince_;
    runtime_->setFastForward(false);
    runtime_->setSlowMotion(false);
  } else {
    activeSince_ = now;
  }
  paused_ = paused;
  runtime_->setPaused(paused);
}

std::optional<FinishedSession> GameSession::finish() {
  if (!runtime_)
    return std::nullopt;
  setPaused(true);
  runtime_->stop();
  runtime_.reset();
  FinishedSession result{key_, elapsed_ / 1000, {}};
  if (!library_.recordPlaySession(key_, result.seconds,
                                 static_cast<std::int64_t>(std::time(nullptr))))
    result.error = std::string(library_.error());
  key_ = {};
  title_.clear();
  elapsed_ = 0;
  paused_ = false;
  return result;
}

void GameSession::applySettings(const AppSettings &settings) {
  VideoOptions video;
  video.aspect =
      static_cast<AspectMode>(std::clamp(settings.videoAspect, 0, 2));
  video.integerScale = settings.videoIntegerScale;
  video.overscan = std::clamp(settings.videoOverscan, 0, kMaxOverscan);
  if (runtime_)
    (void)library_.videoOverride(key_, video);
  previewVideo(video);
  if (!runtime_)
    return;
  runtime_->setVolume(settings.volume);
  runtime_->setInputBindings(settings.input);
  runtime_->setMuted(settings.audioMuted);
  runtime_->setFastForwardAudio(settings.fastForwardAudio != 0);
  runtime_->setRewindEnabled(settings.rewind);
  runtime_->setRunaheadFrames(settings.runahead);
}

void GameSession::previewVideo(const VideoOptions &video) {
  video_ = video;
  if (runtime_)
    runtime_->setVideoOptions(video_);
}

} // namespace launcher::runtime

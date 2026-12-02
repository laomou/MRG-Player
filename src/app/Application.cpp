#include "app/Application.hpp"

#include <SDL.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/LaunchOptions.hpp"
#include "app/LaunchPlan.hpp"
#include "config/AppPaths.hpp"
#include "config/DataLayout.hpp"
#include "config/InputBindings.hpp"
#include "config/Settings.hpp"
#include "i18n/Localization.hpp"
#include "input/BrickInput.hpp"
#include "input/MenuRepeatTiming.hpp"
#include "input/SettingsRepeat.hpp"
#include "library/GameLibrary.hpp"
#include "library/RomScanner.hpp"
#include "model/Game.hpp"
#include "platform/BrickLed.hpp"
#include "platform/RomFilePicker.hpp"
#include "runtime/GameSession.hpp"
#include "runtime/IGameRuntime.hpp"
#include "runtime/RuntimeRegistry.hpp"
#include "runtime/libretro/CoreManager.hpp"
#include "util/ImageFile.hpp"
#include "util/Updater.hpp"
#include "util/Utf8Path.hpp"
#include "ui/CoverCache.hpp"
#include "ui/Dialog.hpp"
#include "ui/GameManagementScreen.hpp"
#include "ui/SettingsPage.hpp"
#include "ui/HomeScreen.hpp"
#include "ui/PauseMenuScreen.hpp"
#include "ui/GameControls.hpp"
#include "ui/Primitives.hpp"
#include "ui/SettingsScreen.hpp"
#include "ui/Theme.hpp"
#include "util/PngWriter.hpp"

namespace launcher {
namespace {

enum class Screen { Home, Settings, Management, Game, Pause, More };

// The device profile compiles the downloader out (CMake: MRG_ENABLE_CORE_DOWNLOAD).
#if defined(MRG_ENABLE_CORE_DOWNLOAD) && MRG_ENABLE_CORE_DOWNLOAD
constexpr bool kCoreDownloadEnabled = true;
#else
constexpr bool kCoreDownloadEnabled = false;
#endif

// A core library is a few megabytes, so one decimal keeps the installer line
// readable without the row growing with the download.
std::string formatCoreSize(std::uintmax_t bytes) {
  constexpr double kBytesPerKib = 1024.0;
  char buffer[32] = {};
  if (bytes >= 1024U * 1024U)
    std::snprintf(buffer, sizeof(buffer), "%.1f MB",
                  static_cast<double>(bytes) / (kBytesPerKib * kBytesPerKib));
  else
    std::snprintf(buffer, sizeof(buffer), "%.0f KB",
                  static_cast<double>(bytes) / kBytesPerKib);
  return buffer;
}

// The Brick's own pad is claimed as a raw joystick (openBrickJoystick) so the
// UI can map by the letters printed on the shell. Keeping it out of the
// controller list stops SDL from opening it a second time, where the same
// presses would arrive under SDL's positional names instead.
SDL_JoystickID gBrickPadInstance = 0;
// SDL hands the first joystick instance id 0, which is also what an unset
// id looks like, so the flag says whether the panel has been claimed.
bool gBrickPadClaimed = false;

struct ControllerCandidate {
  int deviceIndex = -1;
  SDL_JoystickID instanceId = -1;
  std::string guid;
  std::string name;
};

std::string controllerGuidAt(int deviceIndex) {
  char value[33]{};
  SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(deviceIndex), value,
                            sizeof(value));
  return value;
}

std::vector<ControllerCandidate> availableControllers() {
  std::vector<ControllerCandidate> result;
  for (int index = 0; index < SDL_NumJoysticks(); ++index) {
    if (!SDL_IsGameController(index))
      continue;
    if (gBrickPadClaimed &&
        SDL_JoystickGetDeviceInstanceID(index) == gBrickPadInstance)
      continue;
    const char *name = SDL_GameControllerNameForIndex(index);
    result.push_back({index, SDL_JoystickGetDeviceInstanceID(index),
                      controllerGuidAt(index),
                      name != nullptr ? name : "Controller"});
  }
  return result;
}

SDL_GameController *openPreferredController(std::string_view preferredGuid) {
  const auto candidates = availableControllers();
  for (const auto &candidate : candidates) {
    if (!preferredGuid.empty() && candidate.guid == preferredGuid)
      return SDL_GameControllerOpen(candidate.deviceIndex);
  }
  return candidates.empty()
             ? nullptr
             : SDL_GameControllerOpen(candidates.front().deviceIndex);
}

#if defined(MRG_PLATFORM_TRIMUI)
// 15 buttons is A, B, X, Y, L1, R1, Select, Start, Menu, L3, R3, two volume
// keys and two spares; 6 axes is the analog stick pair plus both triggers.
constexpr int kBrickPanelButtons = 15;
constexpr int kBrickPanelAxes = 6;

// The stock firmware reports the panel as a plain gamepad carrying the ids of
// an Xbox 360 pad (vendor 045e, product 028e), so SDL names its buttons by
// where they sit: the one printed A is announced as B. Claiming the pad as a
// raw joystick keeps the letters the adapter maps (see BrickInput.hpp) in
// charge of the UI and of gameplay alike.
//
// The panel is the one device that also exposes the volume keys, which is what
// tells it apart from a real pad plugged into the port.
SDL_Joystick *openBrickJoystick() {
  int fallback = -1;
  for (int index = 0; index < SDL_NumJoysticks(); ++index) {
    SDL_Joystick *joystick = SDL_JoystickOpen(index);
    if (joystick == nullptr)
      continue;
    const char *name = SDL_JoystickName(joystick);
    const int buttons = SDL_JoystickNumButtons(joystick);
    const int axes = SDL_JoystickNumAxes(joystick);
    std::fprintf(stderr, "joystick %d: %s, %d buttons, %d axes\n", index,
                 name != nullptr ? name : "unknown", buttons, axes);
    if (buttons >= kBrickPanelButtons && axes >= kBrickPanelAxes) {
      if (fallback >= 0) {
        SDL_Joystick *spare = SDL_JoystickOpen(fallback);
        if (spare != nullptr)
          SDL_JoystickClose(spare);
      }
      return joystick;
    }
    SDL_JoystickClose(joystick);
    if (fallback < 0 && !SDL_IsGameController(index))
      fallback = index;
  }
  if (fallback < 0)
    return nullptr;
  return SDL_JoystickOpen(fallback);
}
#endif

std::string openedControllerGuid(SDL_GameController *controller) {
  if (controller == nullptr)
    return {};
  char value[33]{};
  SDL_JoystickGetGUIDString(
      SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(controller)), value,
      sizeof(value));
  return value;
}

#if defined(MRG_ENABLE_SMOKE_TESTS)
void captureFrame(SDL_Renderer *renderer, const char *outputPath) {
  int width = 0;
  int height = 0;
  SDL_GetRendererOutputSize(renderer, &width, &height);
  SDL_Surface *capture = SDL_CreateRGBSurfaceWithFormat(
      0, width, height, 32, SDL_PIXELFORMAT_ARGB8888);
  if (capture == nullptr)
    return;
  SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_ARGB8888,
                       capture->pixels, capture->pitch);
  SDL_SaveBMP(capture, outputPath);
  SDL_FreeSurface(capture);
}
#endif

std::string timestampedScreenshotName() {
  const std::time_t now = std::time(nullptr);
  std::tm parts{};
#if defined(_WIN32)
  localtime_s(&parts, &now);
#else
  localtime_r(&now, &parts);
#endif
  char buffer[32]{};
  std::strftime(buffer, sizeof(buffer), "mrg-%Y%m%d-%H%M%S", &parts);
  return buffer;
}

// Saves the current frame as <data>/screenshots/mrg-<stamp>.png and falls back
// to BMP when the build has no zlib. Returns the written path, or an empty
// string with "error" set.
std::string saveFrameToFile(SDL_Renderer *renderer, std::string &error) {
  error.clear();
  int width = 0;
  int height = 0;
  if (renderer == nullptr ||
      SDL_GetRendererOutputSize(renderer, &width, &height) != 0 || width <= 0 ||
      height <= 0) {
    error = renderer == nullptr ? "no renderer" : SDL_GetError();
    return {};
  }
  SDL_Surface *capture = SDL_CreateRGBSurfaceWithFormat(
      0, width, height, 32, SDL_PIXELFORMAT_ARGB8888);
  if (capture == nullptr) {
    error = SDL_GetError();
    return {};
  }
  if (SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_ARGB8888,
                           capture->pixels, capture->pitch) != 0) {
    error = SDL_GetError();
    SDL_FreeSurface(capture);
    return {};
  }

  std::error_code ec;
  const std::filesystem::path directory =
      paths::fromUtf8(config::dataRoot()) / "screenshots";
  std::filesystem::create_directories(directory, ec);
  if (ec) {
    error = ec.message();
    SDL_FreeSurface(capture);
    return {};
  }
  const std::string base = timestampedScreenshotName();

  if (io::pngWritingAvailable()) {
    // SDL hands back ARGB8888, which is BGRA byte order on little-endian.
    std::vector<std::uint8_t> rgba(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) *
        4U);
    const auto *source = static_cast<const std::uint8_t *>(capture->pixels);
    for (int row = 0; row < height; ++row) {
      const std::uint8_t *line =
          source + static_cast<std::size_t>(row) *
                       static_cast<std::size_t>(capture->pitch);
      std::uint8_t *target =
          rgba.data() + static_cast<std::size_t>(row) *
                            static_cast<std::size_t>(width) * 4U;
      for (int column = 0; column < width; ++column) {
        target[0] = line[2];
        target[1] = line[1];
        target[2] = line[0];
        target[3] = 255;
        line += 4;
        target += 4;
      }
    }
    const std::string path = paths::toUtf8(directory / (base + ".png"));
    if (io::writePngRgba(path, width, height, rgba.data(),
                         static_cast<std::size_t>(width) * 4U)) {
      SDL_FreeSurface(capture);
      return path;
    }
    error = "PNG encoding failed";
  }

  const std::string path = paths::toUtf8(directory / (base + ".bmp"));
  const bool saved = SDL_SaveBMP(capture, path.c_str()) == 0;
  if (!saved && error.empty())
    error = SDL_GetError();
  SDL_FreeSurface(capture);
  return saved ? path : std::string();
}

} // namespace

int Application::run(int argc, char **argv) {
  LaunchOptions options = parseLaunchOptions(argc, argv);
  if (!options.error.empty()) {
    std::fprintf(stderr, "%s\n", options.error.c_str());
    return 1;
  }
  // Resolve the ROM before opening a window: a direct launch is a different
  // kind of session, not a menu that happens to start on the game screen.
  const LaunchPlan launchPlan = makeLaunchPlan(options);
  if (!launchPlan.error.empty()) {
    std::fprintf(stderr, "%s\n", launchPlan.error.c_str());
    return 1;
  }
  const bool directGame = launchPlan.directGame();

  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) !=
      0) {
    std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
    return 1;
  }
  if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
    std::fprintf(stderr, "SDL audio unavailable; continuing silently: %s\n",
                 SDL_GetError());
  }

  AppSettings settings;
  loadSettings(settings);
  // A staged ROM copy left by a crash is dropped: a run puts back the one it
  // needs.
  config::clearRomCache();
  if (options.languageOverride >= 0)
    settings.language = options.languageOverride;
  char *basePath = SDL_GetBasePath();
  const std::string executablePath = basePath != nullptr ? basePath : "";
  SDL_free(basePath);
  // A source or installed build keeps the font under assets/; the handheld pak
  // ships it as res/fonts/, and an install tree uses share/. The first folder
  // that actually holds the font wins, so a missing candidate is silent.
  const std::array<std::string, 3> fontCandidates{
      executablePath + "assets/fonts/DroidSansFallbackFull.ttf",
      executablePath + "res/fonts/DroidSansFallbackFull.ttf",
      executablePath + "../share/mrg-player/fonts/DroidSansFallbackFull.ttf"};
  std::string fontPath;
  bool fontReady = false;
  for (const std::string &candidate : fontCandidates) {
    std::error_code fontError;
    if (!std::filesystem::exists(paths::fromUtf8(candidate), fontError) || fontError)
      continue;
    if (ui::initializeTextRenderer(candidate)) {
      fontPath = candidate;
      fontReady = true;
      break;
    }
  }
  if (!fontReady) {
    std::fprintf(
        stderr,
        "Failed to initialize multilingual text renderer from %s: %s\n",
        fontCandidates[0].c_str(), SDL_GetError());
    ui::shutdownTextRenderer();
    SDL_Quit();
    return 1;
  }

  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
  SDL_Window *window = SDL_CreateWindow(
      "MRG Player", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
      ui::kCanvasWidth, ui::kCanvasHeight,
      SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
  if (window == nullptr) {
    std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
    ui::shutdownTextRenderer();
    SDL_Quit();
    return 1;
  }
  if (settings.fullscreen && !options.smokeTest()) {
    SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN_DESKTOP);
  }

  SDL_Renderer *renderer = SDL_CreateRenderer(
      window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
  if (renderer == nullptr)
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
  if (renderer == nullptr) {
    std::fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
    SDL_DestroyWindow(window);
    ui::shutdownTextRenderer();
    SDL_Quit();
    return 1;
  }
  SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

#if defined(MRG_PLATFORM_TRIMUI)
  SDL_Joystick *brickJoystick = openBrickJoystick();
  if (brickJoystick != nullptr) {
    gBrickPadInstance = SDL_JoystickInstanceID(brickJoystick);
    gBrickPadClaimed = true;
    SDL_JoystickEventState(SDL_ENABLE);
    const char *name = SDL_JoystickName(brickJoystick);
    std::fprintf(stderr, "Brick raw joystick: %s, %d buttons, %d axes\n",
                 name != nullptr ? name : "unknown",
                 SDL_JoystickNumButtons(brickJoystick),
                 SDL_JoystickNumAxes(brickJoystick));
  }
  input::BrickInputAdapter brickInput;
  Uint8 brickHat = SDL_HAT_CENTERED;
  const auto pushDpad = [&](const SDL_Event &hat) {
    const Uint8 now = hat.jhat.value;
    const Uint8 changed = static_cast<Uint8>(now ^ brickHat);
    if (changed == 0)
      return;
    struct Direction {
      Uint8 mask;
      SDL_GameControllerButton button;
    };
    constexpr Direction directions[] = {
        {SDL_HAT_UP, SDL_CONTROLLER_BUTTON_DPAD_UP},
        {SDL_HAT_DOWN, SDL_CONTROLLER_BUTTON_DPAD_DOWN},
        {SDL_HAT_LEFT, SDL_CONTROLLER_BUTTON_DPAD_LEFT},
        {SDL_HAT_RIGHT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT}};
    for (const Direction &direction : directions) {
      if ((changed & direction.mask) == 0)
        continue;
      const bool pressed = (now & direction.mask) != 0;
      SDL_Event translated{};
      translated.type =
          pressed ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
      translated.cbutton.which = hat.jhat.which;
      translated.cbutton.button = static_cast<Uint8>(direction.button);
      translated.cbutton.state = pressed ? SDL_PRESSED : SDL_RELEASED;
      SDL_PushEvent(&translated);
    }
    brickHat = now;
  };
#endif
  SDL_GameController *controller =
      openPreferredController(settings.preferredControllerGuid);
  SDL_GameController *controller2 = nullptr;
  auto instanceIdOf = [](SDL_GameController *pad) -> SDL_JoystickID {
    return pad != nullptr
               ? SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad))
               : 0;
  };
  runtime::RuntimeRegistry runtimeRegistry;
  library::GameLibrary gameLibrary;
  runtime::GameSession session(gameLibrary);

  // Port 1 takes the preferred pad; port 2 gets the next free pad so two
  // people can play without touching the settings.
  auto openSecondController = [&] {
    if (controller2 != nullptr)
      return;
    const SDL_JoystickID firstId = instanceIdOf(controller);
    const auto candidates = availableControllers();
    int chosen = -1;
    for (const auto &candidate : candidates) {
      if (candidate.instanceId == firstId)
        continue;
      if (!settings.preferredControllerGuid2.empty() &&
          candidate.guid == settings.preferredControllerGuid2) {
        chosen = candidate.deviceIndex;
        break;
      }
      if (chosen < 0)
        chosen = candidate.deviceIndex;
    }
    if (chosen < 0)
      return;
    controller2 = SDL_GameControllerOpen(chosen);
    if (controller2 != nullptr)
      settings.preferredControllerGuid2 = openedControllerGuid(controller2);
  };
  auto syncPlayerControllers = [&] {
    if (!session.runtime())
      return;
#if defined(MRG_PLATFORM_TRIMUI)
    if (brickJoystick != nullptr) {
      session.runtime()->setPlayerController(
          0, SDL_JoystickInstanceID(brickJoystick));
      session.runtime()->setPlayerController(1, instanceIdOf(controller));
      return;
    }
#endif
    session.runtime()->setPlayerController(0, instanceIdOf(controller));
    session.runtime()->setPlayerController(1, instanceIdOf(controller2));
  };
  openSecondController();
  if (!gameLibrary.initialize()) {
    std::fprintf(stderr, "Game library unavailable: %s\n",
                 std::string(gameLibrary.error()).c_str());
  }
  // The handheld build has no file dialog, so the games that ship beside the
  // launcher and the ones already on the card are imported on first start. A
  // library that already holds games is never rescanned on boot: a full card
  // would otherwise delay every launch. slotCount() pads the Home grid with
  // placeholders, so only entries() tells an empty library apart from a used one.
  // A direct launch never shows the shelf, so it does not pay for the scan.
  if (!options.smokeTest() && !directGame && gameLibrary.entries().empty()) {
    const library::RomScanSummary scanned =
        library::importGames(config::romSearchDirectories(), gameLibrary);
    if (scanned.imported > 0)
      std::fprintf(stderr, "Imported %d game(s) from the ROM folders\n",
                   scanned.imported);
  }
  // Box art is one file on the card, Imgs/<system>/<title>.png, which is where
  // the stock launcher looks too. cover-names.json holds the lookup names the
  // player can edit.
  ui::CoverCache coverCache;
  // The shelf is the only cover consumer, and a direct launch starts in the
  // game; an empty cache keeps cover-name and network work off that path.
  if (!directGame)
    coverCache.initialize(config::coverNamesPath(), config::coverDirectories());
  bool running = true;
  bool startupRomFailed = false;
  Screen screen = options.smokeSettings ? Screen::Settings : Screen::Home;
  int selectedGame = settings.rememberSelection ? settings.selectedGame : 0;
  // The cover wall behind the "more" tile: the order is a page of its own, so
  // the cursor is an index into it rather than into the shelf.
  std::vector<std::size_t> moreOrder;
  int moreCursor = 0;
  // The drawer opens over either the shelf or the wall; closing it has to go
  // back to the one it came from.
  Screen managementOrigin = Screen::Home;
  // Where the running game was started from: leaving it returns there.
  Screen gameOrigin = Screen::Home;
  ui::HomeFocus homeFocus = ui::HomeFocus::Cards;
  int homePill = 0;
  float homeRow = 0.0f;
  bool homeRowSettled = false;
  // The wall slides by whole rows, in the same units as the shelf's offset.
  float moreRow = 0.0f;
  bool moreRowSettled = false;
  // Which half of the settings screen the direction keys drive: the category
  // rail or the page next to it. Entering the screen always starts on the rail.
  ui::SettingsPage settingsPage;
  // The focus ring fades in when the keys land on a different control; the key
  // below changes whenever that happens, so holding a direction does not
  // restart the fade and changing a value never replays it.
  std::string focusKey;
  float focusOpacity = 1.0f;
  Uint64 focusSince = 0;
  // The remembered number is a position on the shelf, and the shelf may run
  // one past the games: the eleventh slot is the MORE GAMES tile. Empty
  // positions draw no footer of their own, so landing there is harmless; what
  // is worth clamping is falling past the tile when the library shrank.
  const int shelfCount = ui::homeSlotCount(gameLibrary);
  selectedGame = std::clamp(selectedGame, 0, shelfCount - 1);
  using SettingsNav = ui::SettingsNav;
  input::SettingsRepeat settingsRepeat;
  input::SettingsRepeat menuStickRepeat;
  bool rewindHeld = false;
#if defined(MRG_ENABLE_SMOKE_TESTS)
  const Uint64 smokeSettingsStart = SDL_GetTicks64();
  bool smokeSettingsGeneral = false;
  bool smokeSettingsDisplay = false;
  bool smokeSettingsAudio = false;
  bool smokeSettingsController = false;
  bool smokeSettingsLibrary = false;
  bool smokeHomePills = false;
  bool smokeHomeMore = false;
  bool smokeHomeMoreCaptured = false;
  bool smokeHomeQuit = false;
  bool smokeHomeDone = false;
  bool smokeSettingsCores = false;
  bool smokeSettingsTheme = false;
  bool smokeSettingsAbout = false;
#endif
  std::vector<ui::CoreRow> coreRows;
  runtime::libretro::CoreManager coreManager;
  struct BindingCapture {
    config::InputAction action;
    std::size_t player;
  };
  std::optional<BindingCapture> bindingCapture;
  // Closing the launcher asks first, the way a console does; 0 keeps the
  // cancel button focused so a stray key never ends the session.
  bool quitConfirm = false;
  ui::ConfirmDialog quitDialog;
  ui::ActionList managementList;
  ui::ConfirmDialog managementConfirm;
  ui::ManagementDialog managementDialog = ui::ManagementDialog::Menu;
  bool saveDataPresent = false;
  ui::ActionList pauseList;
#if defined(MRG_ENABLE_SMOKE_TESTS)
  bool smokePauseCard = false;
  int smokeRomFrames = 0;
  bool smokeRomCaptured = false;
  bool smokePauseVideo = false;
  bool smokePauseCoreOptions = false;
  bool smokePauseControls = false;
#endif
  int stateSlot = 0;
  // The display panel takes over the pause card; its values are previewed on
  // the running game and only written to the library when it is enabled.
  bool pauseVideoPanel = false;
  int pauseVideoRow = 0;
  ui::PauseVideoState pauseVideo;
  // The core-options panel lists whatever the running core declared; values
  // are stored per core so every game on that core keeps them.
  bool pauseCoreOptionsPanel = false;
  bool pauseControlHelp = false;
  int controlHelpPage = 0;
  Uint64 gameEntryHintSince = 0;
  bool gameEntryHintVisible = false;
  int pauseCoreOptionCursor = 0;
  int pauseCoreOptionScroll = 0;
  std::string pauseFeedback;
  Uint64 pauseFeedbackUntil = 0;
  // Short banner over the picture when the mute hotkey changes the setting.
  std::string bannerMessage;
  Uint64 bannerUntil = 0;
  bool screenshotRequested = false;
  // Thumbnails and timestamps for the pause menu, refreshed when a snapshot is
  // written or the pause menu opens.
  std::array<ui::StateSlotView, ui::kStateSlotCount> stateSlots{};
  auto clearStateSlots = [&] {
    for (auto &slot : stateSlots) {
      if (slot.thumbnail != nullptr) {
        SDL_DestroyTexture(slot.thumbnail);
        slot.thumbnail = nullptr;
      }
      slot = ui::StateSlotView{};
    }
  };
  auto refreshStateSlots = [&] {
    clearStateSlots();
    for (int slot = 0; slot < ui::kStateSlotCount; ++slot) {
      const runtime::StateInfo info =
          session.runtime() ? session.runtime()->stateInfo(slot)
                            : runtime::StateInfo{};
      stateSlots[static_cast<std::size_t>(slot)].present = info.present;
      stateSlots[static_cast<std::size_t>(slot)].savedAt = info.savedAt;
      stateSlots[static_cast<std::size_t>(slot)].playTime = info.playTime;
      if (info.thumbnailPath.empty())
        continue;
      SDL_Surface *surface = io::loadSurfaceBmp(info.thumbnailPath);
      if (surface == nullptr)
        continue;
      stateSlots[static_cast<std::size_t>(slot)].thumbnail =
          SDL_CreateTextureFromSurface(renderer, surface);
      SDL_FreeSurface(surface);
    }
  };
  Uint64 toastUntil = 0;
  std::string toastMessage;
  Uint64 lastAxisMove = 0;
  // A stick that is held still stops sending axis events, so the menus step it
  // again from the frame loop; these carry the held direction and its next step.
  Uint64 nextHeldMove = 0;
  int heldMoveDirection = 0;
#if defined(MRG_PLATFORM_TRIMUI)
  // The panel is the only input the handheld ships with, so the first screen
  // has to advertise its buttons before the player has touched anything.
  config::InputDeviceKind lastInputDevice =
      config::InputDeviceKind::Controller;
#else
  config::InputDeviceKind lastInputDevice =
      config::InputDeviceKind::KeyboardMouse;
#endif

  auto controllerLabel = [&](SDL_GameController *pad) -> std::string {
    if (pad == nullptr)
      return {};
    const char *rawName = SDL_GameControllerName(pad);
    std::string name = rawName != nullptr ? rawName : "Controller";
    const auto candidates = availableControllers();
    if (candidates.size() <= 1)
      return name;
    const SDL_JoystickID instance = instanceIdOf(pad);
    for (std::size_t index = 0; index < candidates.size(); ++index) {
      if (candidates[index].instanceId == instance)
        return name + " (" + std::to_string(index + 1) + "/" +
               std::to_string(candidates.size()) + ")";
    }
    return name;
  };
  auto activeControllerName = [&]() -> std::string {
#if defined(MRG_PLATFORM_TRIMUI)
    if (brickJoystick != nullptr) {
      // The firmware gives the panel the ids of an Xbox 360 pad, so SDL names
      // it that way; the shell says TRIMUI Player1, and so does this line.
      std::string combined = "P1 TRIMUI Player1";
      const std::string second = controllerLabel(controller);
      if (!second.empty())
        combined += "   P2 " + second;
      return combined;
    }
#endif
    if (controller == nullptr && controller2 == nullptr)
      return {};
    const std::string first = controllerLabel(controller);
    const std::string second = controllerLabel(controller2);
    std::string combined = "P1 " + (first.empty() ? std::string("--") : first);
    if (!second.empty())
      combined += "   P2 " + second;
    return combined;
  };
  auto resolvedControllerStyle = [&] {
#if defined(MRG_PLATFORM_TRIMUI)
    if (brickJoystick != nullptr &&
        settings.controllerStyle == config::ControllerStyle::Auto)
      return config::ControllerStyle::Generic;
#endif
    const SDL_GameControllerType detected =
        controller != nullptr ? SDL_GameControllerGetType(controller)
                              : SDL_CONTROLLER_TYPE_UNKNOWN;
    return config::resolveControllerStyle(settings.controllerStyle, detected);
  };
  auto currentPromptDevice = [&] {
    bool controllerConnected = controller != nullptr;
#if defined(MRG_PLATFORM_TRIMUI)
    controllerConnected = controllerConnected || brickJoystick != nullptr;
    // "Auto" means the panel on a handheld: there is no desk keyboard to
    // switch to, so a host keyboard under an emulator cannot take over the
    // labels either. Picking Keyboard & Mouse by hand still wins.
    if (settings.promptDevice == config::PromptDeviceMode::Auto)
      return config::InputDeviceKind::Controller;
#endif
    return config::resolvePromptDevice(
        settings.promptDevice, lastInputDevice, controllerConnected);
  };
  auto currentPrompts = [&] {
    // The bindings come along because the shelf's options drawer names the key
    // bound to the pad's X button rather than a menu key of its own.
    return config::inputPrompts(currentPromptDevice(), resolvedControllerStyle(),
                                &settings.input);
  };
  // The settings page drops the shortcuts a key owns once the prompts come
  // from a pad: rewind and the binding reset answer to keys a pad never sends.
  auto keyboardPrompts = [&] {
    return currentPrompts().source.fromKeyboard();
  };
  auto syncSettingsLayout = [&] {
    settingsPage.setKeyboardPrompts(keyboardPrompts());
  };
  auto currentSetting = [&] {
    syncSettingsLayout();
    return settingsPage.setting();
  };
  auto beginBindingCapture = [&](config::InputAction action) {
    bindingCapture = BindingCapture{
        action, static_cast<std::size_t>(
                    std::clamp(settings.bindingsPlayer, 0, 1))};
  };
  // Cycling assigns the pad for the port currently being edited, skipping the
  // pad that already belongs to the other player.
  auto cycleController = [&](int direction) {
    const int player = std::clamp(settings.bindingsPlayer, 0, 1);
    SDL_GameController *&slot = player == 0 ? controller : controller2;
    const SDL_JoystickID otherId =
        instanceIdOf(player == 0 ? controller2 : controller);
    std::vector<ControllerCandidate> usable;
    for (const auto &candidate : availableControllers())
      if (candidate.instanceId != otherId)
        usable.push_back(candidate);
    if (usable.empty())
      return;
    const SDL_JoystickID currentInstance = instanceIdOf(slot);
    int currentIndex = -1;
    for (std::size_t index = 0; index < usable.size(); ++index)
      if (usable[index].instanceId == currentInstance)
        currentIndex = static_cast<int>(index);
    const int count = static_cast<int>(usable.size());
    const int nextIndex =
        currentIndex < 0 ? (direction > 0 ? 0 : count - 1)
                         : ((currentIndex + direction) % count + count) % count;
    if (session.runtime())
      session.runtime()->releaseInput();
    if (slot != nullptr)
      SDL_GameControllerClose(slot);
    slot = SDL_GameControllerOpen(
        usable[static_cast<std::size_t>(nextIndex)].deviceIndex);
    if (slot != nullptr) {
      (player == 0 ? settings.preferredControllerGuid
                   : settings.preferredControllerGuid2) =
          openedControllerGuid(slot);
    }
    syncPlayerControllers();
  };

#if defined(MRG_PLATFORM_TRIMUI)
  // The case lighting follows the accent colour, but only while we hold it:
  // the stock launcher's settings are read back on the way out.
  platform::BrickLeds caseLeds;
  bool caseLit = false;
  caseLeds.capture();
  auto syncCaseLighting = [&] {
    if (!settings.ledLighting) {
      if (caseLit) {
        caseLeds.restore();
        caseLit = false;
      }
      return;
    }
    const SDL_Color accent = ui::accentColor(settings.accent);
    caseLeds.apply((static_cast<std::uint32_t>(accent.r) << 16) |
                   (static_cast<std::uint32_t>(accent.g) << 8) |
                   static_cast<std::uint32_t>(accent.b));
    caseLit = true;
  };
  syncCaseLighting();
#endif

  auto applySetting = [&](int direction) {
    const ui::SettingId id = currentSetting();
    if (id == ui::SettingId::ActiveController)
      cycleController(direction);
    else if (!ui::changeSetting(settings, id, direction))
      return;
    syncSettingsLayout();
    if (id == ui::SettingId::Fullscreen) {
      SDL_SetWindowFullscreen(
          window, settings.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    }
    session.applySettings(settings);
    saveSettings(settings);
#if defined(MRG_PLATFORM_TRIMUI)
    syncCaseLighting();
#endif
  };
  auto currentLanguage = [&] {
    return i18n::languageFromSetting(settings.language);
  };
  auto currentControlHelp = [&] {
    auto device = currentPromptDevice() == config::InputDeviceKind::KeyboardMouse
                      ? ui::ControlHelpDevice::Keyboard
                      : ui::ControlHelpDevice::Controller;
#if defined(MRG_PLATFORM_TRIMUI)
    if (brickJoystick != nullptr && device == ui::ControlHelpDevice::Controller)
      device = ui::ControlHelpDevice::Brick;
#endif
    return ui::gameControlHelp(session.key().platform, settings.input, device,
                               resolvedControllerStyle(), currentLanguage());
  };
  auto showToast = [&](i18n::TextId id, Uint64 duration = 2800) {
    toastMessage = i18n::tr(id, currentLanguage());
    toastUntil = SDL_GetTicks64() + duration;
  };
  // The installer page reads the disk, so it is refreshed when it is opened, when
  // an install finishes, and on demand.
  auto refreshCoreRows = [&] {
    coreRows.clear();
    for (int row = 0; row < ui::settingRowCount(5, true); ++row) {
      const auto target = ui::settingCore(ui::settingAt(5, row, true));
      if (!target)
        continue;
      const game::GamePlatform platform = *target;
      ui::CoreRow entry;
      entry.target = platform;
      entry.platform = std::string(game::platformDescriptor(platform).displayName);
      const auto status = coreManager.inspect(platform);
      entry.core = status.libraryName;
      entry.installed = status.installed;
      if (status.bytes > 0)
        entry.size = formatCoreSize(status.bytes);
      const bool downloading = status.installing;
      entry.status = i18n::tr(
          downloading ? i18n::TextId::CoreDownloading
                      : (entry.installed ? i18n::TextId::CoreInstalled
                                         : i18n::TextId::CoreNotInstalled),
          currentLanguage());
      coreRows.push_back(entry);
    }
  };
  auto startCoreInstall = [&](game::GamePlatform platform) {
    if (coreManager.busy())
      return;
    const auto outcome = coreManager.startInstall(platform);
    if (!outcome.ok) {
      std::fprintf(stderr, "core install: %s\n", outcome.message.c_str());
      showToast(i18n::TextId::CoreInstallFailedBanner);
      return;
    }
    refreshCoreRows();
  };
  // Opening the settings screen always re-reads the installed cores, so the
  // page is populated whether it was reached by key, pad, or mouse.
  auto openSettings = [&] {
    settingsRepeat.reset();
    refreshCoreRows();
    settingsPage.open();
    screen = Screen::Settings;
  };
  auto finishSession = [&] {
    if (const auto finished = session.finish()) {
      if (!finished->error.empty())
        std::fprintf(stderr, "Metadata update failed: %s\n",
                     finished->error.c_str());
      const int refreshed = gameLibrary.indexOf(finished->key);
      if (refreshed >= 0)
        selectedGame = refreshed;
    }
  };
  auto startGame = [&](const library::GameEntry &gameEntry) {
    if (gameEntry.filePath.empty()) {
      showToast(i18n::TextId::ChooseRom);
      return false;
    }
    const auto result = session.start(gameEntry, renderer, settings);
    if (!result.ok) {
      std::fprintf(stderr, "%s\n", result.error.c_str());
      toastMessage = result.error;
      toastUntil = SDL_GetTicks64() + 3500;
      return false;
    }
    syncPlayerControllers();
    gameEntryHintSince = SDL_GetTicks64();
    gameEntryHintVisible = true;
    gameOrigin = screen == Screen::More       ? Screen::More
                 : screen == Screen::Management ? managementOrigin
                                                : Screen::Home;
    screen = Screen::Game;
    SDL_SetWindowTitle(
        window, (std::string("MRG Player - ") + gameEntry.title).c_str());
    std::fprintf(stdout, "Loaded %s with %s\n", gameEntry.filePath.c_str(),
                 std::string(session.runtime()->name()).c_str());
    return true;
  };
  // The shelf ends on a tile, not on a game: confirming there opens the cover
  // wall instead of starting a ROM. The wall has its own title order, so its
  // cursor remains an index into the order from which the page was built.
  auto enterMoreGames = [&] {
    moreOrder = ui::alphabeticalOrder(gameLibrary);
    moreCursor = 0;
    screen = Screen::More;
  };
  auto startSelected = [&] {
    const int moreSlot = ui::homeMoreSlot(gameLibrary);
    if (moreSlot >= 0 && selectedGame == moreSlot) {
      enterMoreGames();
      return true;
    }
    if (selectedGame < 0 ||
        selectedGame >= static_cast<int>(gameLibrary.entries().size())) {
      showToast(i18n::TextId::ChooseRom);
      return false;
    }
    return startGame(
        gameLibrary.entries()[static_cast<std::size_t>(selectedGame)]);
  };
  auto startMoreSelected = [&] {
    if (moreCursor < 0 ||
        moreCursor >= static_cast<int>(moreOrder.size()))
      return false;
    return startGame(
        gameLibrary.entries()[moreOrder[static_cast<std::size_t>(moreCursor)]]);
  };
  auto moveMoreCursor = [&](int columns, int rows) {
    const int count = static_cast<int>(moreOrder.size());
    if (count == 0)
      return;
    int next = moreCursor;
    if (columns != 0)
      next = std::clamp(next + columns, 0, count - 1);
    if (rows != 0)
      next = std::clamp(next + rows * ui::moreGrid().columns, 0, count - 1);
    moreCursor = next;
  };
  auto importGame = [&](const std::string &path, bool startAfterImport) {
    const auto result = gameLibrary.importGame(path);
    if (result.status == library::ImportStatus::Failed) {
      std::fprintf(stderr, "Game import failed: %s\n",
                   result.error.c_str());
      showToast(i18n::TextId::ImportFailed);
      return false;
    }
    const int importedIndex = result.key ? gameLibrary.indexOf(*result.key) : -1;
    if (importedIndex >= 0)
      selectedGame = importedIndex;
    showToast(result.status == library::ImportStatus::Imported
                  ? i18n::TextId::ImportSuccess
                  : i18n::TextId::AlreadyImported);
    if (startAfterImport && importedIndex >= 0 &&
        selectedGame < static_cast<int>(gameLibrary.entries().size()))
      return startGame(
          gameLibrary.entries()[static_cast<std::size_t>(selectedGame)]);
    return true;
  };
  // The ROM folders are the import source on a device without a file dialog,
  // and they are what the settings page rescans. One implementation, so the
  // pill and the settings row cannot report different things.
  auto scanRomFolders = [&] {
    const std::vector<std::string> directories = config::romSearchDirectories();
    if (directories.empty()) {
      showToast(i18n::TextId::PickerUnavailable, 4000);
      return;
    }
    const library::RomScanSummary scanned =
        library::importGames(directories, gameLibrary);
    if (scanned.imported > 0) {
      if (scanned.lastImported) {
        const int index = gameLibrary.indexOf(*scanned.lastImported);
        if (index >= 0)
          selectedGame = index;
      }
      showToast(i18n::TextId::RomFolderImported, 3000);
    } else if (scanned.failed > 0 && scanned.failed == scanned.found) {
      showToast(i18n::TextId::ImportFailed);
    } else if (scanned.found > 0) {
      showToast(i18n::TextId::RomFolderAlreadyImported, 3000);
    } else {
      showToast(i18n::TextId::RomFolderEmpty, 4000);
    }
  };
  auto chooseAndImportGame = [&] {
    std::string pickerError;
    const std::optional<std::string> path = platform::pickGameFile(pickerError);
    if (path.has_value()) {
      (void)importGame(*path, false);
      return;
    }
    if (pickerError.empty())
      return; // The player closed the dialog without choosing a file.
    std::fprintf(stderr, "%s\n", pickerError.c_str());
    // A device without a file dialog has no way to drag a file in, so the ROM
    // folders take over the import action instead of pointing at a drag.
    scanRomFolders();
  };
  // Rebuild the wall's recent order and keep the cursor on one game: the
  // order changes when a game is played, favourited or removed.
  auto keepMoreCursor = [&](const game::GameKey &key) {
    moreOrder = ui::alphabeticalOrder(gameLibrary);
    moreCursor = 0;
    for (std::size_t i = 0; i < moreOrder.size(); ++i) {
      if (gameLibrary.entries()[moreOrder[i]].key() == key) {
        moreCursor = static_cast<int>(i);
        break;
      }
    }
    if (moreCursor >= static_cast<int>(moreOrder.size()))
      moreCursor = static_cast<int>(moreOrder.size()) - 1;
    moreCursor = std::max(0, moreCursor);
  };
  auto leaveGame = [&] {
    const game::GameKey finishedKey = session.key();
    finishSession();
    rewindHeld = false;
    clearStateSlots();
    if (launchPlan.quitsAfterGame()) {
      // Started from the desktop's game list: leaving the game goes back to the
      // desktop instead of dropping the player into a library they never saw.
      running = false;
      return;
    }
    if (gameOrigin == Screen::More) {
      keepMoreCursor(finishedKey);
      screen = Screen::More;
    } else {
      screen = Screen::Home;
    }
    SDL_SetWindowTitle(window, "MRG Player");
  };
  auto resumeGame = [&] {
    if (!session.runtime())
      return;
    session.setPaused(false);
    pauseFeedback.clear();
    screen = Screen::Game;
  };
  auto enterPause = [&] {
    if (!session.runtime())
      return;
    session.setPaused(true);
    rewindHeld = false;
#if defined(MRG_PLATFORM_TRIMUI)
    brickInput.reset();
#endif
    gameEntryHintVisible = false;
    pauseControlHelp = false;
    controlHelpPage = 0;
    pauseList = ui::pauseActions(launchPlan.quitsAfterGame(), currentLanguage());
    pauseVideoPanel = false;
    pauseVideoRow = 0;
    pauseCoreOptionsPanel = false;
    pauseCoreOptionCursor = 0;
    pauseCoreOptionScroll = 0;
    pauseFeedback.clear();
    refreshStateSlots();
    screen = Screen::Pause;
  };
  auto showPauseFeedback = [&](i18n::TextId id) {
    pauseFeedback = i18n::tr(id, currentLanguage());
    pauseFeedbackUntil = SDL_GetTicks64() + 2600;
  };
  auto showBanner = [&](const std::string &message, Uint64 duration = 1600) {
    bannerMessage = message;
    bannerUntil = SDL_GetTicks64() + duration;
  };
  // B is the way off the shelf. Every platform asks first: B is easy to hit
  // by mistake, and a handheld has no window to reopen once the pak is gone.
  auto requestExit = [&] {
    quitConfirm = true;
    quitDialog.reset();
  };
  // The About page has nothing to edit, so its confirm key asks GitHub instead:
  // check, then download, then hand the swap to a script that outlives us.
  util::Updater updater;
  util::UpdateStatus updateStatus;
  auto currentPakDirectory = [&] {
    std::string directory = config::executableDirectory();
    while (!directory.empty() &&
           (directory.back() == '/' || directory.back() == '\\'))
      directory.pop_back();
    return directory;
  };
  // A refusal has to say which guard refused: busy, an empty directory, or a
  // version the check never stored. Without this the banner only said "did not
  // start", which is true of every one of them.
  auto updateDiagnostics = [&] {
    const std::string bundled = config::certificateBundlePath();
    return std::string("busy=") + (updater.busy() ? "1" : "0") +
           " pak=" + std::to_string(currentPakDirectory().size()) +
           " work=" +
           std::to_string(config::dataSubdirectory("update", "").size()) +
           " ca=" + std::to_string(bundled.size()) +
           " phase=" + std::to_string(static_cast<int>(updateStatus.phase));
  };
  auto triggerUpdate = [&] {
    // A press while a phase is already running used to fall through to the
    // guard and report "did not start", which is what a press during a
    // download looked like. Say what is actually happening instead.
    if (updater.busy()) {
      showBanner("Still working...", 2000);
      return;
    }
    util::Updater::Paths paths;
    paths.pakDirectory = currentPakDirectory();
    paths.workDirectory = config::dataSubdirectory("update", "");
    const std::string bundle = config::certificateBundlePath();
    const bool insecure = bundle.empty();
    switch (updateStatus.phase) {
    case util::UpdatePhase::Available:
      if (!updater.startInstall(bundle, insecure))
        showBanner(updateDiagnostics(), 5000);
      else
        updateStatus.phase = util::UpdatePhase::Downloading;
      break;
    case util::UpdatePhase::Staged: {
      std::string script;
      std::string scriptError;
      if (!updater.writeApplyScript(script, scriptError)) {
        showBanner(scriptError, 3000);
        break;
      }
      const std::string command = "sh " + script + " >/dev/null 2>&1 &";
      if (std::system(command.c_str()) != 0) {
        showBanner("Cannot start the update", 3000);
        break;
      }
      requestExit();
      break;
    }
    default:
      if (updater.startCheck(MRG_VERSION, paths, bundle, insecure))
        showBanner("Checking for updates...", 3000);
      else
        showBanner(updateDiagnostics(), 5000);
      break;
    }
  };
  // What the About page shows on its one row. Empty until something has run, so
  // the row keeps reporting the version the way it always has.
  auto aboutUpdateValue = [&] {
    switch (updateStatus.phase) {
    case util::UpdatePhase::Checking:
      return std::string("Checking...");
    case util::UpdatePhase::UpToDate:
      return std::string("Up to date");
    case util::UpdatePhase::Available:
      return updateStatus.version + " available";
    case util::UpdatePhase::Downloading:
      return std::string("Downloading...");
    case util::UpdatePhase::Staged:
      return std::string("Restart to install");
    case util::UpdatePhase::Failed:
      return std::string("Check failed");
    default:
      return std::string();
    }
  };
  auto updateBannerText = [&](const util::UpdateStatus &status) {
    switch (status.phase) {
    case util::UpdatePhase::UpToDate:
      return std::string("Already up to date");
    case util::UpdatePhase::Available:
      return status.version + " is available";
    case util::UpdatePhase::Staged:
      return std::string("Ready to install; confirm again to apply");
    case util::UpdatePhase::Failed:
      return status.message.empty() ? std::string("Update check failed")
                                    : status.message;
    default:
      return std::string();
    }
  };
  // Choosing a platform never downloads anything. The confirm key installs a
  // missing core and shows the details of an installed one, so a stray press on
  // the page cannot cost a multi-megabyte download it already has.
  auto activateCore = [&](game::GamePlatform platform) {
    const auto found = std::find_if(coreRows.begin(), coreRows.end(),
        [&](const ui::CoreRow &entry) { return entry.target == platform; });
    if (coreManager.busy() || found == coreRows.end())
      return;
    const ui::CoreRow &entry = *found;
    if (!entry.installed) {
      startCoreInstall(platform);
      return;
    }
    std::string details = entry.platform + "  " + entry.core;
    if (!entry.size.empty())
      details += "  " + entry.size;
    showBanner(details, 3200);
  };
  // What enter does on the focused row -- or on the footer's action button,
  // which names exactly this. One implementation, so the two cannot drift.
  auto activateSettingsRow = [&] {
    const ui::SettingId id = currentSetting();
    if (id == ui::SettingId::RefreshCores) {
      refreshCoreRows();
    } else if (const auto platform = ui::settingCore(id)) {
      activateCore(*platform);
    } else if (id == ui::SettingId::ScanRoms) {
      // The scan reports through the shelf's toast.
      scanRomFolders();
      screen = Screen::Home;
      homeFocus = ui::HomeFocus::Cards;
    } else if (const auto action = ui::settingBinding(id)) {
      beginBindingCapture(*action);
    } else if (id == ui::SettingId::CheckForUpdates) {
      triggerUpdate();
    } else {
      applySetting(1);
    }
  };
  auto settingsFooter = [&] {
    return ui::settingsFooterHints(
        settingsPage.category(), settingsPage.row(), coreRows,
        settingsPage.refreshFocused(), currentLanguage(), currentPrompts());
  };
  auto performSettingsIntent = [&](ui::SettingsIntent intent) {
    switch (intent) {
    case ui::SettingsIntent::Activate: activateSettingsRow(); break;
    case ui::SettingsIntent::Leave: screen = Screen::Home; break;
    case ui::SettingsIntent::RefreshCores: refreshCoreRows(); break;
    case ui::SettingsIntent::None: break;
    }
  };
  auto settingsNavigate = [&](SettingsNav nav) {
    if (nav == SettingsNav::Confirm || nav == SettingsNav::Cancel)
      settingsRepeat.reset();
    if (nav == SettingsNav::Cancel)
      bindingCapture.reset();
    syncSettingsLayout();
    performSettingsIntent(settingsPage.navigate(nav));
  };
  auto applySettingsDirection = [&](input::SettingsDirection direction) {
    using Direction = input::SettingsDirection;
    switch (direction) {
    case Direction::Up: settingsNavigate(SettingsNav::Up); break;
    case Direction::Down: settingsNavigate(SettingsNav::Down); break;
    case Direction::Left: settingsNavigate(SettingsNav::Left); break;
    case Direction::Right: settingsNavigate(SettingsNav::Right); break;
    case Direction::Decrease: applySetting(-1); break;
    case Direction::Increase: applySetting(1); break;
    }
  };
  // The frame is grabbed after the scene is drawn and before it is presented,
  // so the file always matches what the player is looking at.
#if defined(MRG_PLATFORM_TRIMUI)
  // F1 and F2 reach us as stick clicks, and the panel has no sticks, so the
  // two function keys save and reload the running game from the current slot.
  auto quickState = [&](bool save) {
    if (!session.runtime())
      return;
    std::string stateError;
    const runtime::StateStatus status =
        save ? session.runtime()->saveState(stateSlot, stateError)
             : session.runtime()->loadState(stateSlot, stateError);
    if (status == runtime::StateStatus::Saved) {
      refreshStateSlots();
      showBanner(i18n::tr(i18n::TextId::StateSaved, currentLanguage()));
    } else if (status == runtime::StateStatus::Loaded) {
      showBanner(i18n::tr(i18n::TextId::StateLoaded, currentLanguage()));
    } else if (status == runtime::StateStatus::Missing) {
      showBanner(i18n::tr(i18n::TextId::StateMissing, currentLanguage()));
    } else {
      if (!stateError.empty())
        std::fprintf(stderr, "Save-state operation failed: %s\n",
                     stateError.c_str());
      showBanner(i18n::tr(i18n::TextId::StateFailed, currentLanguage()));
    }
  };
#endif
  auto saveScreenshot = [&]() -> std::string {
    std::string error;
    const std::string path = saveFrameToFile(renderer, error);
    if (path.empty()) {
      showBanner(i18n::tr(i18n::TextId::ScreenshotFailed, currentLanguage()));
      if (!error.empty())
        std::fprintf(stderr, "screenshot failed: %s\n", error.c_str());
      return {};
    }
    showBanner(i18n::tr(i18n::TextId::ScreenshotSaved, currentLanguage()));
    std::printf("screenshot: %s\n", path.c_str());
    return path;
  };
#if defined(MRG_PLATFORM_TRIMUI)
  auto adjustVolume = [&](int direction) {
    settings.volume = std::clamp(settings.volume + direction * 10, 0, 100);
    if (session.runtime())
      session.runtime()->setVolume(settings.volume);
    saveSettings(settings);
    showBanner(std::string(i18n::tr(i18n::TextId::MasterVolume,
                                    currentLanguage())) +
               ": " + std::to_string(settings.volume) + "%");
  };
#endif
  auto toggleMute = [&] {
    settings.audioMuted = !settings.audioMuted;
    saveSettings(settings);
    if (session.runtime())
      session.runtime()->setMuted(settings.audioMuted);
    showBanner(
        std::string(i18n::tr(i18n::TextId::Mute, currentLanguage())) + ": " +
        i18n::tr(settings.audioMuted ? i18n::TextId::On : i18n::TextId::Off,
                 currentLanguage()));
  };
  auto pauseVideoOptions = [&] {
    runtime::VideoOptions video;
    video.aspect =
        static_cast<runtime::AspectMode>(std::clamp(pauseVideo.aspect, 0, 2));
    video.integerScale = pauseVideo.integerScale;
    video.overscan = std::clamp(pauseVideo.overscan, 0, runtime::kMaxOverscan);
    return video;
  };
  auto openPauseVideoPanel = [&] {
    pauseVideoPanel = true;
    pauseVideoRow = 0;
    pauseVideo.aspect = static_cast<int>(session.video().aspect);
    pauseVideo.integerScale = session.video().integerScale;
    pauseVideo.overscan = session.video().overscan;
    runtime::VideoOptions probe;
    pauseVideo.overrideEnabled =
        !session.key().id.empty() &&
        gameLibrary.videoOverride(session.key(), probe);
  };
  // Edits preview on the running picture; leaving the panel without an
  // override restores whatever the game used before.
  auto closePauseVideoPanel = [&] {
    pauseVideoPanel = false;
    if (!pauseVideo.overrideEnabled) {
      session.applySettings(settings);
    }
  };
  auto commitPauseVideo = [&] {
    if (session.key().id.empty() || !pauseVideo.overrideEnabled)
      return;
    if (!gameLibrary.setVideoOverride(session.key(), pauseVideoOptions())) {
      std::fprintf(stderr, "Display override failed: %s\n",
                   std::string(gameLibrary.error()).c_str());
    }
  };
  auto togglePauseVideoOverride = [&] {
    if (pauseVideo.overrideEnabled) {
      pauseVideo.overrideEnabled = false;
      if (!session.key().id.empty())
        (void)gameLibrary.clearVideoOverride(session.key());
      session.applySettings(settings);
      pauseVideo.aspect = static_cast<int>(session.video().aspect);
      pauseVideo.integerScale = session.video().integerScale;
      pauseVideo.overscan = session.video().overscan;
      return;
    }
    pauseVideo.overrideEnabled = true;
    commitPauseVideo();
    session.previewVideo(pauseVideoOptions());
  };
  auto adjustPauseVideo = [&](int row, int direction) {
    if (row == 0) {
      pauseVideo.aspect = (pauseVideo.aspect + direction + 3) % 3;
    } else if (row == 1) {
      pauseVideo.integerScale = !pauseVideo.integerScale;
    } else if (row == 2) {
      pauseVideo.overscan = std::clamp(pauseVideo.overscan + direction * 4, 0,
                                       runtime::kMaxOverscan);
    } else {
      togglePauseVideoOverride();
      return;
    }
    session.previewVideo(pauseVideoOptions());
    commitPauseVideo();
  };
  auto activatePauseVideoRow = [&] {
    if (pauseVideoRow + 1 == ui::kPauseVideoRowCount)
      togglePauseVideoOverride();
    else
      adjustPauseVideo(pauseVideoRow, 1);
  };
  auto coreOptionList = [&]() -> const runtime::CoreOptionList & {
    static const runtime::CoreOptionList empty;
    return session.runtime() ? session.runtime()->coreOptions() : empty;
  };
  auto clampCoreOptionScroll = [&] {
    const int total = static_cast<int>(coreOptionList().size());
    const int maximum = std::max(0, total - ui::kPauseCoreOptionRows);
    pauseCoreOptionScroll = std::clamp(pauseCoreOptionScroll, 0, maximum);
  };
  auto openPauseCoreOptionsPanel = [&] {
    pauseCoreOptionsPanel = true;
    pauseCoreOptionCursor = 0;
    pauseCoreOptionScroll = 0;
  };
  auto closePauseCoreOptionsPanel = [&] { pauseCoreOptionsPanel = false; };
  auto movePauseCoreOption = [&](int direction) {
    const auto &options = coreOptionList();
    if (options.empty())
      return;
    const int total = static_cast<int>(options.size());
    pauseCoreOptionCursor =
        std::clamp(pauseCoreOptionCursor + direction, 0, total - 1);
    if (pauseCoreOptionCursor < pauseCoreOptionScroll) {
      pauseCoreOptionScroll = pauseCoreOptionCursor;
    } else if (pauseCoreOptionCursor >=
               pauseCoreOptionScroll + ui::kPauseCoreOptionRows) {
      pauseCoreOptionScroll =
          pauseCoreOptionCursor - ui::kPauseCoreOptionRows + 1;
    }
    clampCoreOptionScroll();
  };
  // Changing a value tells the core through the environment callback; the
  // runtime persists it and flags the next GET_VARIABLE_UPDATE.
  auto changePauseCoreOption = [&](int direction) {
    if (!session.runtime())
      return;
    const auto &options = session.runtime()->coreOptions();
    if (options.empty())
      return;
    const int index = std::clamp(pauseCoreOptionCursor, 0,
                                 static_cast<int>(options.size()) - 1);
    const runtime::CoreOption &option =
        options[static_cast<std::size_t>(index)];
    if (option.values.empty())
      return;
    const int count = static_cast<int>(option.values.size());
    const int selected =
        (static_cast<int>(option.selected) + direction + count) % count;
    if (!session.runtime()->setCoreOption(
            option.key,
            option.values[static_cast<std::size_t>(selected)].value)) {
      std::fprintf(stderr, "Core option %s refused a new value\n",
                   option.key.c_str());
    }
  };
  auto resetPauseCoreOptions = [&] {
    if (session.runtime())
      session.runtime()->resetCoreOptions();
  };
  auto moveStateSlot = [&](int direction) {
    stateSlot = std::clamp(stateSlot + direction, 0, ui::kStateSlotCount - 1);
  };
  auto executePauseAction = [&] {
    if (!session.runtime())
      return;
    if (pauseList.selectedId() == 0) {
      resumeGame();
      return;
    }
    if (pauseList.selectedId() == 3) {
      session.runtime()->setFastForward(false);
      session.runtime()->reset();
      resumeGame();
      return;
    }
    if (pauseList.selectedId() == 4) {
      openPauseVideoPanel();
      return;
    }
    if (pauseList.selectedId() == 5) {
      openPauseCoreOptionsPanel();
      return;
    }
    if (pauseList.selectedId() == ui::kPauseControlHelpAction) {
      pauseControlHelp = true;
      controlHelpPage = 0;
      return;
    }
    if (pauseList.selectedId() == ui::kPauseReturnHomeAction) {
      leaveGame();
      return;
    }
    std::string stateError;
    const runtime::StateStatus status =
        pauseList.selectedId() == 1 ? session.runtime()->saveState(stateSlot, stateError)
                         : session.runtime()->loadState(stateSlot, stateError);
    if (status == runtime::StateStatus::Saved) {
      refreshStateSlots();
      showPauseFeedback(i18n::TextId::StateSaved);
    } else if (status == runtime::StateStatus::Loaded)
      showPauseFeedback(i18n::TextId::StateLoaded);
    else if (status == runtime::StateStatus::Missing)
      showPauseFeedback(i18n::TextId::StateMissing);
    else {
      if (!stateError.empty())
        std::fprintf(stderr, "Save-state operation failed: %s\n",
                     stateError.c_str());
      showPauseFeedback(i18n::TextId::StateFailed);
    }
  };
  auto selectedEntryAvailable = [&] {
    return selectedGame >= 0 &&
           selectedGame < static_cast<int>(gameLibrary.entries().size());
  };
  auto refreshSaveStatus = [&] {
    saveDataPresent = false;
    if (!selectedEntryAvailable())
      return;
    std::string saveError;
    const runtime::SaveDataStatus status = runtimeRegistry.inspectSaveData(
        gameLibrary.entries()[static_cast<std::size_t>(selectedGame)],
        saveError);
    saveDataPresent = status == runtime::SaveDataStatus::Present;
    if (status == runtime::SaveDataStatus::Failed)
      std::fprintf(stderr, "Save data inspection failed: %s\n",
                   saveError.c_str());
  };
  auto refreshManagementActions = [&] {
    if (!selectedEntryAvailable())
      return;
    const int selected = managementList.selectedId();
    managementList = ui::managementActions(
        gameLibrary.entries()[static_cast<std::size_t>(selectedGame)],
        saveDataPresent, currentLanguage(), managementOrigin != Screen::Home);
    managementList.focus(selected);
  };
  auto openManagement = [&](ui::ManagementDialog initialDialog,
                            Screen origin = Screen::Home) {
    if (!selectedEntryAvailable())
      return false;
    managementConfirm.reset();
    managementDialog = initialDialog;
    managementOrigin = origin;
    refreshSaveStatus();
    managementList = ui::managementActions(
        gameLibrary.entries()[static_cast<std::size_t>(selectedGame)],
        saveDataPresent, currentLanguage(), origin != Screen::Home);
    screen = Screen::Management;
    return true;
  };
  // Leaving the drawer rebuilds the wall's order: favouriting a game moves it,
  // and removing one shortens the list under the cursor.
  auto leaveManagement = [&] {
    if (managementOrigin != Screen::More) {
      screen = Screen::Home;
      return;
    }
    game::GameKey keepKey;
    if (!moreOrder.empty() && moreCursor >= 0 &&
        moreCursor < static_cast<int>(moreOrder.size())) {
      keepKey = gameLibrary
                   .entries()[moreOrder[static_cast<std::size_t>(moreCursor)]]
                   .key();
    }
    keepMoreCursor(keepKey);
    screen = Screen::More;
  };
  // The wall's options button opens the same drawer the shelf has, and the
  // drawer comes back to the wall.
  auto openMoreManagement = [&] {
    if (moreCursor < 0 ||
        moreCursor >= static_cast<int>(moreOrder.size()))
      return;
    selectedGame = static_cast<int>(moreOrder[static_cast<std::size_t>(moreCursor)]);
    (void)openManagement(ui::ManagementDialog::Menu, Screen::More);
  };
  // The shelf keeps its drawer to the three local maintenance actions. The
  // complete wall also lets a game be promoted into Home by favoriting it.
  auto managementShowsFavorite = [&] {
    return managementOrigin != Screen::Home;
  };
  // The strip is a legend for the pointer too: 0 confirms whatever has focus,
  // 1 opens the game drawer, 2 requests exit. The keys never land on it, so a
  // click is the only way to press one.
  auto activateHomeAction = [&](int action) {
    if (action == 0) {
      if (homeFocus == ui::HomeFocus::Pills) {
        if (homePill == 0 && ui::libraryPillVisible())
          chooseAndImportGame();
        else
          openSettings();
      } else {
        (void)startSelected();
      }
    } else if (action == 1) {
      (void)openManagement(ui::ManagementDialog::Menu);
    } else if (action == 2) {
      requestExit();
    }
  };
  auto executeManagementAction = [&] {
    switch (managementList.selectedId()) {
    case 2:
      managementConfirm.reset();
      managementDialog = ui::ManagementDialog::ConfirmRemoveRom;
      break;
    case 3:
      if (!saveDataPresent) {
        showToast(i18n::TextId::NoSaveData);
      } else {
        managementConfirm.reset();
        managementDialog = ui::ManagementDialog::ConfirmDeleteSave;
      }
      break;
    case 0: {
      if (!selectedEntryAvailable())
        break;
      const library::GameEntry entry =
          gameLibrary.entries()[static_cast<std::size_t>(selectedGame)];
      if (!gameLibrary.setFavorite(entry.key(), !entry.favorite)) {
        std::fprintf(stderr, "Favorite update failed: %s\n",
                     std::string(gameLibrary.error()).c_str());
        break;
      }
      selectedGame = gameLibrary.indexOf(entry.key());
      if (selectedGame < 0) {
        leaveManagement();
        break;
      }
      refreshManagementActions();
      showToast(entry.favorite ? i18n::TextId::Unfavorite
                               : i18n::TextId::Favorite);
      break;
    }
    case 1:
      managementDialog = ui::ManagementDialog::Info;
      break;
    default:
      leaveManagement();
      break;
    }
  };
  auto confirmManagementAction = [&] {
    if (!selectedEntryAvailable()) {
      leaveManagement();
      return;
    }
    if (managementDialog == ui::ManagementDialog::ConfirmRemoveRom) {
      const int removedIndex = selectedGame;
      const auto key =
          gameLibrary.entries()[static_cast<std::size_t>(selectedGame)].key();
      if (gameLibrary.removeGame(key)) {
        const int remaining = static_cast<int>(gameLibrary.entries().size());
        selectedGame =
            remaining > 0 ? std::clamp(removedIndex, 0, remaining - 1) : 0;
        leaveManagement();
        showToast(i18n::TextId::RomRemoved);
      } else {
        std::fprintf(stderr, "ROM removal failed: %s\n",
                     std::string(gameLibrary.error()).c_str());
        managementDialog = ui::ManagementDialog::Menu;
        showToast(i18n::TextId::RomRemoveFailed);
      }
      return;
    }
    if (managementDialog == ui::ManagementDialog::ConfirmDeleteSave) {
      std::string saveError;
      const runtime::SaveDataStatus status = runtimeRegistry.deleteSaveData(
          gameLibrary.entries()[static_cast<std::size_t>(selectedGame)],
          saveError);
      managementDialog = ui::ManagementDialog::Menu;
      refreshSaveStatus();
      refreshManagementActions();
      if (status == runtime::SaveDataStatus::Removed) {
        showToast(i18n::TextId::SaveDeleted);
      } else if (status == runtime::SaveDataStatus::Missing) {
        showToast(i18n::TextId::NoSaveData);
      } else {
        std::fprintf(stderr, "Save data deletion failed: %s\n",
                     saveError.c_str());
        showToast(i18n::TextId::SaveDeleteFailed);
      }
    }
  };

#if defined(MRG_ENABLE_SMOKE_TESTS)
  if (options.smokeManagement) {
    if (options.romPath.empty()) {
      std::fprintf(stderr, "--smoke-test-management requires a ROM path\n");
      startupRomFailed = true;
      running = false;
    } else if (!importGame(options.romPath, false) ||
               !openManagement(ui::ManagementDialog::Menu)) {
      startupRomFailed = true;
      running = false;
    }
  } else if (!options.romPath.empty() && !directGame) {
    const library::GameEntry smokeGame{
        paths::toUtf8(paths::fromUtf8(options.romPath).stem()), "Smoke Test",
        options.romPath, game::detectPlatform(options.romPath)};
    startupRomFailed = !startGame(smokeGame);
    if (!startupRomFailed && options.smokePause && session.runtime()) {
      for (int frame = 0; frame < 4; ++frame) {
        SDL_Delay(18);
        session.runtime()->update();
      }
      std::string stateError;
      const runtime::StateStatus saved =
          session.runtime()->saveState(0, stateError);
      const runtime::StateStatus loaded =
          session.runtime()->loadState(0, stateError);
      if (saved != runtime::StateStatus::Saved ||
          loaded != runtime::StateStatus::Loaded) {
        std::fprintf(stderr, "Save-state smoke failed: %s\n",
                     stateError.c_str());
        startupRomFailed = true;
        running = false;
      } else {
        // Exercise fast-forward, the reset button and a cold power cycle so a
        // broken path fails the smoke run instead of shipping silently.
        session.runtime()->setFastForward(true);
        // Run part of the fast-forward stretch with the audible policy so both
        // branches of the audio handling are exercised.
        session.runtime()->setFastForwardAudio(true);
        for (int frame = 0; frame < 4; ++frame) {
          SDL_Delay(6);
          session.runtime()->update();
        }
        session.runtime()->setFastForwardAudio(false);
        session.runtime()->setFastForward(false);
        session.runtime()->reset();
        session.runtime()->powerCycle();
        for (int frame = 0; frame < 2; ++frame) {
          SDL_Delay(18);
          session.runtime()->update();
        }
        if (!session.runtime()->error().empty()) {
          std::fprintf(stderr, "Reset/power-cycle smoke failed: %s\n",
                       std::string(session.runtime()->error()).c_str());
          startupRomFailed = true;
          running = false;
        } else {
          // Pause features: one-frame stepping, slow motion, and the slot
          // metadata the pause card reads back.
          session.runtime()->setSlowMotion(true);
          session.runtime()->update();
          session.runtime()->setSlowMotion(false);
          session.runtime()->stepFrame();
          session.runtime()->stepFrame();
          // Mute hotkey: flip it on and straight back off so the saved setting
          // survives, while the banner below still proves the path ran.
          toggleMute();
          toggleMute();
          enterPause();
          const runtime::StateInfo info = session.runtime()->stateInfo(0);
          if (!info.present || info.thumbnailPath.empty()) {
            std::fprintf(stderr, "State metadata smoke failed\n");
            startupRomFailed = true;
            running = false;
          } else {
            showPauseFeedback(i18n::TextId::StateLoaded);
          }
        }
      }
    }
    if (startupRomFailed && (options.smokeRom || options.smokePause))
      running = false;
  } else if (options.smokeRom || options.smokePause) {
    std::fprintf(stderr, "%s requires a ROM path\n",
                 options.smokePause ? "--smoke-test-pause"
                                    : "--smoke-test-rom");
    startupRomFailed = true;
    running = false;
  }
#endif

  // A direct launch is the whole session: the plan has already resolved the
  // ROM and its content id, so Application only starts and then obeys the exit
  // policy when the game ends.
  if (directGame) {
    startupRomFailed = !launchPlan.game || !startGame(*launchPlan.game);
    if (startupRomFailed)
      running = false;
  }

  // The launcher can start on either screen, so the installer page is filled
  // once here as well. A direct session never opens Settings.
  if (!directGame)
    refreshCoreRows();

  // A frame of the display the window opened on. Menus pace themselves by
  // it because SDL only blocks inside present when the driver honours the
  // vsync hint, and the software and KMSDRM paths do not: without this a
  // still shelf would spin a core at a thousand frames a second.
  Uint32 menuFrameMs = 16;
  if (SDL_DisplayMode mode{};
      SDL_GetWindowDisplayMode(window, &mode) == 0 && mode.refresh_rate > 0)
    menuFrameMs = std::max<Uint32>(
        1, 1000U / static_cast<Uint32>(mode.refresh_rate));
  Uint64 nextMenuFrame = 0;

  // A menu frame is only worth drawing when something in it moved, so the loop
  // remembers what the frame on screen was made of instead of redrawing it at
  // the refresh rate forever.
  bool menuDrawn = false;
  std::uint64_t menuCoverRevision = 0;
  bool menuToastActive = false;

  auto applyMenuStickDirection = [&](input::SettingsDirection direction) {
    using Direction = input::SettingsDirection;
    if (direction == Direction::Decrease || direction == Direction::Increase) {
      const int step = direction == Direction::Decrease ? -1 : 1;
      if (screen == Screen::More)
        moveMoreCursor(step, 0);
      else if (screen == Screen::Management &&
               managementDialog == ui::ManagementDialog::Menu)
        managementList.move(step);
      else if (screen == Screen::Pause)
        moveStateSlot(step);
      return;
    }
    const int vertical = direction == Direction::Up ? -1 : 1;
    if (screen == Screen::More) {
      moveMoreCursor(0, vertical);
      return;
    }
    if (screen == Screen::Management) {
      if (managementDialog == ui::ManagementDialog::Menu)
        managementList.move(vertical);
      return;
    }
    if (screen != Screen::Pause)
      return;
    if (pauseControlHelp) {
      const int pages = ui::controlHelpPageCount(currentControlHelp());
      controlHelpPage =
          std::clamp(controlHelpPage + vertical, 0, pages - 1);
    } else if (pauseCoreOptionsPanel) {
      movePauseCoreOption(vertical);
    } else if (pauseVideoPanel) {
      pauseVideoRow = std::clamp(pauseVideoRow + vertical, 0,
                                 ui::kPauseVideoRowCount - 1);
    } else {
      pauseList.move(vertical);
    }
  };

  auto menuStickDirection = [&]() -> int {
#if defined(MRG_PLATFORM_TRIMUI)
    if (brickJoystick != nullptr) {
      const Sint16 value = SDL_JoystickGetAxis(brickJoystick, 0);
      if (value <= -22000)
        return -1;
      if (value >= 22000)
        return 1;
      return 0;
    }
#endif
    if (controller != nullptr) {
      const Sint16 value = SDL_GameControllerGetAxis(
          controller, SDL_CONTROLLER_AXIS_LEFTX);
      if (value <= -settings.input.analogDeadZone)
        return -1;
      if (value >= settings.input.analogDeadZone)
        return 1;
    }
    return 0;
  };

  // The same step the axis event takes when the stick first moves.
  auto stepMenuFromStick = [&](int direction) {
    if (screen == Screen::Home)
      ui::moveSelection(selectedGame, direction,
                        ui::homeSlotCount(gameLibrary));
    else if (screen == Screen::Management &&
             managementDialog != ui::ManagementDialog::Menu &&
             managementDialog != ui::ManagementDialog::Info)
      managementConfirm.selectDirection(direction);
  };

  while (running) {
    syncSettingsLayout();
    bool menuDirty = false;
    if (const auto outcome = coreManager.poll()) {
      if (!outcome->ok)
        std::fprintf(stderr, "core install: %s\n", outcome->message.c_str());
      showBanner(i18n::tr(outcome->ok ? i18n::TextId::CoreInstalledBanner
                                    : i18n::TextId::CoreInstallFailedBanner,
                          currentLanguage()),
                 3000);
      refreshCoreRows();
    }
    SDL_Event event{};
    while (SDL_PollEvent(&event) != 0) {
      // Anything the player or the window does can change the picture.
      menuDirty = true;
#if defined(MRG_PLATFORM_TRIMUI)
      const bool fromBrick =
          brickJoystick != nullptr &&
          ((event.type == SDL_JOYBUTTONDOWN ||
            event.type == SDL_JOYBUTTONUP)
               ? event.jbutton.which == SDL_JoystickInstanceID(brickJoystick)
               : ((event.type == SDL_JOYAXISMOTION &&
                   event.jaxis.which == SDL_JoystickInstanceID(brickJoystick)) ||
                  (event.type == SDL_JOYHATMOTION &&
                   event.jhat.which == SDL_JoystickInstanceID(brickJoystick))));
      if (fromBrick)
        lastInputDevice = config::InputDeviceKind::Controller;
      // The panel reports its d-pad as a hat, which SDL never turns into
      // buttons on a raw joystick. Menus get the four directions as the
      // controller buttons they already understand.
      if (fromBrick && event.type == SDL_JOYHATMOTION && screen != Screen::Game) {
        pushDpad(event);
        continue;
      }
      if (fromBrick && (screen != Screen::Game || quitConfirm)) {
        const input::BrickUiTranslation translated =
            brickInput.translateForUi(event);
        if (translated.command == input::BrickUiCommand::VolumeDown)
          adjustVolume(-1);
        else if (translated.command == input::BrickUiCommand::VolumeUp)
          adjustVolume(1);
        if (translated.consumed && !translated.hasEvent)
          continue;
        if (translated.hasEvent)
          event = translated.event;
      } else if (fromBrick && event.type == SDL_JOYBUTTONDOWN &&
                 (event.jbutton.button == input::kBrickButtonVolumeDown ||
                  event.jbutton.button == input::kBrickButtonVolumeUp)) {
        adjustVolume(event.jbutton.button == input::kBrickButtonVolumeUp ? 1
                                                                         : -1);
        continue;
      } else if (fromBrick && event.type == SDL_JOYBUTTONDOWN &&
                 (event.jbutton.button == input::kBrickButtonL3 ||
                  event.jbutton.button == input::kBrickButtonR3)) {
        // F1 and F2 arrive as stick clicks. They only mean something while a
        // game is running, so in the menus the press is simply swallowed.
        if (screen == Screen::Game && !quitConfirm) {
          quickState(event.jbutton.button == input::kBrickButtonL3);
        }
        continue;
      }
#endif
      if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP ||
          event.type == SDL_MOUSEBUTTONDOWN ||
          event.type == SDL_MOUSEBUTTONUP || event.type == SDL_MOUSEWHEEL ||
          event.type == SDL_MOUSEMOTION) {
        lastInputDevice = config::InputDeviceKind::KeyboardMouse;
      } else if (event.type == SDL_CONTROLLERBUTTONDOWN ||
                 event.type == SDL_CONTROLLERBUTTONUP ||
                 (event.type == SDL_CONTROLLERAXISMOTION &&
                  std::abs(event.caxis.value) >
                      settings.input.analogDeadZone)) {
        lastInputDevice = config::InputDeviceKind::Controller;
      }

      syncSettingsLayout();

      if (screen != Screen::Settings || quitConfirm || bindingCapture) {
        settingsRepeat.reset();
      } else {
        const SDL_Keycode menuKey =
            event.type == SDL_KEYDOWN || event.type == SDL_KEYUP
                ? config::launcherMenuKey(settings.input, event.key.keysym.sym)
                : SDLK_UNKNOWN;
        if (const auto direction = settingsRepeat.handleEvent(
                event, SDL_GetTicks64(), menuKey)) {
          applySettingsDirection(*direction);
          continue;
        }
      }

      if (screen != Screen::Settings) {
        if (const auto direction =
                menuStickRepeat.handleMenuEvent(event, SDL_GetTicks64())) {
          applyMenuStickDirection(*direction);
          continue;
        }
      } else {
        menuStickRepeat.reset();
      }

      if (event.type == SDL_QUIT) {
        if (quitConfirm) {
          running = false;
        } else {
          quitConfirm = true;
          quitDialog.reset();
        }
        continue;
      }
      if (event.type == SDL_DROPFILE) {
        const std::string dropped =
            event.drop.file != nullptr ? event.drop.file : "";
        SDL_free(event.drop.file);
        // File drops are a home-only action; never import behind a modal or
        // replace a running/paused game. The SDL payload is freed in all cases.
        if (screen == Screen::Home && !quitConfirm)
          (void)importGame(dropped, true);
        continue;
      }
      if (event.type == SDL_CONTROLLERDEVICEADDED) {
        if (gBrickPadClaimed &&
            SDL_JoystickGetDeviceInstanceID(event.cdevice.which) ==
                gBrickPadInstance)
          continue;
        if (SDL_IsGameController(event.cdevice.which)) {
          const std::string addedGuid = controllerGuidAt(event.cdevice.which);
          const bool preferredReturned =
              !settings.preferredControllerGuid.empty() &&
              addedGuid == settings.preferredControllerGuid &&
              openedControllerGuid(controller) != addedGuid;
          if (controller == nullptr || preferredReturned) {
            if (controller != nullptr)
              SDL_GameControllerClose(controller);
            controller = SDL_GameControllerOpen(event.cdevice.which);
          } else if (controller2 == nullptr) {
            controller2 = SDL_GameControllerOpen(event.cdevice.which);
            if (controller2 != nullptr)
              settings.preferredControllerGuid2 =
                  openedControllerGuid(controller2);
          }
          syncPlayerControllers();
        }
        continue;
      }
      if (event.type == SDL_CONTROLLERDEVICEREMOVED) {
        if (controller != nullptr &&
            instanceIdOf(controller) == event.cdevice.which) {
          SDL_GameControllerClose(controller);
          controller = nullptr;
          if (session.runtime())
            session.runtime()->releaseInput();
          controller =
              openPreferredController(settings.preferredControllerGuid);
        } else if (controller2 != nullptr &&
                   instanceIdOf(controller2) == event.cdevice.which) {
          SDL_GameControllerClose(controller2);
          controller2 = nullptr;
          if (session.runtime())
            session.runtime()->releaseInput();
          openSecondController();
        }
        syncPlayerControllers();
        continue;
      }

#if defined(MRG_PLATFORM_TRIMUI)
      if (event.type == SDL_JOYDEVICEADDED) {
        if (brickJoystick == nullptr &&
            !SDL_IsGameController(event.jdevice.which)) {
          brickJoystick = SDL_JoystickOpen(event.jdevice.which);
          brickInput.reset();
          syncPlayerControllers();
        }
        continue;
      }
      if (event.type == SDL_JOYDEVICEREMOVED) {
        if (brickJoystick != nullptr &&
            SDL_JoystickInstanceID(brickJoystick) == event.jdevice.which) {
          SDL_JoystickClose(brickJoystick);
          brickJoystick = nullptr;
          brickInput.reset();
          if (session.runtime())
            session.runtime()->releaseInput();
          brickJoystick = openBrickJoystick();
          syncPlayerControllers();
        }
        continue;
      }
#endif

      if (event.type == SDL_WINDOWEVENT &&
          event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
        if (session.runtime())
          session.runtime()->releaseInput();
        settingsRepeat.reset();
      }

      const bool managementModal = screen == Screen::Management &&
          (managementDialog == ui::ManagementDialog::ConfirmRemoveRom ||
           managementDialog == ui::ManagementDialog::ConfirmDeleteSave);
      // Modal events never fall through, including clicks outside the buttons.
      if (quitConfirm || managementModal) {
        if (quitConfirm && session.runtime() &&
            (event.type == SDL_KEYUP ||
             event.type == SDL_CONTROLLERBUTTONUP ||
             event.type == SDL_CONTROLLERAXISMOTION))
          session.runtime()->handleEvent(event);
        auto &dialog = quitConfirm ? quitDialog : managementConfirm;
        const auto result = dialog.handleEvent(event, quitConfirm);
        if (result == ui::DialogResult::Confirmed) {
          if (quitConfirm)
            running = false;
          else
            confirmManagementAction();
        } else if (result == ui::DialogResult::Cancelled) {
          if (quitConfirm)
            quitConfirm = false;
          else
            managementDialog = ui::ManagementDialog::Menu;
        } else if (managementModal && !quitConfirm &&
                   event.type == SDL_CONTROLLERAXISMOTION &&
                   event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX &&
                   SDL_GetTicks64() - lastAxisMove > 240) {
          const int direction = event.caxis.value < -22000 ? -1 :
                                event.caxis.value > 22000 ? 1 : 0;
          if (direction != 0) {
            dialog.selectDirection(direction);
            lastAxisMove = SDL_GetTicks64();
            heldMoveDirection = direction;
            nextHeldMove = lastAxisMove + input::kMenuRepeatDelayMs;
          }
        }
        continue;
      }

      if (screen == Screen::Settings && bindingCapture) {
        const std::size_t player = bindingCapture->player;
        const std::size_t index =
            static_cast<std::size_t>(bindingCapture->action);
        if (event.type == SDL_KEYDOWN && event.key.repeat == 0) {
          const bool escape = event.key.keysym.sym == SDLK_ESCAPE;
          // Player 1 is the port with a keyboard; on player 2's page a key has
          // nothing to bind, so the capture waits for a pad button instead.
          if (player == 0 && !escape) {
            config::keyboardBindings(settings.input, player)[index] =
                event.key.keysym.sym;
            saveSettings(settings);
            if (session.runtime())
              session.runtime()->setInputBindings(settings.input);
          }
          if (player == 0 || escape)
            bindingCapture.reset();
          continue;
        }
        if (event.type == SDL_CONTROLLERBUTTONDOWN) {
          config::controllerBindings(settings.input, player)[index] =
              static_cast<SDL_GameControllerButton>(event.cbutton.button);
          saveSettings(settings);
          if (session.runtime())
            session.runtime()->setInputBindings(settings.input);
          bindingCapture.reset();
          continue;
        }
        // A pending capture owns input; pointer movement cannot retarget it.
        continue;
      }

      if (event.type == SDL_KEYDOWN && event.key.repeat == 0 &&
          event.key.keysym.sym == SDLK_F11) {
        settings.fullscreen = !settings.fullscreen;
        SDL_SetWindowFullscreen(
            window, settings.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
        saveSettings(settings);
        continue;
      }

      // F12 saves a screenshot from both the game and the pause screen.
      if (event.type == SDL_KEYDOWN && event.key.repeat == 0 &&
          event.key.keysym.sym == SDLK_F12 &&
          (screen == Screen::Game || screen == Screen::Pause)) {
        screenshotRequested = true;
        continue;
      }

      // Mute works wherever the picture is running, so a quick silence does not
      // require opening the pause menu.
      if (event.type == SDL_KEYDOWN && event.key.repeat == 0 &&
          event.key.keysym.sym == SDLK_m &&
          (screen == Screen::Game || screen == Screen::Pause)) {
        toggleMute();
        continue;
      }

      if (screen == Screen::Game) {
        if ((event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) &&
            event.key.keysym.sym == SDLK_TAB) {
          if (event.type == SDL_KEYDOWN && event.key.repeat != 0)
            continue;
          if (session.runtime())
            session.runtime()->setFastForward(event.type == SDL_KEYDOWN);
          continue;
        }
        if ((event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) &&
            event.key.keysym.sym == SDLK_LSHIFT) {
          if (event.type == SDL_KEYDOWN && event.key.repeat != 0)
            continue;
          if (session.runtime())
            session.runtime()->setSlowMotion(event.type == SDL_KEYDOWN);
          continue;
        }
        if ((event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) &&
            event.key.keysym.sym == SDLK_BACKSPACE) {
          if (event.type == SDL_KEYDOWN && event.key.repeat != 0)
            continue;
          rewindHeld = event.type == SDL_KEYDOWN;
          continue;
        }
        if (event.type == SDL_KEYDOWN && event.key.repeat == 0 &&
            event.key.keysym.sym == SDLK_ESCAPE) {
          enterPause();
        } else if (event.type == SDL_CONTROLLERBUTTONDOWN &&
                   event.cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE) {
          enterPause();
#if defined(MRG_PLATFORM_TRIMUI)
        } else if (fromBrick && input::brickMenuPressed(event)) {
          enterPause();
        } else if (fromBrick && session.runtime()) {
          session.runtime()->handleRawJoystickEvent(event);
#endif
        } else if (session.runtime()) {
          session.runtime()->handleEvent(event);
        }
        continue;
      }

      if (screen == Screen::Pause && pauseControlHelp) {
        const ui::ControlHelp controls = currentControlHelp();
        if (ui::controlHelpBackEvent(event, controls)) {
          pauseControlHelp = false;
        } else {
          const int pages = ui::controlHelpPageCount(controls);
          controlHelpPage =
              std::clamp(controlHelpPage + ui::controlHelpPageStep(event), 0,
                         pages - 1);
        }
        continue;
      }

      if (screen == Screen::Pause && pauseCoreOptionsPanel) {
        const SDL_Keycode key = ui::pausePanelKey(event);
        if (key != SDLK_UNKNOWN) {
          if (key == SDLK_ESCAPE || key == SDLK_b)
            closePauseCoreOptionsPanel();
          else if (key == SDLK_UP)
            movePauseCoreOption(-1);
          else if (key == SDLK_DOWN)
            movePauseCoreOption(1);
          else if (key == SDLK_LEFT)
            changePauseCoreOption(-1);
          else if (key == SDLK_RIGHT)
            changePauseCoreOption(1);
          else if (key == SDLK_r)
            resetPauseCoreOptions();
          else if (key == SDLK_RETURN || key == SDLK_SPACE)
            changePauseCoreOption(1);
        } else if (event.type == SDL_CONTROLLERBUTTONDOWN &&
                   event.cbutton.button ==
                       SDL_CONTROLLER_BUTTON_LEFTSHOULDER) {
          resetPauseCoreOptions();
        } else if (event.type == SDL_MOUSEBUTTONDOWN) {
          float x = 0.0f;
          float y = 0.0f;
          ui::windowToCanvas(event.button.x, event.button.y, x, y);
          if (event.button.button == SDL_BUTTON_RIGHT) {
            closePauseCoreOptionsPanel();
          } else if (event.button.button == SDL_BUTTON_LEFT) {
            const int row = ui::pauseCoreOptionAt(x, y, pauseCoreOptionScroll);
            const int total = static_cast<int>(coreOptionList().size());
            if (row >= 0 && row < total) {
              pauseCoreOptionCursor = row;
              changePauseCoreOption(1);
            }
          }
        } else if (event.type == SDL_MOUSEWHEEL && event.wheel.y != 0) {
          movePauseCoreOption(event.wheel.y < 0 ? 1 : -1);
        }
        continue;
      }

      if (screen == Screen::Pause && pauseVideoPanel) {
        const SDL_Keycode key = ui::pausePanelKey(event);
        if (key != SDLK_UNKNOWN) {
          if (key == SDLK_ESCAPE || key == SDLK_b)
            closePauseVideoPanel();
          else if (key == SDLK_UP)
            pauseVideoRow = std::clamp(pauseVideoRow - 1, 0,
                                       ui::kPauseVideoRowCount - 1);
          else if (key == SDLK_DOWN)
            pauseVideoRow = std::clamp(pauseVideoRow + 1, 0,
                                       ui::kPauseVideoRowCount - 1);
          else if (key == SDLK_LEFT)
            adjustPauseVideo(pauseVideoRow, -1);
          else if (key == SDLK_RIGHT)
            adjustPauseVideo(pauseVideoRow, 1);
          else if (key == SDLK_RETURN || key == SDLK_SPACE)
            activatePauseVideoRow();
        } else if (event.type == SDL_MOUSEBUTTONDOWN) {
          float x = 0.0f;
          float y = 0.0f;
          ui::windowToCanvas(event.button.x, event.button.y, x, y);
          if (event.button.button == SDL_BUTTON_RIGHT) {
            closePauseVideoPanel();
          } else if (event.button.button == SDL_BUTTON_LEFT) {
            const int row = ui::pauseVideoRowAt(x, y);
            if (row >= 0) {
              pauseVideoRow = row;
              activatePauseVideoRow();
            }
          }
        }
        continue;
      }

      if (screen == Screen::Pause) {
        if (event.type == SDL_KEYDOWN && event.key.repeat == 0) {
          const SDL_Keycode key = event.key.keysym.sym;
          if (key == SDLK_ESCAPE || key == SDLK_b)
            resumeGame();
          else if (key == SDLK_UP)
            pauseList.move(-1);
          else if (key == SDLK_DOWN)
            pauseList.move(1);
          else if (key == SDLK_LEFT)
            moveStateSlot(-1);
          else if (key == SDLK_RIGHT)
            moveStateSlot(1);
          else if (key == SDLK_PERIOD) {
            if (session.runtime())
              session.runtime()->stepFrame();
          } else if (key == SDLK_RETURN || key == SDLK_SPACE)
            executePauseAction();
        } else if (event.type == SDL_CONTROLLERBUTTONDOWN) {
          const Uint8 button = event.cbutton.button;
          if (button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) {
            if (session.runtime())
              session.runtime()->stepFrame();
            continue;
          }
          if (button == SDL_CONTROLLER_BUTTON_B ||
              button == SDL_CONTROLLER_BUTTON_BACK)
            resumeGame();
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_UP)
            pauseList.move(-1);
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_DOWN)
            pauseList.move(1);
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_LEFT)
            moveStateSlot(-1);
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT)
            moveStateSlot(1);
          else if (button == SDL_CONTROLLER_BUTTON_A)
            executePauseAction();
        } else if (event.type == SDL_CONTROLLERAXISMOTION &&
                   SDL_GetTicks64() - lastAxisMove > 240) {
          const int direction = event.caxis.value < -22000
                                    ? -1
                                    : (event.caxis.value > 22000 ? 1 : 0);
          if (direction != 0 && event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) {
            moveStateSlot(direction);
            lastAxisMove = SDL_GetTicks64();
          } else if (direction != 0 &&
                     event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
            pauseList.move(direction);
            lastAxisMove = SDL_GetTicks64();
          }
        } else if (event.type == SDL_MOUSEBUTTONDOWN) {
          float x = 0.0f;
          float y = 0.0f;
          ui::windowToCanvas(event.button.x, event.button.y, x, y);
          if (event.button.button == SDL_BUTTON_RIGHT) {
            resumeGame();
          } else if (event.button.button == SDL_BUTTON_LEFT) {
            if (pauseList.click(x, y)) {
              executePauseAction();
            } else {
              const int slot = ui::pauseSlotAt(x, y);
              if (slot >= 0 && slot < ui::kStateSlotCount)
                stateSlot = slot;
            }
          }
        } else if (event.type == SDL_MOUSEWHEEL && event.wheel.y != 0) {
          const int direction = event.wheel.y < 0 ? 1 : -1;
          pauseList.move(direction);
        }
        continue;
      }

      switch (event.type) {
      case SDL_KEYDOWN: {
        if (event.key.repeat != 0)
          break;
        // A key bound to a face button or the d-pad means here what it means
        // in a game. The shelf, the settings page and the drawers answer to
        // the pad's buttons, so the keys standing in for them are translated
        // before any screen sees them.
        const SDL_Keycode key =
            config::launcherMenuKey(settings.input, event.key.keysym.sym);
        if (screen == Screen::Home) {
          // Only the row that holds the ring answers a direction press. When
          // the ring is on a pill the shelf keeps its card, instead of
          // scrolling a card the player is not looking at.
          const bool onCards = homeFocus == ui::HomeFocus::Cards;
          if ((key == SDLK_LEFT || key == SDLK_RIGHT) &&
              homeFocus == ui::HomeFocus::Pills) {
            // The handheld build hides the library pill, so there is nowhere
            // for left and right to go: they must not reach the shelf.
            if (ui::libraryPillVisible())
              homePill = 1 - homePill;
          } else if ((key == SDLK_RETURN || key == SDLK_SPACE) &&
                     homeFocus == ui::HomeFocus::Pills) {
            if (homePill == 0 && ui::libraryPillVisible())
              chooseAndImportGame();
            else
              openSettings();
          } else if (key == SDLK_DOWN && homeFocus == ui::HomeFocus::Pills) {
            homeFocus = ui::HomeFocus::Cards;
          } else if (key == SDLK_UP && onCards) {
            homeFocus = ui::HomeFocus::Pills;
            if (!ui::libraryPillVisible())
              homePill = 1;
          } else if (key == SDLK_ESCAPE) {
            requestExit();
          } else if (onCards) {
            if (key == SDLK_LEFT)
              ui::moveSelection(selectedGame, -1,
                                ui::homeSlotCount(gameLibrary));
            else if (key == SDLK_RIGHT)
              ui::moveSelection(selectedGame, 1,
                                ui::homeSlotCount(gameLibrary));
            else if (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN) {
              const int count = ui::homeSlotCount(gameLibrary);
              const int direction = key == SDLK_PAGEDOWN ? 1 : -1;
              selectedGame =
                  std::clamp(selectedGame + direction * ui::kHomeGameSlots, 0,
                             count - 1);
            } else if (key == SDLK_DELETE)
              (void)openManagement(ui::ManagementDialog::ConfirmRemoveRom);
            else if ((key == SDLK_x || key == SDLK_m) &&
                     selectedEntryAvailable())
              (void)openManagement(ui::ManagementDialog::Menu);
            else if (key == SDLK_RETURN || key == SDLK_SPACE)
              (void)startSelected();
          }
        } else if (screen == Screen::More) {
          if (key == SDLK_LEFT)
            moveMoreCursor(-1, 0);
          else if (key == SDLK_RIGHT)
            moveMoreCursor(1, 0);
          else if (key == SDLK_UP)
            moveMoreCursor(0, -1);
          else if (key == SDLK_DOWN)
            moveMoreCursor(0, 1);
          else if (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN) {
            const ui::MoreGrid grid = ui::moreGrid();
            const int pageSize = std::max(1, grid.columns * grid.rows);
            moveMoreCursor(key == SDLK_PAGEDOWN ? pageSize : -pageSize, 0);
          } else if (key == SDLK_RETURN || key == SDLK_SPACE)
            (void)startMoreSelected();
          else if (key == SDLK_x || key == SDLK_m)
            openMoreManagement();
          else if (key == SDLK_ESCAPE || key == SDLK_b)
            screen = Screen::Home;
        } else if (screen == Screen::Settings) {
          if (key == SDLK_r && settingsPage.category() == 3 &&
              !settingsPage.railFocused()) {
            settings.input = config::defaultInputBindings();
            if (session.runtime())
              session.runtime()->setInputBindings(settings.input);
            saveSettings(settings);
          } else if (key == SDLK_r && settingsPage.category() == 5 &&
                     !settingsPage.railFocused()) {
            refreshCoreRows();
          } else if (key == SDLK_ESCAPE || key == SDLK_b) {
            settingsNavigate(SettingsNav::Cancel);
          } else if (key == SDLK_RETURN || key == SDLK_SPACE) {
            settingsNavigate(SettingsNav::Confirm);
          }
        } else if (managementDialog == ui::ManagementDialog::Menu) {
          // The drawer goes back to whatever opened it, so the wall keeps its
          // cursor instead of dropping the player on the shelf.
          if (key == SDLK_ESCAPE || key == SDLK_b)
            leaveManagement();
          else if (key == SDLK_UP)
            managementList.move(-1);
          else if (key == SDLK_DOWN)
            managementList.move(1);
          else if (key == SDLK_RETURN || key == SDLK_SPACE)
            executeManagementAction();
          else if (key == SDLK_DELETE) {
            managementConfirm.reset();
            managementDialog = ui::ManagementDialog::ConfirmRemoveRom;
          }
        } else if (managementDialog == ui::ManagementDialog::Info) {
          if (key == SDLK_ESCAPE || key == SDLK_b || key == SDLK_RETURN ||
              key == SDLK_SPACE)
            managementDialog = ui::ManagementDialog::Menu;
        }
        break;
      }
      case SDL_MOUSEBUTTONDOWN: {
        settingsRepeat.reset();
        float x = 0.0f;
        float y = 0.0f;
        ui::windowToCanvas(event.button.x, event.button.y, x, y);
        if (screen == Screen::Home) {
          const int clickedCard = ui::homeCardAt(
              x, y, ui::homeSlotCount(gameLibrary), homeRow,
              selectedGame / ui::kHomeGameSlots);
          const int moreSlot = ui::homeMoreSlot(gameLibrary);
          const int clickedAction = ui::homeActionAt(
              x, y, selectedEntryAvailable(),
              moreSlot >= 0 && selectedGame == moreSlot, homeFocus, homePill,
              currentLanguage(), currentPrompts());
          if (event.button.button == SDL_BUTTON_RIGHT && clickedCard >= 0) {
            selectedGame = clickedCard;
            (void)openManagement(ui::ManagementDialog::Menu);
          } else if (event.button.button == SDL_BUTTON_LEFT) {
            const int clickedPill =
                ui::homePillAt(x, y, currentLanguage(),
                               gameLibrary.entries().size());
            if (clickedPill == 0) {
              chooseAndImportGame();
            } else if (clickedPill == 1) {
              openSettings();
            } else if (clickedAction >= 0) {
              activateHomeAction(clickedAction);
            } else if (clickedCard >= 0) {
              homeFocus = ui::HomeFocus::Cards;
              const bool alreadySelected = clickedCard == selectedGame;
              selectedGame = clickedCard;
              if (alreadySelected)
                (void)startSelected();
            }
          }
        } else if (screen == Screen::More) {
          if (event.button.button == SDL_BUTTON_RIGHT) {
            screen = Screen::Home;
          } else if (event.button.button == SDL_BUTTON_LEFT) {
            const int clicked =
                ui::moreGameAt(x, y, static_cast<int>(moreOrder.size()),
                               moreRow);
            if (clicked >= 0) {
              const bool alreadySelected = clicked == moreCursor;
              moreCursor = clicked;
              if (alreadySelected)
                (void)startMoreSelected();
            }
          }
        } else if (screen == Screen::Management) {
          if (event.button.button == SDL_BUTTON_RIGHT) {
            if (managementDialog == ui::ManagementDialog::Menu)
              leaveManagement();
            else
              managementDialog = ui::ManagementDialog::Menu;
          } else if (event.button.button == SDL_BUTTON_LEFT &&
                     managementDialog == ui::ManagementDialog::Menu) {
            if (managementList.click(x, y)) {
              executeManagementAction();
            }
          } else if (event.button.button == SDL_BUTTON_LEFT &&
                     managementDialog == ui::ManagementDialog::Info) {
            if (ui::managementInfoBackAt(x, y))
              managementDialog = ui::ManagementDialog::Menu;
          }
        } else if (screen == Screen::Settings) {
          performSettingsIntent(settingsPage.click(
              x, y, event.button.clicks, settingsFooter()));
        }
        break;
      }
      case SDL_MOUSEWHEEL:
        settingsRepeat.reset();
        // The wheel scrolls the shelf, so it belongs to the shelf: with the
        // ring on a pill it does nothing.
        if (screen == Screen::Home && homeFocus == ui::HomeFocus::Cards) {
          if (event.wheel.x < 0 || event.wheel.y < 0)
            ui::moveSelection(selectedGame, 1,
                              ui::homeSlotCount(gameLibrary));
          else if (event.wheel.x > 0 || event.wheel.y > 0)
            ui::moveSelection(selectedGame, -1,
                              ui::homeSlotCount(gameLibrary));
        } else if (screen == Screen::More && event.wheel.y != 0) {
          moveMoreCursor(0, event.wheel.y < 0 ? 1 : -1);
        } else if (screen == Screen::Settings && event.wheel.y != 0) {
          settingsNavigate(event.wheel.y < 0 ? SettingsNav::Down
                                             : SettingsNav::Up);
        } else if (screen == Screen::Management && event.wheel.y != 0 &&
                   managementDialog == ui::ManagementDialog::Menu) {
          const int direction = event.wheel.y < 0 ? 1 : -1;
          managementList.move(direction);
        }
        break;
      case SDL_CONTROLLERBUTTONDOWN:
        if (screen == Screen::Home) {
          // The pad follows the same rule as the keys: the ring names the row
          // that answers, so a press on the pills never moves the shelf.
          const bool onCards = homeFocus == ui::HomeFocus::Cards;
          const bool onPills = homeFocus == ui::HomeFocus::Pills;
          const Uint8 button = event.cbutton.button;
          const bool left = button == SDL_CONTROLLER_BUTTON_DPAD_LEFT;
          const bool right = button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
          if ((left || right) && onPills) {
            if (ui::libraryPillVisible())
              homePill = 1 - homePill;
          } else if (button == SDL_CONTROLLER_BUTTON_A && onPills) {
            if (homePill == 0 && ui::libraryPillVisible())
              chooseAndImportGame();
            else
              openSettings();
          } else if (button == SDL_CONTROLLER_BUTTON_DPAD_UP && onCards) {
            homeFocus = ui::HomeFocus::Pills;
            if (!ui::libraryPillVisible())
              homePill = 1;
          } else if (button == SDL_CONTROLLER_BUTTON_DPAD_DOWN && onPills) {
            homeFocus = ui::HomeFocus::Cards;
          } else if (button == SDL_CONTROLLER_BUTTON_B ||
                     button == SDL_CONTROLLER_BUTTON_BACK) {
            requestExit();
          } else if (onCards) {
            if (left)
              ui::moveSelection(selectedGame, -1,
                                ui::homeSlotCount(gameLibrary));
            else if (right)
              ui::moveSelection(selectedGame, 1,
                                ui::homeSlotCount(gameLibrary));
            else if (button == SDL_CONTROLLER_BUTTON_A)
              (void)startSelected();
            else if (button == SDL_CONTROLLER_BUTTON_X ||
                     button == SDL_CONTROLLER_BUTTON_Y) {
              const int moreSlot = ui::homeMoreSlot(gameLibrary);
              if (moreSlot >= 0 && selectedGame == moreSlot)
                openMoreManagement();
              else if (selectedEntryAvailable())
                (void)openManagement(ui::ManagementDialog::Menu);
            } else if (button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER ||
                       button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) {
              const int count = ui::homeSlotCount(gameLibrary);
              const int direction =
                  button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER ? 1 : -1;
              selectedGame = std::clamp(
                  selectedGame + direction * ui::kHomeGameSlots, 0, count - 1);
            }
          }
        } else if (screen == Screen::More) {
          const ui::MoreGrid grid = ui::moreGrid();
          const int pageSize = std::max(1, grid.columns * grid.rows);
          const Uint8 button = event.cbutton.button;
          if (button == SDL_CONTROLLER_BUTTON_DPAD_LEFT)
            moveMoreCursor(-1, 0);
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT)
            moveMoreCursor(1, 0);
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_UP)
            moveMoreCursor(0, -1);
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_DOWN)
            moveMoreCursor(0, 1);
          else if (button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER)
            moveMoreCursor(-pageSize, 0);
          else if (button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)
            moveMoreCursor(pageSize, 0);
          else if (button == SDL_CONTROLLER_BUTTON_A)
            (void)startMoreSelected();
          else if (button == SDL_CONTROLLER_BUTTON_X ||
                   button == SDL_CONTROLLER_BUTTON_Y)
            openMoreManagement();
          else if (button == SDL_CONTROLLER_BUTTON_B ||
                   button == SDL_CONTROLLER_BUTTON_BACK)
            screen = Screen::Home;
        } else if (screen == Screen::Settings) {
          const Uint8 button = event.cbutton.button;
          if (button == SDL_CONTROLLER_BUTTON_B ||
              button == SDL_CONTROLLER_BUTTON_BACK) {
            settingsNavigate(SettingsNav::Cancel);
          } else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_A) {
            settingsNavigate(SettingsNav::Confirm);
          } else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_Y &&
                     settingsPage.category() == 3 && !settingsPage.railFocused()) {
            settings.input = config::defaultInputBindings();
            if (session.runtime())
              session.runtime()->setInputBindings(settings.input);
            saveSettings(settings);
          }
        } else if (managementDialog == ui::ManagementDialog::Menu) {
          if (event.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_UP)
            managementList.move(-1);
          else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_DOWN)
            managementList.move(1);
          else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_A)
            executeManagementAction();
          else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_B ||
                   event.cbutton.button == SDL_CONTROLLER_BUTTON_BACK)
            leaveManagement();
        } else if (managementDialog == ui::ManagementDialog::Info) {
          if (event.cbutton.button == SDL_CONTROLLER_BUTTON_A ||
              event.cbutton.button == SDL_CONTROLLER_BUTTON_B ||
              event.cbutton.button == SDL_CONTROLLER_BUTTON_BACK)
            managementDialog = ui::ManagementDialog::Menu;
        }
        break;
      case SDL_CONTROLLERAXISMOTION: {
        if (screen == Screen::Settings ||
            (screen != Screen::Home && screen != Screen::More &&
             screen != Screen::Management && screen != Screen::Pause))
          break;
        if (SDL_GetTicks64() - lastAxisMove > 240) {
          const int direction = event.caxis.value < -22000
                                    ? -1
                                    : (event.caxis.value > 22000 ? 1 : 0);
          if (direction != 0 && event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) {
            stepMenuFromStick(direction);
            lastAxisMove = SDL_GetTicks64();
            // The frame loop keeps stepping while the stick stays tilted.
            heldMoveDirection = direction;
            nextHeldMove = lastAxisMove + input::kMenuRepeatDelayMs;
          } else if (direction != 0 &&
                     event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
            if (screen == Screen::Management &&
                managementDialog == ui::ManagementDialog::Menu) {
              managementList.move(direction);
            }
            lastAxisMove = SDL_GetTicks64();
          }
        }
        break;
      }
      default:
        break;
      }
    }

    syncSettingsLayout();
    if (screen != Screen::Settings || quitConfirm || bindingCapture) {
      settingsRepeat.reset();
    } else if (const auto direction = settingsRepeat.poll(SDL_GetTicks64())) {
      applySettingsDirection(*direction);
      menuDirty = true;
    }

    // Everything the tilt produced has been handled above; a stick that is still
    // held keeps stepping the menu here, because no further axis event arrives.
    if (screen == Screen::Home || screen == Screen::Management ||
        screen == Screen::More || screen == Screen::Pause) {
      if (const auto direction = menuStickRepeat.poll(SDL_GetTicks64())) {
        applyMenuStickDirection(*direction);
        menuDirty = true;
      }
    } else {
      menuStickRepeat.reset();
    }
    if (screen == Screen::Home || screen == Screen::Management) {
      const int stick = menuStickDirection();
      const Uint64 now = SDL_GetTicks64();
      if (stick == 0) {
        heldMoveDirection = 0;
      } else if (stick != heldMoveDirection) {
        heldMoveDirection = stick;
        nextHeldMove = now + input::kMenuRepeatDelayMs;
      } else if (now >= nextHeldMove) {
        stepMenuFromStick(stick);
        nextHeldMove = now + input::kMenuRepeatIntervalMs;
        menuDirty = true;
      }
    } else {
      heldMoveDirection = 0;
    }

    {
      util::UpdateStatus polled;
      if (updater.poll(polled)) {
        updateStatus = polled;
        const std::string text = updateBannerText(polled);
        if (!text.empty())
          showBanner(text, 3000);
        menuDirty = true;
      }
    }
    const config::InputPrompts prompts = currentPrompts();
    // One ring, one control: the key names whichever control currently owns
    // the focus, and moving to a different one restarts the fade.
    char focusBuffer[80];
    std::snprintf(focusBuffer, sizeof(focusBuffer),
                  "%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d",
                  static_cast<int>(screen), static_cast<int>(homeFocus),
                  homePill, selectedGame, settingsPage.category(),
                      settingsPage.row(),
                  settingsPage.railFocused() ? 1 : 0, bindingCapture ? 1 : 0,
                      pauseList.selectedId(),
                  pauseCoreOptionCursor, settingsPage.refreshFocused() ? 1 : 0,
                  moreCursor);
    if (focusKey != focusBuffer) {
      if (focusKey.empty()) {
        focusOpacity = 1.0f;
      } else {
        focusOpacity = 0.0f;
        focusSince = SDL_GetTicks64();
      }
      focusKey = focusBuffer;
    }
    if (focusOpacity < 1.0f) {
      const float elapsed =
          static_cast<float>(SDL_GetTicks64() - focusSince) / 120.0f;
      const float progress = std::min(1.0f, elapsed);
      focusOpacity = 1.0f - (1.0f - progress) * (1.0f - progress);
    }
    if (screen == Screen::Home) {
      // The shelf eases towards the column that keeps the selection on screen,
      // so a card sliding past never jumps.
      const float rowTarget =
          ui::homeRowTarget(selectedGame, ui::homeSlotCount(gameLibrary));
      // Coming back from another screen should show the shelf where it belongs
      // instead of sliding in from the start.
      if (!homeRowSettled) {
        homeRow = rowTarget;
        homeRowSettled = true;
      }
      homeRow += (rowTarget - homeRow) * 0.35f;
      if (std::abs(rowTarget - homeRow) < 0.002f)
        homeRow = rowTarget;
      if (homeRow != rowTarget)
        menuDirty = true;
    } else {
      homeRowSettled = false;
    }
    if (screen == Screen::More) {
      // Same easing as the shelf: the grid only moves a row at a time, and it
      // stops short of scrolling past the last full page.
      const ui::MoreGrid grid = ui::moreGrid();
      const int columns = std::max(1, grid.columns);
      const int rows = std::max(1, grid.rows);
      // A page is a block of rows: the grid only travels when the cursor
      // leaves the block, and it then slides exactly one block.
      const float rowTarget =
          static_cast<float>(((moreCursor / columns) / rows) * rows);
      if (!moreRowSettled) {
        moreRow = rowTarget;
        moreRowSettled = true;
      }
      moreRow += (rowTarget - moreRow) * 0.35f;
      if (std::abs(rowTarget - moreRow) < 0.002f)
        moreRow = rowTarget;
      if (moreRow != rowTarget)
        menuDirty = true;
    } else {
      moreRowSettled = false;
    }
    // The highlighted game is the one being looked at, so its art jumps the
    // queue; the shelf's left-to-right order fills in after it.
    if (screen == Screen::Home || screen == Screen::More ||
        selectedEntryAvailable()) {
      const auto &shelf = gameLibrary.entries();
      if (selectedGame < static_cast<int>(shelf.size())) {
        const auto index = static_cast<std::size_t>(selectedGame);
        (void)coverCache.cover(renderer, shelf[index]);
      }
    }
    // Downloads and decodes finish here, never inside a draw call.
    coverCache.poll(renderer);
    if (coverCache.takeOfflineNotice())
      showToast(i18n::TextId::CoversOffline, 4000);
    // What a menu frame shows: the art, a toast that is still counting down and
    // a focus ring that is still fading in. Nothing else moves, so when none of
    // those changed the pixels on screen are already right.
    const bool toastActive =
        toastUntil != 0 && SDL_GetTicks64() < toastUntil;
    if (coverCache.revision() != menuCoverRevision ||
        toastActive != menuToastActive || focusOpacity < 1.0f ||
        screenshotRequested)
      menuDirty = true;
    menuCoverRevision = coverCache.revision();
    menuToastActive = toastActive;
    if (screen != Screen::Game && !options.smokeTest() && menuDrawn &&
        !menuDirty) {
      // Skip the draw and the present and let the CPU sleep: a still shelf
      // costs nothing to keep on screen. Twenty milliseconds is short enough
      // that a press still feels instant, long enough to stay off the
      // wake-up treadmill the display refresh would otherwise lock us into.
      SDL_Delay(20);
      continue;
    }
    // The interface draws itself in output pixels, so every frame starts by
    // telling the UI how big the window's framebuffer is.
    int outputWidth = 0;
    int outputHeight = 0;
    if (SDL_GetRendererOutputSize(renderer, &outputWidth, &outputHeight) == 0)
      ui::setOutputSize(outputWidth, outputHeight);
    // Mouse positions arrive in window points, which are not the pixels above
    // when the display scales the window, so the pointer mapping gets both.
    int windowWidth = 0;
    int windowHeight = 0;
    SDL_GetWindowSize(window, &windowWidth, &windowHeight);
    ui::setWindowSize(windowWidth, windowHeight);
    // Nothing paints the bars around the canvas, so clear the whole
    // framebuffer; otherwise a window that is not exactly 16:9 shows whatever
    // the framebuffer held.
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    if (screen == Screen::Game) {
      if (session.runtime()) {
        // Holding the rewind key stops the clock and walks the snapshots
        // backwards; releasing it resumes from the restored point in time.
        if (rewindHeld)
          (void)session.runtime()->rewindStep();
        else
          session.runtime()->update();
        session.runtime()->render(renderer);
        if (gameEntryHintVisible) {
          const Uint64 elapsed = SDL_GetTicks64() - gameEntryHintSince;
          if (ui::gameEntryHintOpacity(elapsed) <= 0)
            gameEntryHintVisible = false;
          else
            ui::drawGameEntryHint(renderer, currentControlHelp().pauseKey, elapsed,
                                  currentLanguage(), ui::accentColor(settings.accent));
        }
      }
    } else if (screen == Screen::Pause) {
      if (session.runtime()) {
        session.runtime()->render(renderer);
        const SDL_Color accent = ui::accentColor(settings.accent);
        if (pauseControlHelp) {
          ui::drawControlHelp(renderer, currentControlHelp(), controlHelpPage,
                              currentLanguage(), accent);
        } else if (pauseCoreOptionsPanel) {
          ui::drawPauseCoreOptionsPanel(renderer, pauseCoreOptionCursor,
                                        pauseCoreOptionScroll,
                                        session.runtime()->coreOptions(),
                                        currentLanguage(), accent);
        } else if (pauseVideoPanel) {
          ui::drawPauseVideoPanel(renderer, pauseVideoRow, pauseVideo,
                                  currentLanguage(), accent);
        } else {
          ui::drawPauseMenu(renderer, session.title(), pauseList, stateSlot,
              stateSlots, pauseFeedback,
                            pauseFeedbackUntil, currentLanguage(), prompts,
                            accent);
        }
      }
    } else if (screen == Screen::Home) {
      ui::drawHome(renderer, selectedGame, toastUntil, toastMessage,
                   settings.startupPage, currentLanguage(), gameLibrary,
                   prompts, homeFocus, homePill, homeRow,
                   focusOpacity, ui::accentColor(settings.accent),
                   &coverCache);
    } else if (screen == Screen::More) {
      ui::drawMoreGames(renderer, gameLibrary, moreOrder, moreCursor, moreRow,
                        currentLanguage(), prompts, focusOpacity,
                        ui::accentColor(settings.accent), &coverCache);
    } else if (screen == Screen::Settings) {
      ui::drawSettings(renderer, settings, settingsPage.category(),
          settingsPage.row(),
                       bindingCapture.has_value(), activeControllerName(),
                       resolvedControllerStyle(), coreRows, prompts,
                       settingsPage.railFocused(), focusOpacity,
                           settingsPage.refreshFocused(),
                           aboutUpdateValue());
    } else if (selectedEntryAvailable()) {
      // The drawer sits over the page it was opened from. The wall opened it
      // too, so the covers stay behind it instead of the shelf reappearing.
      if (managementOrigin == Screen::More) {
        ui::drawMoreGames(renderer, gameLibrary, moreOrder, moreCursor, moreRow,
                          currentLanguage(), prompts, focusOpacity,
                          ui::accentColor(settings.accent), &coverCache,
                          /*showFooter=*/false);
      } else {
        ui::drawHome(renderer, selectedGame, toastUntil, toastMessage,
                     settings.startupPage, currentLanguage(), gameLibrary,
                     prompts, homeFocus, homePill, homeRow,
                     focusOpacity, ui::accentColor(settings.accent), &coverCache,
                     /*showFooter=*/false, /*showPills=*/false);
      }
      ui::drawGameManagementOverlay(
          renderer,
          gameLibrary.entries()[static_cast<std::size_t>(selectedGame)],
          managementList, managementDialog, managementConfirm.choice(),
          saveDataPresent, currentLanguage(), ui::accentColor(settings.accent),
          managementShowsFavorite());
    }

    if (quitConfirm) {
      ui::drawQuitConfirm(renderer, quitDialog.choice(), currentLanguage(),
                          ui::accentColor(settings.accent));
    }

    if ((screen == Screen::Game || screen == Screen::Pause ||
         screen == Screen::Settings) &&
        !bannerMessage.empty() && SDL_GetTicks64() < bannerUntil) {
      const int bannerWidth = ui::textWidth(bannerMessage, 1) + 44;
      const float bannerX =
          (static_cast<float>(ui::kCanvasWidth) - bannerWidth) * 0.5f;
      ui::rounded(renderer, bannerX, 30.0f, static_cast<float>(bannerWidth),
                  44.0f, 22.0f, {8, 16, 31, 230});
      ui::centeredText(renderer, ui::kCanvasWidth / 2, 42, bannerMessage, 1,
                       {255, 255, 255, 255});
    }

#if defined(MRG_ENABLE_SMOKE_TESTS)
    if (options.smokeRom && screen == Screen::Game && !smokeRomCaptured && ++smokeRomFrames >= 3) {
      captureFrame(renderer, "emulator-screenshot.bmp");
      smokeRomCaptured = true;
    }
    else if (options.smokeHome && screen == Screen::Home) {
      // Two shots: the row on its own, then the footer with a focused button,
      // so the smoke test covers the focus ring as well as the layout.
      // Each shot waits for the focus fade to finish, otherwise the ring in the
      // capture would be caught half transparent.
      if (focusOpacity < 1.0f) {
        // still fading
      } else if (!smokeHomePills) {
        captureFrame(renderer, "launcher-screenshot.bmp");
        smokeHomePills = true;
        homeFocus = ui::HomeFocus::Pills;
        homePill = 1;
      } else if (!smokeHomeMore) {
        captureFrame(renderer, "home-pills-screenshot.bmp");
        smokeHomeMore = true;
        homeFocus = ui::HomeFocus::Cards;
        homePill = 1;
        selectedGame = std::max(0, ui::homeMoreSlot(gameLibrary));
        moreOrder = ui::alphabeticalOrder(gameLibrary);
        moreCursor = 0;
        screen = Screen::More;
      } else if (!smokeHomeQuit) {
        quitConfirm = true;
        quitDialog.reset();
        smokeHomeQuit = true;
      } else {
        // Finish only after the dialog frame has actually been captured.
        captureFrame(renderer, "home-quit-screenshot.bmp");
        quitConfirm = false;
        smokeHomeDone = true;
      }
    }
    else if (options.smokeHome && screen == Screen::More) {
      // The wall is one more shot: it waits for the ring to settle, then
      // returns to the shelf so the quit dialog is captured over it.
      if (!smokeHomeMoreCaptured) {
        if (focusOpacity >= 1.0f) {
          captureFrame(renderer, "more-screenshot.bmp");
          smokeHomeMoreCaptured = true;
        }
      } else if (!smokeHomeDone) {
        smokeHomeQuit = true;
        screen = Screen::Home;
        quitConfirm = true;
        quitDialog.reset();
      }
    }
    else if (options.smokeSettings && screen == Screen::Settings) {
      // Wait for the entry animation to settle before capturing, then switch
      // to the display page so the video options are covered too.
      const Uint64 elapsed = SDL_GetTicks64() - smokeSettingsStart;
      if (!smokeSettingsGeneral && elapsed >= 600) {
        captureFrame(renderer, "settings-screenshot.bmp");
        smokeSettingsGeneral = true;
      } else if (smokeSettingsGeneral && !smokeSettingsDisplay &&
                 elapsed >= 1200) {
        captureFrame(renderer, "settings-display-screenshot.bmp");
        smokeSettingsDisplay = true;
        settingsPage.select(2, 1);
      } else if (smokeSettingsDisplay && !smokeSettingsAudio &&
                 elapsed >= 1800) {
        captureFrame(renderer, "settings-audio-screenshot.bmp");
        smokeSettingsAudio = true;
        // The controller page is the densest one: two columns of bindings.
        settingsPage.select(3, 4);
      } else if (smokeSettingsAudio && !smokeSettingsController &&
                 elapsed >= 2400) {
        captureFrame(renderer, "settings-controller-screenshot.bmp");
        smokeSettingsController = true;
        // The library page is the one page with an action row, so the capture
        // lands on the scan rather than the folder report above it.
        settingsPage.select(4, 1);
      } else if (smokeSettingsController && !smokeSettingsLibrary &&
                 elapsed >= 3000) {
        captureFrame(renderer, "settings-library-screenshot.bmp");
        smokeSettingsLibrary = true;
        settingsPage.select(5, 0);
        refreshCoreRows();
      } else if (smokeSettingsLibrary && !smokeSettingsCores &&
                 elapsed >= 3400) {
        captureFrame(renderer, "settings-cores-screenshot.bmp");
        smokeSettingsCores = true;
        settingsPage.select(6, 0);
      } else if (smokeSettingsCores && !smokeSettingsTheme && elapsed >= 3800) {
        captureFrame(renderer, "settings-theme-screenshot.bmp");
        smokeSettingsTheme = true;
        settingsPage.select(7, 0);
      } else if (smokeSettingsTheme && !smokeSettingsAbout &&
                 elapsed >= 4200) {
        captureFrame(renderer, "settings-about-screenshot.bmp");
        smokeSettingsAbout = true;
      }
    }
    else if (options.smokeManagement && screen == Screen::Management)
      captureFrame(renderer, "management-screenshot.bmp");
    else if (options.smokePause && screen == Screen::Pause) {
      if (!smokePauseCard && !pauseVideoPanel) {
        captureFrame(renderer, "pause-screenshot.bmp");
        if (options.smokeScreenshot)
          screenshotRequested = true;
        smokePauseCard = true;
        // The display panel lives behind the pause card, so the same run
        // proves both screens render.
        pauseList.focus(4);
        executePauseAction();
      } else if (smokePauseCard && pauseVideoPanel) {
        captureFrame(renderer, "pause-display-screenshot.bmp");
        smokePauseVideo = true;
        // The options panel sits behind the same action, so the run proves
        // both cards render.
        pauseVideoPanel = false;
        pauseList.focus(5);
        executePauseAction();
      } else if (smokePauseVideo && pauseCoreOptionsPanel) {
        captureFrame(renderer, "pause-options-screenshot.bmp");
        smokePauseCoreOptions = true;
        pauseCoreOptionsPanel = false;
        pauseList.focus(ui::kPauseControlHelpAction);
        executePauseAction();
      } else if (smokePauseCoreOptions && pauseControlHelp) {
        captureFrame(renderer, "pause-controls-screenshot.bmp");
        smokePauseControls = true;
      }
    }
#endif
    if (screenshotRequested) {
      screenshotRequested = false;
      (void)saveScreenshot();
    }
    SDL_RenderPresent(renderer);
    menuDrawn = true;
#if defined(MRG_ENABLE_SMOKE_TESTS)
    if (options.smokeTest() &&
        (!options.smokeSettings || smokeSettingsAbout) &&
        (!options.smokeHome || smokeHomeDone) &&
        (!options.smokePause ||
         smokePauseControls || screen != Screen::Pause) &&
        (!options.smokeRom || smokeRomCaptured))
      running = false;
    else
#endif
    if (screen == Screen::Game) {
      // The runtime owns the game frame clock; this only yields the CPU.
      SDL_Delay(1);
    } else {
      // A stall -- a core loading, a screenshot -- restarts the cadence
      // instead of bursting through the frames that were missed.
      const Uint64 now = SDL_GetTicks64();
      if (nextMenuFrame == 0 || now + 100 < nextMenuFrame)
        nextMenuFrame = now;
      if (nextMenuFrame > now)
        SDL_Delay(static_cast<Uint32>(nextMenuFrame - now));
      nextMenuFrame += menuFrameMs;
    }
  }

  coreManager.finishInstall();
  finishSession();
  if (settings.rememberSelection)
    settings.selectedGame = selectedGame;
  if (options.languageOverride < 0)
    saveSettings(settings);
  if (controller != nullptr)
    SDL_GameControllerClose(controller);
  if (controller2 != nullptr)
    SDL_GameControllerClose(controller2);
#if defined(MRG_PLATFORM_TRIMUI)
  if (caseLit)
    caseLeds.restore();
  if (brickJoystick != nullptr)
    SDL_JoystickClose(brickJoystick);
#endif
  clearStateSlots();
  // Cached textures belong to this renderer, so drop them first.
  coverCache.shutdown();
  ui::shutdownTextRenderer();
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();
  return startupRomFailed ? 1 : 0;
}

} // namespace launcher

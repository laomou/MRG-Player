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
#include "config/AppPaths.hpp"
#include "config/DataLayout.hpp"
#include "config/InputBindings.hpp"
#include "config/Settings.hpp"
#include "i18n/Localization.hpp"
#include "input/BrickInput.hpp"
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
#include "ui/GameManagementScreen.hpp"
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
  if (!options.smokeTest() && gameLibrary.entries().empty()) {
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
  bool settingsRailFocus = true;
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
  int settingCategory = 0;
  int settingRow = 0;
  // The core page's refresh button is reached by pressing up from the first
  // row; while it holds the keys the rows draw no focus ring.
  bool coreRefreshFocused = false;
  enum class SettingsNav { Up, Down, Left, Right, Confirm, Cancel };
  enum class SettingsRepeatSource { None, Keyboard, ControllerButton, ControllerAxis };
  struct SettingsRepeatState {
    SettingsRepeatSource source = SettingsRepeatSource::None;
    int code = 0;
    SettingsNav nav = SettingsNav::Up;
    bool adjust = false;
    Uint64 next = 0;
  };
  // Menus repeat a held direction after a short delay, then at a steady rate.
  // Keeping the timer here covers pads that report a d-pad press only once and
  // sticks that do not keep sending motion events while they are held.
  constexpr Uint64 kSettingsRepeatDelayMs = 350;
  constexpr Uint64 kSettingsRepeatIntervalMs = 90;
  SettingsRepeatState settingsRepeat;
  auto clearSettingsRepeat = [&] { settingsRepeat = SettingsRepeatState{}; };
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
  int quitChoice = 0;
  int managementAction = 0;
  int confirmationChoice = 0;
  ui::ManagementDialog managementDialog = ui::ManagementDialog::Menu;
  bool saveDataPresent = false;
  int pauseAction = 0;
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
  bool settingsKeyboardLayout = keyboardPrompts();
  auto syncSettingsLayout = [&] {
    const bool keyboard = keyboardPrompts();
    if (keyboard != settingsKeyboardLayout) {
      settingRow = ui::remapSettingRow(settingCategory, settingRow,
                                       settingsKeyboardLayout, keyboard);
      settingsKeyboardLayout = keyboard;
    }
  };
  auto currentSetting = [&] {
    syncSettingsLayout();
    return ui::settingAt(settingCategory,
                         coreRefreshFocused ? ui::kSettingsRefreshControlId
                                            : settingRow,
                         settingsKeyboardLayout);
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
    clearSettingsRepeat();
    refreshCoreRows();
    coreRefreshFocused = false;
    settingsRailFocus = true;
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
  // wall instead of starting a ROM. The wall is ordered by when a game was
  // last played, so its cursor needs the order it was built from.
  auto enterMoreGames = [&] {
    moreOrder = ui::recentOrder(gameLibrary);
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
    moreOrder = ui::recentOrder(gameLibrary);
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
    if (options.directGame) {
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
    pauseAction = 0;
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
    quitChoice = 0;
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
  auto triggerUpdate = [&] {
    util::Updater::Paths paths;
    paths.pakDirectory = currentPakDirectory();
    paths.workDirectory = config::dataSubdirectory("update", "");
    const std::string bundle = config::certificateBundlePath();
    const bool insecure = bundle.empty();
    switch (updateStatus.phase) {
    case util::UpdatePhase::Available:
      if (!updater.startInstall(bundle, insecure))
        showBanner("The update did not start", 3000);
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
        showBanner("The check did not start", 3000);
      break;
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
  // Focus order of the settings page comes from ui::settingsControls: the
  // category rail is one column, the rows of the current page the other, and
  // the core page's refresh button is the first entry of the row column. The
  // keyboard and the pad both drive this one implementation, so the button
  // needs no special case and the two devices cannot drift apart.
  auto currentSettingsControls = [&] {
    syncSettingsLayout();
    ui::FocusGrid grid =
        ui::settingsControls(settingCategory, keyboardPrompts());
    grid.list(0).focusIndex(settingCategory);
    // Ids, not indices: the core page's refresh button occupies the first slot,
    // so the platform rows sit one place further down, and the controller page
    // keeps each binding in the lane it is drawn in.
    const int wanted =
        coreRefreshFocused ? ui::kSettingsRefreshControlId : settingRow;
    int column = 1;
    int slot = grid.list(column).indexOfId(wanted);
    if (slot < 0 && grid.listCount() > 2) {
      column = 2;
      slot = grid.list(column).indexOfId(wanted);
    }
    if (slot >= 0)
      grid.list(column).focusIndex(slot);
    (void)grid.focusList(settingsRailFocus ? 0 : column);
    return grid;
  };
  auto adoptSettingsControls = [&](const ui::FocusGrid &grid) {
    settingsRailFocus = grid.listIndex() == 0;
    if (settingsRailFocus) {
      const int category = grid.list(0).focusedId();
      if (category >= 0 && category != settingCategory) {
        settingCategory = category;
        settingRow = 0;
        coreRefreshFocused = false;
        if (settingCategory == 5)
          refreshCoreRows();
      } else {
        // Crossing to the rail gives up the button but keeps the row, so
        // coming back lands where the player left off.
        coreRefreshFocused = false;
      }
      return;
    }
    const int id = grid.list(grid.listIndex()).focusedId();
    if (id == ui::kSettingsRefreshControlId) {
      coreRefreshFocused = true;
    } else if (id >= 0) {
      coreRefreshFocused = false;
      settingRow = id;
    }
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
    return ui::settingsFooterHints(settingCategory, settingRow, coreRows,
                                   coreRefreshFocused, currentLanguage(),
                                   currentPrompts());
  };
  auto settingsNavigate = [&](SettingsNav nav) {
    if (nav == SettingsNav::Confirm || nav == SettingsNav::Cancel)
      clearSettingsRepeat();
    ui::FocusGrid grid = currentSettingsControls();
    if (nav == SettingsNav::Cancel) {
      bindingCapture.reset();
      if (grid.listIndex() == 0) {
        screen = Screen::Home;
        return;
      }
      (void)grid.focusList(0);
      adoptSettingsControls(grid);
      return;
    }
    if (nav == SettingsNav::Left || nav == SettingsNav::Right) {
      (void)grid.moveHorizontal(nav == SettingsNav::Left ? -1 : 1);
      adoptSettingsControls(grid);
      return;
    }
    if (nav == SettingsNav::Up || nav == SettingsNav::Down) {
      const int direction = nav == SettingsNav::Up ? -1 : 1;
      if (grid.listIndex() == 0) {
        (void)grid.list(0).move(direction);
        adoptSettingsControls(grid);
        return;
      }
      if (grid.moveVertical(direction))
        adoptSettingsControls(grid);
      return;
    }
    if (grid.listIndex() == 0) {
      (void)grid.focusList(1);
      adoptSettingsControls(grid);
      return;
    }
    activateSettingsRow();
  };
  auto beginSettingsRepeat = [&](SettingsRepeatSource source, int code,
                                 SettingsNav nav, bool adjust) {
    if (screen != Screen::Settings || quitConfirm || bindingCapture) {
      clearSettingsRepeat();
      return;
    }
    if (settingsRepeat.source == source && settingsRepeat.code == code)
      return;
    settingsRepeat.source = source;
    settingsRepeat.code = code;
    settingsRepeat.nav = nav;
    settingsRepeat.adjust = adjust;
    settingsRepeat.next = SDL_GetTicks64() + kSettingsRepeatDelayMs;
    if (adjust)
      applySetting(nav == SettingsNav::Left ? -1 : 1);
    else
      settingsNavigate(nav);
  };
  auto stopSettingsRepeat = [&](SettingsRepeatSource source, int code) {
    if (settingsRepeat.source == source && settingsRepeat.code == code)
      clearSettingsRepeat();
  };
  auto updateSettingsRepeat = [&] {
    if (settingsRepeat.source == SettingsRepeatSource::None)
      return false;
    if (screen != Screen::Settings || quitConfirm || bindingCapture) {
      clearSettingsRepeat();
      return false;
    }
    const Uint64 now = SDL_GetTicks64();
    if (now < settingsRepeat.next)
      return false;
    if (settingsRepeat.adjust)
      applySetting(settingsRepeat.nav == SettingsNav::Left ? -1 : 1);
    else
      settingsNavigate(settingsRepeat.nav);
    settingsRepeat.next = now + kSettingsRepeatIntervalMs;
    return true;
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
    pauseCoreOptionCursor = (pauseCoreOptionCursor + direction + total) % total;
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
  auto executePauseAction = [&] {
    if (!session.runtime())
      return;
    if (pauseAction == 0) {
      resumeGame();
      return;
    }
    if (pauseAction == 3) {
      session.runtime()->setFastForward(false);
      session.runtime()->reset();
      resumeGame();
      return;
    }
    if (pauseAction == 4) {
      openPauseVideoPanel();
      return;
    }
    if (pauseAction == 5) {
      openPauseCoreOptionsPanel();
      return;
    }
    if (pauseAction == ui::kPauseControlHelpAction) {
      pauseControlHelp = true;
      controlHelpPage = 0;
      return;
    }
    if (pauseAction == ui::kPauseReturnHomeAction) {
      leaveGame();
      return;
    }
    std::string stateError;
    const runtime::StateStatus status =
        pauseAction == 1 ? session.runtime()->saveState(stateSlot, stateError)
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
  auto openManagement = [&](ui::ManagementDialog initialDialog,
                            Screen origin = Screen::Home) {
    if (!selectedEntryAvailable())
      return false;
    managementAction = 0;
    confirmationChoice = 0;
    managementDialog = initialDialog;
    managementOrigin = origin;
    refreshSaveStatus();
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
  // The drawer speaks for the page it covers. The shelf drops the favourite
  // row, because favourites only order the library, so its rows map to the
  // last three actions.
  auto managementShowsFavorite = [&] {
    return managementOrigin != Screen::Home;
  };
  auto managementRowCount = [&] {
    return managementShowsFavorite() ? ui::kManagementActionCount
                                     : ui::kManagementShelfActionCount;
  };
  auto managementRowAction = [&](int row) {
    return row + (ui::kManagementActionCount - managementRowCount());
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
    switch (managementRowAction(managementAction)) {
    case 2:
      confirmationChoice = 0;
      managementDialog = ui::ManagementDialog::ConfirmRemoveRom;
      break;
    case 3:
      if (!saveDataPresent) {
        showToast(i18n::TextId::NoSaveData);
      } else {
        confirmationChoice = 0;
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
    if (confirmationChoice == 0) {
      managementDialog = ui::ManagementDialog::Menu;
      return;
    }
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
  } else if (!options.romPath.empty() && !options.directGame) {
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

  // A ROM on the command line is the whole session: the stock desktop starts an
  // emulator with the ROM the player picked, so the entry comes from that path
  // instead of the scanned library, and the library screen never opens. The
  // platform is read from the path, so a card folder such as Roms/FC decides it
  // exactly as it does for an import.
  if (options.directGame && !options.romPath.empty()) {
    const game::GamePlatform startupPlatform =
        game::detectPlatform(options.romPath);
    std::error_code romError;
    if (!std::filesystem::is_regular_file(paths::fromUtf8(options.romPath),
                                          romError)) {
      std::fprintf(stderr, "Cannot open ROM: %s\n", options.romPath.c_str());
      startupRomFailed = true;
      running = false;
    } else {
      // The content id matches what an import would hand out, so the same card
      // ROM keeps its saves and play time whichever way it is started.
      std::string startupId =
          library::contentIdForPath(options.romPath, startupPlatform);
      if (startupId.empty())
        startupId = paths::toUtf8(paths::fromUtf8(options.romPath).stem());
      const library::GameEntry startupGame{
          std::move(startupId), library::titleForPath(options.romPath),
          options.romPath, startupPlatform};
      startupRomFailed = !startGame(startupGame);
      if (startupRomFailed)
        running = false;
    }
  }

  // The launcher can start on either screen, so the installer page is filled
  // once here as well.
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

  // How long a tilt has to be held before the selection steps again, and how
  // often it steps after that. The tilt itself already stepped once, through
  // the button or axis event it produced.
  constexpr Uint64 kHeldMoveDelayMs = 320;
  constexpr Uint64 kHeldMoveRepeatMs = 150;

  // Where the left stick points right now. Axis events stop arriving the moment
  // its value settles, so a held stick can only be seen by asking for it.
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
      confirmationChoice = direction > 0 ? 1 : 0;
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

      if (event.type == SDL_QUIT) {
        if (quitConfirm) {
          running = false;
        } else {
          quitConfirm = true;
          quitChoice = 0;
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
        if (settingsRepeat.source == SettingsRepeatSource::ControllerButton ||
            settingsRepeat.source == SettingsRepeatSource::ControllerAxis)
          clearSettingsRepeat();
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
        if (settingsRepeat.source == SettingsRepeatSource::ControllerButton ||
            settingsRepeat.source == SettingsRepeatSource::ControllerAxis)
          clearSettingsRepeat();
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
        clearSettingsRepeat();
      }

      // The quit dialog is modal: it takes every event from every device, and
      // nothing below this point sees one. Keeping it here, ahead of the game
      // and pause branches, is what stops a click from answering the dialog and
      // then acting on the screen behind it.
      if (quitConfirm) {
        // The dialog owns the presses, but releases still belong to the game:
        // a button held when the dialog opened must not stay pressed after it
        // closes, and the game keeps running underneath the dialog.
        if (session.runtime() && (event.type == SDL_KEYUP ||
                              event.type == SDL_CONTROLLERBUTTONUP ||
                              event.type == SDL_CONTROLLERAXISMOTION)) {
          session.runtime()->handleEvent(event);
        }
        if (event.type == SDL_KEYDOWN && event.key.repeat == 0) {
          const SDL_Keycode key = event.key.keysym.sym;
          if (key == SDLK_LEFT || key == SDLK_RIGHT || key == SDLK_UP ||
              key == SDLK_DOWN) {
            quitChoice = 1 - quitChoice;
          } else if (key == SDLK_RETURN || key == SDLK_SPACE) {
            if (quitChoice == 1)
              running = false;
            else
              quitConfirm = false;
          } else if (key == SDLK_ESCAPE || key == SDLK_b) {
            quitConfirm = false;
          }
        } else if (event.type == SDL_CONTROLLERBUTTONDOWN) {
          if (event.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_LEFT ||
              event.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT ||
              event.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_UP ||
              event.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_DOWN) {
            quitChoice = 1 - quitChoice;
          } else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_A) {
            if (quitChoice == 1)
              running = false;
            else
              quitConfirm = false;
          } else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_B ||
                     event.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) {
            quitConfirm = false;
          }
        } else if (event.type == SDL_MOUSEMOTION ||
                   event.type == SDL_MOUSEBUTTONDOWN) {
          const bool motion = event.type == SDL_MOUSEMOTION;
          float x = 0.0f;
          float y = 0.0f;
          ui::windowToCanvas(
              motion ? static_cast<float>(event.motion.x)
                     : static_cast<float>(event.button.x),
              motion ? static_cast<float>(event.motion.y)
                     : static_cast<float>(event.button.y),
              x, y);
          const int choice = ui::quitConfirmChoiceAt(x, y);
          if (motion) {
            if (choice >= 0)
              quitChoice = choice;
          } else if (event.button.button == SDL_BUTTON_RIGHT) {
            quitConfirm = false;
          } else if (event.button.button == SDL_BUTTON_LEFT && choice >= 0) {
            quitChoice = choice;
            if (choice == 1)
              running = false;
            else
              quitConfirm = false;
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
          controlHelpPage = (std::clamp(controlHelpPage, 0, pages - 1) +
                             ui::controlHelpPageStep(event) + pages) % pages;
        }
        continue;
      }

      if (screen == Screen::Pause && pauseCoreOptionsPanel) {
        if (event.type == SDL_KEYDOWN && event.key.repeat == 0) {
          const SDL_Keycode key = event.key.keysym.sym;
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
        } else if (event.type == SDL_CONTROLLERBUTTONDOWN) {
          const Uint8 button = event.cbutton.button;
          if (button == SDL_CONTROLLER_BUTTON_B ||
              button == SDL_CONTROLLER_BUTTON_BACK)
            closePauseCoreOptionsPanel();
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_UP)
            movePauseCoreOption(-1);
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_DOWN)
            movePauseCoreOption(1);
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_LEFT)
            changePauseCoreOption(-1);
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT)
            changePauseCoreOption(1);
          else if (button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER)
            resetPauseCoreOptions();
          else if (button == SDL_CONTROLLER_BUTTON_A)
            changePauseCoreOption(1);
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
        if (event.type == SDL_KEYDOWN && event.key.repeat == 0) {
          const SDL_Keycode key = event.key.keysym.sym;
          if (key == SDLK_ESCAPE || key == SDLK_b)
            closePauseVideoPanel();
          else if (key == SDLK_UP)
            pauseVideoRow = (pauseVideoRow - 1 + ui::kPauseVideoRowCount) %
                            ui::kPauseVideoRowCount;
          else if (key == SDLK_DOWN)
            pauseVideoRow = (pauseVideoRow + 1) % ui::kPauseVideoRowCount;
          else if (key == SDLK_LEFT)
            adjustPauseVideo(pauseVideoRow, -1);
          else if (key == SDLK_RIGHT)
            adjustPauseVideo(pauseVideoRow, 1);
          else if (key == SDLK_RETURN || key == SDLK_SPACE)
            activatePauseVideoRow();
        } else if (event.type == SDL_CONTROLLERBUTTONDOWN) {
          const Uint8 button = event.cbutton.button;
          if (button == SDL_CONTROLLER_BUTTON_B ||
              button == SDL_CONTROLLER_BUTTON_BACK)
            closePauseVideoPanel();
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_UP)
            pauseVideoRow = (pauseVideoRow - 1 + ui::kPauseVideoRowCount) %
                            ui::kPauseVideoRowCount;
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_DOWN)
            pauseVideoRow = (pauseVideoRow + 1) % ui::kPauseVideoRowCount;
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_LEFT)
            adjustPauseVideo(pauseVideoRow, -1);
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT)
            adjustPauseVideo(pauseVideoRow, 1);
          else if (button == SDL_CONTROLLER_BUTTON_A)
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
            pauseAction = (pauseAction - 1 + ui::kPauseActionCount) %
                          ui::kPauseActionCount;
          else if (key == SDLK_DOWN)
            pauseAction = (pauseAction + 1) % ui::kPauseActionCount;
          else if (key == SDLK_LEFT)
            stateSlot =
                (stateSlot - 1 + ui::kStateSlotCount) % ui::kStateSlotCount;
          else if (key == SDLK_RIGHT)
            stateSlot = (stateSlot + 1) % ui::kStateSlotCount;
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
            pauseAction = (pauseAction - 1 + ui::kPauseActionCount) %
                          ui::kPauseActionCount;
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_DOWN)
            pauseAction = (pauseAction + 1) % ui::kPauseActionCount;
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_LEFT)
            stateSlot =
                (stateSlot - 1 + ui::kStateSlotCount) % ui::kStateSlotCount;
          else if (button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT)
            stateSlot = (stateSlot + 1) % ui::kStateSlotCount;
          else if (button == SDL_CONTROLLER_BUTTON_A)
            executePauseAction();
        } else if (event.type == SDL_CONTROLLERAXISMOTION &&
                   SDL_GetTicks64() - lastAxisMove > 240) {
          const int direction = event.caxis.value < -22000
                                    ? -1
                                    : (event.caxis.value > 22000 ? 1 : 0);
          if (direction != 0 && event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) {
            stateSlot = (stateSlot + direction + ui::kStateSlotCount) %
                        ui::kStateSlotCount;
            lastAxisMove = SDL_GetTicks64();
          } else if (direction != 0 &&
                     event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
            pauseAction = (pauseAction + direction + ui::kPauseActionCount) %
                          ui::kPauseActionCount;
            lastAxisMove = SDL_GetTicks64();
          }
        } else if (event.type == SDL_MOUSEBUTTONDOWN) {
          float x = 0.0f;
          float y = 0.0f;
          ui::windowToCanvas(event.button.x, event.button.y, x, y);
          if (event.button.button == SDL_BUTTON_RIGHT) {
            resumeGame();
          } else if (event.button.button == SDL_BUTTON_LEFT) {
            const int action = ui::pauseActionAt(x, y);
            if (action >= 0) {
              pauseAction = action;
              executePauseAction();
            } else {
              const int slot = ui::pauseSlotAt(x, y);
              if (slot >= 0 && slot < ui::kStateSlotCount)
                stateSlot = slot;
            }
          }
        } else if (event.type == SDL_MOUSEWHEEL && event.wheel.y != 0) {
          const int direction = event.wheel.y < 0 ? 1 : -1;
          pauseAction = (pauseAction + direction + ui::kPauseActionCount) %
                        ui::kPauseActionCount;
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
          if (key != SDLK_LEFT && key != SDLK_RIGHT && key != SDLK_UP &&
              key != SDLK_DOWN)
            clearSettingsRepeat();
          if (key == SDLK_r && settingCategory == 3 && !settingsRailFocus) {
            settings.input = config::defaultInputBindings();
            if (session.runtime())
              session.runtime()->setInputBindings(settings.input);
            saveSettings(settings);
          } else if (key == SDLK_r && settingCategory == 5 &&
                     !settingsRailFocus) {
            refreshCoreRows();
          } else if (key == SDLK_ESCAPE || key == SDLK_b) {
            settingsNavigate(SettingsNav::Cancel);
          } else if (key == SDLK_LEFT) {
            beginSettingsRepeat(SettingsRepeatSource::Keyboard, key,
                                SettingsNav::Left, false);
          } else if (key == SDLK_RIGHT) {
            beginSettingsRepeat(SettingsRepeatSource::Keyboard, key,
                                SettingsNav::Right, false);
          } else if (key == SDLK_UP) {
            beginSettingsRepeat(SettingsRepeatSource::Keyboard, key,
                                SettingsNav::Up, false);
          } else if (key == SDLK_DOWN) {
            beginSettingsRepeat(SettingsRepeatSource::Keyboard, key,
                                SettingsNav::Down, false);
          } else if (key == SDLK_RETURN || key == SDLK_SPACE) {
            settingsNavigate(SettingsNav::Confirm);
          }
        } else if (managementDialog == ui::ManagementDialog::Menu) {
          // The drawer goes back to whatever opened it, so the wall keeps its
          // cursor instead of dropping the player on the shelf.
          if (key == SDLK_ESCAPE || key == SDLK_b)
            leaveManagement();
          else if (key == SDLK_UP)
            managementAction =
                (managementAction - 1 + managementRowCount()) %
                managementRowCount();
          else if (key == SDLK_DOWN)
            managementAction =
                (managementAction + 1) % managementRowCount();
          else if (key == SDLK_RETURN || key == SDLK_SPACE)
            executeManagementAction();
          else if (key == SDLK_DELETE) {
            confirmationChoice = 0;
            managementDialog = ui::ManagementDialog::ConfirmRemoveRom;
          }
        } else if (managementDialog == ui::ManagementDialog::Info) {
          if (key == SDLK_ESCAPE || key == SDLK_b || key == SDLK_RETURN ||
              key == SDLK_SPACE)
            managementDialog = ui::ManagementDialog::Menu;
        } else {
          if (key == SDLK_ESCAPE || key == SDLK_b)
            managementDialog = ui::ManagementDialog::Menu;
          else if (key == SDLK_LEFT || key == SDLK_RIGHT || key == SDLK_UP ||
                   key == SDLK_DOWN)
            confirmationChoice = 1 - confirmationChoice;
          else if (key == SDLK_RETURN || key == SDLK_SPACE)
            confirmManagementAction();
        }
        break;
      }
      case SDL_KEYUP:
        stopSettingsRepeat(
            SettingsRepeatSource::Keyboard,
            config::launcherMenuKey(settings.input, event.key.keysym.sym));
        break;
      case SDL_MOUSEBUTTONDOWN: {
        clearSettingsRepeat();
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
            const int action =
                ui::managementActionAt(x, y, managementShowsFavorite());
            if (action >= 0) {
              managementAction = action;
              executeManagementAction();
            }
          } else if (event.button.button == SDL_BUTTON_LEFT &&
                     managementDialog == ui::ManagementDialog::Info) {
            if (ui::managementInfoBackAt(x, y))
              managementDialog = ui::ManagementDialog::Menu;
          } else if (event.button.button == SDL_BUTTON_LEFT) {
            const int choice = ui::confirmationChoiceAt(x, y);
            if (choice >= 0) {
              confirmationChoice = choice;
              confirmManagementAction();
            }
          }
        } else if (ui::settingsFooterAt(x, y, settingsFooter()) >= 0) {
          // The strip never takes focus, so a click runs the entry on the spot
          // instead of parking the keys on it.
          if (ui::settingsFooterAt(x, y, settingsFooter()) == 0)
            screen = Screen::Home;
          else
            activateSettingsRow();
        } else if (ui::settingsCategoryAt(x, y) >= 0) {
          const int clickedCategory = ui::settingsCategoryAt(x, y);
          settingCategory = clickedCategory;
          settingRow = 0;
          coreRefreshFocused = false;
          settingsRailFocus = false;
          if (clickedCategory == 5)
            refreshCoreRows();
        } else if (settingCategory == 5 && ui::coreRefreshAt(x, y)) {
          // Clicking the button parks the cursor on it, so a following Enter
          // repeats the refresh instead of opening the platform below.
          coreRefreshFocused = true;
          settingsRailFocus = false;
          refreshCoreRows();
        } else {
          const int clickedRow =
              ui::settingsRowAt(settingCategory, x, y, keyboardPrompts());
          if (clickedRow >= 0) {
            settingRow = clickedRow;
            coreRefreshFocused = false;
            settingsRailFocus = false;
            if (ui::settingCore(currentSetting())) {
              // Selecting a core never starts a download behind the player.
              if (event.button.clicks >= 2)
                activateSettingsRow();
            } else {
              activateSettingsRow();
            }
          }
        }
        break;
      }
      case SDL_MOUSEWHEEL:
        clearSettingsRepeat();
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
          managementAction =
              (managementAction + direction + managementRowCount()) %
              managementRowCount();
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
          if (button != SDL_CONTROLLER_BUTTON_DPAD_LEFT &&
              button != SDL_CONTROLLER_BUTTON_DPAD_RIGHT &&
              button != SDL_CONTROLLER_BUTTON_DPAD_UP &&
              button != SDL_CONTROLLER_BUTTON_DPAD_DOWN)
            clearSettingsRepeat();
          if (button == SDL_CONTROLLER_BUTTON_B ||
              event.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) {
            settingsNavigate(SettingsNav::Cancel);
          } else if (button == SDL_CONTROLLER_BUTTON_DPAD_LEFT) {
            beginSettingsRepeat(SettingsRepeatSource::ControllerButton, button,
                                SettingsNav::Left, false);
          } else if (button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT) {
            beginSettingsRepeat(SettingsRepeatSource::ControllerButton, button,
                                SettingsNav::Right, false);
          } else if (button == SDL_CONTROLLER_BUTTON_DPAD_UP) {
            beginSettingsRepeat(SettingsRepeatSource::ControllerButton, button,
                                SettingsNav::Up, false);
          } else if (button == SDL_CONTROLLER_BUTTON_DPAD_DOWN) {
            beginSettingsRepeat(SettingsRepeatSource::ControllerButton, button,
                                SettingsNav::Down, false);
          } else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_A) {
            settingsNavigate(SettingsNav::Confirm);
          } else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_Y &&
                     settingCategory == 3 && !settingsRailFocus) {
            settings.input = config::defaultInputBindings();
            if (session.runtime())
              session.runtime()->setInputBindings(settings.input);
            saveSettings(settings);
          }
        } else if (managementDialog == ui::ManagementDialog::Menu) {
          if (event.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_UP)
            managementAction =
                (managementAction - 1 + managementRowCount()) %
                managementRowCount();
          else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_DOWN)
            managementAction =
                (managementAction + 1) % managementRowCount();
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
        } else {
          if (event.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_LEFT ||
              event.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT ||
              event.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_UP ||
              event.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_DOWN)
            confirmationChoice = 1 - confirmationChoice;
          else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_A)
            confirmManagementAction();
          else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_B ||
                   event.cbutton.button == SDL_CONTROLLER_BUTTON_BACK)
            managementDialog = ui::ManagementDialog::Menu;
        }
        break;
      case SDL_CONTROLLERBUTTONUP:
        stopSettingsRepeat(SettingsRepeatSource::ControllerButton,
                           event.cbutton.button);
        break;
      case SDL_CONTROLLERAXISMOTION: {
        if (screen == Screen::Settings && !quitConfirm && !bindingCapture &&
            (event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX ||
             event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY)) {
          const int direction = event.caxis.value < -22000
                                    ? -1
                                    : (event.caxis.value > 22000 ? 1 : 0);
          if (direction == 0) {
            if (settingsRepeat.source == SettingsRepeatSource::ControllerAxis &&
                settingsRepeat.code / 2 == event.caxis.axis)
              clearSettingsRepeat();
            break;
          }
          const int code = event.caxis.axis * 2 + (direction > 0 ? 1 : 0);
          if (event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) {
            beginSettingsRepeat(
                SettingsRepeatSource::ControllerAxis, code,
                direction < 0 ? SettingsNav::Left : SettingsNav::Right, true);
          } else {
            beginSettingsRepeat(
                SettingsRepeatSource::ControllerAxis, code,
                direction < 0 ? SettingsNav::Up : SettingsNav::Down, false);
          }
          lastAxisMove = SDL_GetTicks64();
          break;
        }
        if (SDL_GetTicks64() - lastAxisMove > 240) {
          const int direction = event.caxis.value < -22000
                                    ? -1
                                    : (event.caxis.value > 22000 ? 1 : 0);
          if (direction != 0 && event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) {
            stepMenuFromStick(direction);
            lastAxisMove = SDL_GetTicks64();
            // The frame loop keeps stepping while the stick stays tilted.
            heldMoveDirection = direction;
            nextHeldMove = lastAxisMove + kHeldMoveDelayMs;
          } else if (direction != 0 &&
                     event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
            if (screen == Screen::Settings) {
              settingsNavigate(direction < 0 ? SettingsNav::Up
                                             : SettingsNav::Down);
            } else if (screen == Screen::Management &&
                       managementDialog == ui::ManagementDialog::Menu) {
              managementAction =
                  (managementAction + direction + managementRowCount()) %
                  managementRowCount();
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
    if (updateSettingsRepeat())
      menuDirty = true;

    // Everything the tilt produced has been handled above; a stick that is still
    // held keeps stepping the menu here, because no further axis event arrives.
    if (screen == Screen::Home || screen == Screen::Management) {
      const int stick = menuStickDirection();
      const Uint64 now = SDL_GetTicks64();
      if (stick == 0) {
        heldMoveDirection = 0;
      } else if (stick != heldMoveDirection) {
        heldMoveDirection = stick;
        nextHeldMove = now + kHeldMoveDelayMs;
      } else if (now >= nextHeldMove) {
        stepMenuFromStick(stick);
        nextHeldMove = now + kHeldMoveRepeatMs;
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
                  homePill, selectedGame, settingCategory, settingRow,
                  settingsRailFocus ? 1 : 0, bindingCapture ? 1 : 0, pauseAction,
                  pauseCoreOptionCursor, coreRefreshFocused ? 1 : 0,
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
          ui::drawPauseMenu(renderer, session.title(), options.directGame,
                            pauseAction, stateSlot, stateSlots, pauseFeedback,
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
      ui::drawSettings(renderer, settings, settingCategory, settingRow,
                       bindingCapture.has_value(), activeControllerName(),
                       resolvedControllerStyle(), coreRows, prompts,
                       settingsRailFocus, focusOpacity, coreRefreshFocused);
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
          managementAction, managementDialog, confirmationChoice,
          saveDataPresent, currentLanguage(), ui::accentColor(settings.accent),
          managementShowsFavorite());
    }

    if (quitConfirm) {
      ui::drawQuitConfirm(renderer, quitChoice, currentLanguage(),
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
        moreOrder = ui::recentOrder(gameLibrary);
        moreCursor = 0;
        screen = Screen::More;
      } else if (!smokeHomeQuit) {
        quitConfirm = true;
        quitChoice = 0;
        smokeHomeQuit = true;
      } else if (!smokeHomeDone) {
        // A capture reads the frame that was just presented, so the dialog
        // needs one full frame on screen before the shot is taken.
        smokeHomeDone = true;
      } else {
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
        smokeHomeDone = true;
        smokeHomeQuit = true;
        screen = Screen::Home;
        quitConfirm = true;
        quitChoice = 0;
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
        settingCategory = 2;
        settingRow = 1;
      } else if (smokeSettingsDisplay && !smokeSettingsAudio &&
                 elapsed >= 1800) {
        captureFrame(renderer, "settings-audio-screenshot.bmp");
        smokeSettingsAudio = true;
        // The controller page is the densest one: two columns of bindings.
        settingCategory = 3;
        settingRow = 4;
      } else if (smokeSettingsAudio && !smokeSettingsController &&
                 elapsed >= 2400) {
        captureFrame(renderer, "settings-controller-screenshot.bmp");
        smokeSettingsController = true;
        // The library page is the one page with an action row, so the capture
        // lands on the scan rather than the folder report above it.
        settingCategory = 4;
        settingRow = 1;
      } else if (smokeSettingsController && !smokeSettingsLibrary &&
                 elapsed >= 3000) {
        captureFrame(renderer, "settings-library-screenshot.bmp");
        smokeSettingsLibrary = true;
        settingCategory = 5;
        settingRow = 0;
        refreshCoreRows();
      } else if (smokeSettingsLibrary && !smokeSettingsCores &&
                 elapsed >= 3400) {
        captureFrame(renderer, "settings-cores-screenshot.bmp");
        smokeSettingsCores = true;
        settingCategory = 6;
        settingRow = 0;
      } else if (smokeSettingsCores && !smokeSettingsTheme && elapsed >= 3800) {
        captureFrame(renderer, "settings-theme-screenshot.bmp");
        smokeSettingsTheme = true;
        settingCategory = 7;
        settingRow = 0;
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
        pauseAction = 4;
        executePauseAction();
      } else if (smokePauseCard && pauseVideoPanel) {
        captureFrame(renderer, "pause-display-screenshot.bmp");
        smokePauseVideo = true;
        // The options panel sits behind the same action, so the run proves
        // both cards render.
        pauseVideoPanel = false;
        pauseAction = 5;
        executePauseAction();
      } else if (smokePauseVideo && pauseCoreOptionsPanel) {
        captureFrame(renderer, "pause-options-screenshot.bmp");
        smokePauseCoreOptions = true;
        pauseCoreOptionsPanel = false;
        pauseAction = ui::kPauseControlHelpAction;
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

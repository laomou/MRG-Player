#include "input/SettingsRepeat.hpp"
#include "ui/ActionList.hpp"
#include "ui/Dialog.hpp"
#include "ui/GameManagementScreen.hpp"
#include "ui/PauseMenuScreen.hpp"
#include "ui/SettingsPage.hpp"

#include <array>
#include <cstdlib>
#include <iostream>

namespace {
void check(bool value, const char *message) {
  if (!value) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}
}

void testUiInteractions() {
  using namespace launcher;
  using namespace launcher::ui;
  const LinearLayout rows{{10, 20, 100, 30}, 3, 5, Axis::Vertical};
  ActionList list;
  check(!list.activate() && !list.click(10, 20), "Empty lists do not act");
  list.update(rows, {{10, "One", {}}, {20, "Disabled", {}, false, false},
                     {30, "Three", {}, true}});
  check(list.selectedId() == 10, "Lists focus the first enabled action");
  list.move(1);
  check(list.selectedId() == 30, "Navigation skips disabled actions");
  list.move(1);
  check(list.selectedId() == 30, "Action lists stop at the last action");
  check(!list.click(20, 52) && !list.click(110, 25) && !list.click(20, 60),
        "Gaps, half-open edges and disabled rows cannot act");
  check(list.click(20, 95) == 30, "Pointer activation returns stable IDs");
  list.update(rows, {{30, "Three changed", {}}, {10, "One", {}}}, {}, false);
  check(list.selectedId() == 30 && list.selectedIndex() == 0,
        "Model replacement preserves identity rather than row position");
  list.move(-1);
  check(list.selectedId() == 30, "Clamped lists do not wrap");
  list.update(rows, {{10, "Disabled", {}, false, false}});
  check(!list.activate(), "All-disabled lists have no activation");
  library::GameEntry entry;
  auto shelf = managementActions(entry, false, i18n::Language::English, false);
  check(shelf.activate() == 1, "Hiding Favorite leaves Info's stable ID");
  shelf.move(-1);
  check(shelf.activate() == 1,
        "Up at the first management action stays on Info");
  shelf.move(1);
  shelf.move(1);
  check(shelf.activate() == 3, "Missing saves remain explainable actions");
  shelf.move(1);
  check(shelf.activate() == 3,
        "Down at the last management action stays on Delete Save");
  auto pause = pauseActions(false, i18n::Language::English);
  pause.move(-1);
  check(pause.activate() == 0,
        "Up at the first pause action stays on Resume");
  for (int index = 1; index < kPauseActionCount; ++index)
    pause.move(1);
  check(pause.activate() == kPauseReturnHomeAction,
        "Down walks to the final pause action");
  pause.move(1);
  check(pause.activate() == kPauseReturnHomeAction,
        "Down at the last pause action stays on Return to Library");

  SDL_Event event{};
  for (const SDL_Keycode key : {SDLK_UP, SDLK_DOWN, SDLK_LEFT, SDLK_RIGHT,
                               SDLK_RETURN, SDLK_SPACE, SDLK_ESCAPE, SDLK_b,
                               SDLK_r, SDLK_x}) {
    event.type = SDL_KEYDOWN;
    event.key.keysym.sym = key;
    event.key.repeat = 0;
    check(pausePanelKey(event) == key,
          "Pause panels preserve keyboard keys, including local shortcuts");
    event.key.repeat = 1;
    check(pausePanelKey(event) == SDLK_UNKNOWN,
          "Pause panels ignore OS key repeat");
    event.key.repeat = 0;
    event.type = SDL_KEYUP;
    check(pausePanelKey(event) == SDLK_UNKNOWN,
          "Releasing a key cannot activate a pause panel");
  }
  std::array<SDL_Keycode, SDL_CONTROLLER_BUTTON_MAX> panelKeys{};
  panelKeys[SDL_CONTROLLER_BUTTON_DPAD_UP] = SDLK_UP;
  panelKeys[SDL_CONTROLLER_BUTTON_DPAD_DOWN] = SDLK_DOWN;
  panelKeys[SDL_CONTROLLER_BUTTON_DPAD_LEFT] = SDLK_LEFT;
  panelKeys[SDL_CONTROLLER_BUTTON_DPAD_RIGHT] = SDLK_RIGHT;
  panelKeys[SDL_CONTROLLER_BUTTON_A] = SDLK_RETURN;
  panelKeys[SDL_CONTROLLER_BUTTON_B] = SDLK_ESCAPE;
  panelKeys[SDL_CONTROLLER_BUTTON_BACK] = SDLK_ESCAPE;
  for (int button = 0; button < SDL_CONTROLLER_BUTTON_MAX; ++button) {
    event = {};
    event.type = SDL_CONTROLLERBUTTONDOWN;
    event.cbutton.button = static_cast<Uint8>(button);
    check(pausePanelKey(event) == panelKeys[button],
          "Only common panel buttons translate to keyboard equivalents");
    event.type = SDL_CONTROLLERBUTTONUP;
    check(pausePanelKey(event) == SDLK_UNKNOWN,
          "Releasing a pad button cannot activate a pause panel");
  }
  for (const Uint32 type : {SDL_CONTROLLERAXISMOTION, SDL_MOUSEBUTTONDOWN,
                           SDL_MOUSEWHEEL, SDL_MOUSEMOTION, SDL_WINDOWEVENT}) {
    event = {};
    event.type = type;
    check(pausePanelKey(event) == SDLK_UNKNOWN,
          "Panel key mapping leaves sticks, pointers and window events alone");
  }

  ConfirmDialog dialog;
  event = {};
  event.type = SDL_KEYDOWN;
  event.key.keysym.sym = SDLK_RETURN;
  check(dialog.handleEvent(event) == DialogResult::Cancelled,
        "A newly opened dialog always defaults to Cancel");
  event.key.keysym.sym = SDLK_RIGHT;
  check(dialog.handleEvent(event) == DialogResult::Pending &&
            dialog.choice() == 1, "Direction selects confirmation");
  event.key.repeat = 1;
  (void)dialog.handleEvent(event);
  check(dialog.choice() == 1, "OS repeat cannot toggle the choice");
  event = {};
  event.type = SDL_CONTROLLERBUTTONDOWN;
  event.cbutton.button = SDL_CONTROLLER_BUTTON_A;
  check(dialog.handleEvent(event) == DialogResult::Confirmed,
        "Controller confirmation uses the selected choice");
  dialog.reset();
  check(dialog.choice() == 0, "Reopening forgets a destructive choice");
  dialog.selectDirection(1);
  event.cbutton.button = SDL_CONTROLLER_BUTTON_B;
  check(dialog.handleEvent(event) == DialogResult::Cancelled,
        "Back cancels even while the destructive choice is selected");
  event = {};
  event.type = SDL_MOUSEBUTTONDOWN;
  event.button.button = SDL_BUTTON_LEFT;
  check(dialog.handleEvent(event) == DialogResult::Pending,
        "An outside click is consumed without activating a modal");
  const auto confirm = dialogLayout().buttons.item(1);
  event.button.x = static_cast<int>(confirm.centerX());
  event.button.y = static_cast<int>(confirm.centerY());
  check(dialog.handleEvent(event) == DialogResult::Confirmed,
        "Dialog pointer targets come from the painted layout");
  event.button.button = SDL_BUTTON_RIGHT;
  check(dialog.handleEvent(event) == DialogResult::Cancelled,
        "Right click always cancels");

  SettingsPage page;
  (void)page.navigate(SettingsNav::Up);
  check(page.category() == 0 && page.railFocused(),
        "The category rail stops at its first category");
  (void)page.navigate(SettingsNav::Down);
  check(page.category() == 1,
        "Down from General reaches the next category");
  page.select(0);
  (void)page.navigate(SettingsNav::Down);
  check(page.category() == 1, "The rail advances normally from its first item");
  page.select(settingCategoryCount() - 1);
  (void)page.navigate(SettingsNav::Down);
  check(page.category() == settingCategoryCount() - 1,
        "Down at the last category does not wrap to General");
  check(page.navigate(SettingsNav::Confirm) == SettingsIntent::None &&
            !page.railFocused(), "Confirm enters content without acting");
  (void)page.navigate(SettingsNav::Up);
  check(page.row() == 0, "Content clamps at its first row");
  check(page.navigate(SettingsNav::Confirm) == SettingsIntent::Activate,
        "Content confirmation emits an effect for the application");
  check(page.navigate(SettingsNav::Cancel) == SettingsIntent::None &&
            page.railFocused() &&
            page.navigate(SettingsNav::Cancel) == SettingsIntent::Leave,
        "Back first reaches the rail, then leaves settings");
  page.select(0, 4, false);
  page.setKeyboardPrompts(false);
  check(page.row() == 3 && page.setting() == SettingId::Runahead,
        "Device changes preserve the selected setting identity");
  page.setKeyboardPrompts(true);
  check(page.row() == 4, "Returning to keyboard restores the logical row");
  page.select(0, 3, false);
  page.setKeyboardPrompts(false);
  check(page.setting() == SettingId::Runahead,
        "A hidden rewind row falls back to a remaining setting");
  page.select(3, 4, false);
  (void)page.navigate(SettingsNav::Right);
  check(page.row() == 11 && !page.railFocused(),
        "Bindings cross to the matching line of the right lane");
  (void)page.navigate(SettingsNav::Left);
  check(page.row() == 4, "Bindings return to the matching left lane");
  page.select(5, 0, false);
  (void)page.navigate(SettingsNav::Up);
  check(page.refreshFocused() && page.setting() == SettingId::RefreshCores,
        "Up from the first core reaches Refresh");
  (void)page.navigate(SettingsNav::Left);
  (void)page.navigate(SettingsNav::Right);
  check(!page.refreshFocused() && page.row() == 0,
        "Returning from the rail remembers the platform, not Refresh");

  // Locate controls through the same geometry available to the application;
  // these assertions run on both desktop and handheld canvas dimensions.
  auto pointFor = [](const auto &hit) {
    for (int y = 0; y < kCanvasHeight; y += 2)
      for (int x = 0; x < kCanvasWidth; x += 2)
        if (hit(x, y))
          return SDL_Point{x, y};
    check(false, "Expected control must be reachable on this canvas");
    return SDL_Point{};
  };
  const auto core = pointFor([](int x, int y) {
    return settingsRowAt(5, x, y, false) == 1;
  });
  check(page.click(core.x, core.y, 1, {}) == SettingsIntent::None &&
            page.setting() == SettingId::CoreGba && !page.railFocused(),
        "Single core click selects without starting a download");
  check(page.click(core.x, core.y, 2, {}) == SettingsIntent::Activate,
        "Double core click emits activation");
  const auto refresh =
      pointFor([](int x, int y) { return coreRefreshAt(x, y); });
  check(page.click(refresh.x, refresh.y, 1, {}) ==
            SettingsIntent::RefreshCores &&
            page.refreshFocused(), "Pointer Refresh retains focus");
  const config::InputPrompts prompts{
      "ENTER", "ESC", "TAB", "ENTER", "LEFT/RIGHT", ".", "S",
      config::PromptSource::keyboard()};
  const auto footer = settingsFooterHints(5, 0, {}, true,
                                         i18n::Language::English, prompts);
  const auto back = pointFor([&](int x, int y) {
    return settingsFooterAt(x, y, footer) == 0;
  });
  check(page.click(back.x, back.y, 1, footer) == SettingsIntent::Leave &&
            page.refreshFocused(), "Footer Back leaves without taking focus");
  page.select(0);
  input::SettingsRepeat repeat;
  event = {};
  event.type = SDL_CONTROLLERAXISMOTION;
  event.caxis.axis = SDL_CONTROLLER_AXIS_LEFTY;
  event.caxis.value = 25000;
  check(repeat.handleEvent(event, 0) == input::SettingsDirection::Down,
        "Stick press produces an immediate command");
  (void)page.navigate(SettingsNav::Down);
  for (const Uint64 now : {320ULL, 470ULL, 620ULL}) {
    check(repeat.poll(now) == input::SettingsDirection::Down,
          "Shared input timing repeats without more axis events");
    (void)page.navigate(SettingsNav::Down);
  }
  check(page.category() == 4, "SettingsPage responds to held-stick commands");

  // Held-stick repeat must stop at the final category instead of cycling from
  // About back to General and continuing down the page.
  page.open();
  check(page.navigate(SettingsNav::Confirm) == SettingsIntent::None &&
            !page.railFocused(),
        "Held-stick boundary test enters the settings content");
  const int lastCategory = settingCategoryCount() - 1;
  page.select(lastCategory, settingRowCount(lastCategory, true) - 1, false);
  for (int index = 0; index < 8; ++index)
    (void)page.navigate(SettingsNav::Down);
  check(page.category() == lastCategory &&
            page.row() == settingRowCount(lastCategory, true) - 1,
        "Down at the final settings row stays on that row");
  check(page.navigate(SettingsNav::Down) == SettingsIntent::None &&
            page.category() == lastCategory &&
            page.row() == settingRowCount(lastCategory, true) - 1,
        "Repeated Down cannot wrap to the first category");
}

#include "ui/SettingsPage.hpp"

#include <algorithm>

namespace launcher::ui {

void SettingsPage::open() {
  rail_ = true;
  refresh_ = false;
}

void SettingsPage::setKeyboardPrompts(bool keyboard) {
  if (keyboard != keyboard_) {
    row_ = remapSettingRow(category_, row_, keyboard_, keyboard);
    keyboard_ = keyboard;
  }
}

void SettingsPage::select(int category, int row, bool rail) {
  category_ = std::clamp(category, 0, settingCategoryCount() - 1);
  row_ = std::clamp(row, 0, settingRowCount(category_, keyboard_) - 1);
  rail_ = rail;
  refresh_ = false;
}

SettingId SettingsPage::setting() const {
  return settingAt(category_, refresh_ ? kSettingsRefreshControlId : row_,
                   keyboard_);
}

FocusGrid SettingsPage::controls() const {
  auto grid = settingsControls(category_, keyboard_);
  grid.list(0).focusIndex(category_);
  const int wanted = refresh_ ? kSettingsRefreshControlId : row_;
  int column = 1;
  int slot = grid.list(column).indexOfId(wanted);
  if (slot < 0 && grid.listCount() > 2) {
    column = 2;
    slot = grid.list(column).indexOfId(wanted);
  }
  if (slot >= 0)
    grid.list(column).focusIndex(slot);
  (void)grid.focusList(rail_ ? 0 : column);
  return grid;
}

SettingsIntent SettingsPage::adopt(const FocusGrid &grid) {
  rail_ = grid.listIndex() == 0;
  if (rail_) {
    const int category = grid.list(0).focusedId();
    if (category >= 0 && category != category_) {
      select(category);
      if (category_ == 5)
        return SettingsIntent::RefreshCores;
    }
    refresh_ = false;
  } else {
    const int id = grid.focusedId();
    refresh_ = id == kSettingsRefreshControlId;
    if (!refresh_ && id >= 0)
      row_ = id;
  }
  return SettingsIntent::None;
}

SettingsIntent SettingsPage::navigate(SettingsNav nav) {
  auto grid = controls();
  if (nav == SettingsNav::Cancel) {
    if (rail_)
      return SettingsIntent::Leave;
    (void)grid.focusList(0);
  } else if (nav == SettingsNav::Left || nav == SettingsNav::Right) {
    (void)grid.moveHorizontal(nav == SettingsNav::Left ? -1 : 1);
  } else if (nav == SettingsNav::Up || nav == SettingsNav::Down) {
    (void)grid.moveVertical(nav == SettingsNav::Up ? -1 : 1);
  } else if (rail_) {
    (void)grid.focusList(1);
  } else {
    return SettingsIntent::Activate;
  }
  return adopt(grid);
}

SettingsIntent SettingsPage::click(float x, float y, int clicks,
                                    const std::vector<Hint> &footer) {
  const int hint = settingsFooterAt(x, y, footer);
  if (hint == 0)
    return SettingsIntent::Leave;
  if (hint == 1)
    return SettingsIntent::Activate;
  const int category = settingsCategoryAt(x, y);
  if (category >= 0) {
    select(category, 0, false);
    return category == 5 ? SettingsIntent::RefreshCores : SettingsIntent::None;
  }
  if (category_ == 5 && coreRefreshAt(x, y)) {
    refresh_ = true;
    rail_ = false;
    return SettingsIntent::RefreshCores;
  }
  const int row = settingsRowAt(category_, x, y, keyboard_);
  if (row >= 0) {
    select(category_, row, false);
    if (!settingCore(setting()) || clicks >= 2)
      return SettingsIntent::Activate;
  }
  return SettingsIntent::None;
}

} // namespace launcher::ui

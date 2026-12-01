#pragma once

#include "ui/SettingsScreen.hpp"

namespace launcher::ui {

enum class SettingsNav { Up, Down, Left, Right, Confirm, Cancel };
enum class SettingsIntent { None, Activate, Leave, RefreshCores };

// Owns rail/page focus, hidden rows and binding lanes. Input timing belongs to
// the input layer; effects returned here are performed by the application.
class SettingsPage {
public:
  void open();
  void setKeyboardPrompts(bool keyboard);
  void select(int category, int row = 0, bool rail = true);
  [[nodiscard]] SettingsIntent navigate(SettingsNav nav);
  [[nodiscard]] SettingsIntent click(float x, float y, int clicks,
                                     const std::vector<Hint> &footer);
  [[nodiscard]] int category() const { return category_; }
  [[nodiscard]] int row() const { return row_; }
  [[nodiscard]] bool railFocused() const { return rail_; }
  [[nodiscard]] bool refreshFocused() const { return refresh_; }
  [[nodiscard]] SettingId setting() const;

private:
  [[nodiscard]] FocusGrid controls() const;
  SettingsIntent adopt(const FocusGrid &grid);
  int category_ = 0;
  int row_ = 0;
  bool rail_ = true;
  bool refresh_ = false;
  bool keyboard_ = true;
};

} // namespace launcher::ui

#pragma once

#include "ui/Controls.hpp"
#include "ui/Row.hpp"

#include <optional>
#include <string>
#include <vector>

namespace launcher::ui {

struct ActionItem {
  int id = -1;
  std::string label;
  std::string description;
  bool destructive = false;
  bool enabled = true;
};

// One model supplies focus order, pointer targets and painting. Replacing its
// contents preserves the selected action, not the old row number. IDs must be
// unique and non-negative; disabled entries cannot receive focus or activate.
class ActionList {
public:
  void update(LinearLayout layout, std::vector<ActionItem> items,
              ActionRowStyle style = {}, bool wrap = false);
  void focus(int id);
  void move(int direction);
  [[nodiscard]] int selectedId() const;
  [[nodiscard]] int selectedIndex() const;
  [[nodiscard]] std::optional<int> activate() const;
  [[nodiscard]] std::optional<int> click(float x, float y);
  void draw(SDL_Renderer *renderer, SDL_Color accent) const;

private:
  LinearLayout layout_;
  std::vector<ActionItem> items_;
  ActionRowStyle style_;
  ControlList controls_;
};

} // namespace launcher::ui

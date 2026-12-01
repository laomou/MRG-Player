#include "ui/ActionList.hpp"

#include <utility>

namespace launcher::ui {

void ActionList::update(LinearLayout layout, std::vector<ActionItem> items,
                        ActionRowStyle style, bool wrap) {
  const int selected = selectedId();
  layout_ = layout;
  items_ = std::move(items);
  layout_.count = static_cast<int>(items_.size());
  style_ = style;
  std::vector<Control> controls;
  for (const auto &item : items_)
    controls.push_back({item.id, item.enabled});
  controls_.reset(std::move(controls), wrap);
  focus(selected);
}

void ActionList::focus(int id) {
  const int index = controls_.indexOfId(id);
  if (index >= 0 && items_[static_cast<std::size_t>(index)].enabled)
    controls_.focusIndex(index);
}

void ActionList::move(int direction) {
  (void)controls_.move(direction > 0 ? 1 : direction < 0 ? -1 : 0);
}

int ActionList::selectedId() const { return controls_.focusedId(); }
int ActionList::selectedIndex() const { return controls_.focusedIndex(); }

std::optional<int> ActionList::activate() const {
  if (selectedIndex() < 0)
    return std::nullopt;
  return selectedId();
}

std::optional<int> ActionList::click(float x, float y) {
  const int index = layout_.hit(x, y);
  if (index < 0 || !items_[static_cast<std::size_t>(index)].enabled)
    return std::nullopt;
  controls_.focusIndex(index);
  return activate();
}

void ActionList::draw(SDL_Renderer *renderer, SDL_Color accent) const {
  for (std::size_t index = 0; index < items_.size(); ++index) {
    const auto &item = items_[index];
    auto style = style_;
    style.selected = static_cast<int>(index) == selectedIndex();
    style.destructive = item.destructive;
    drawActionRow(renderer, layout_.item(static_cast<int>(index)), item.label,
                  item.description, accent, style);
  }
}

} // namespace launcher::ui

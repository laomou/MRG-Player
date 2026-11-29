#include "ui/Row.hpp"

#include <string>

#include "ui/Primitives.hpp"

namespace launcher::ui {

void drawActionRow(SDL_Renderer *renderer, Rect bounds, std::string_view label,
                   std::string_view description, SDL_Color accent,
                   const ActionRowStyle &style) {
  const SDL_Color rowAccent = style.destructive ? SDL_Color{255, 157, 150, 255}
                                                : accent;
  const SDL_Color plate = style.selected
                              ? rowAccent
                              : (style.destructive
                                     ? SDL_Color{255, 108, 104, 12}
                                     : style.idlePlate);
  drawFocusablePlate(renderer, bounds.x, bounds.y, bounds.w, bounds.h,
                     style.radius, plate, style.selected);
  const SDL_Color labelColor =
      style.selected ? SDL_Color{20, 24, 35, 255}
      : style.destructive ? rowAccent
                          : SDL_Color{241, 245, 251, 255};
  const int x = static_cast<int>(bounds.x + style.textInset);
  const std::string title(label);
  if (description.empty()) {
    text(renderer, x, textCenteredY(title, static_cast<int>(bounds.centerY()), 2),
         title, 2, labelColor);
    return;
  }
  text(renderer, x, static_cast<int>(bounds.y + 3), title, 2, labelColor);
  const int width = static_cast<int>(bounds.w - style.textInset * 2.0f);
  text(renderer, x, static_cast<int>(bounds.y + 31),
       fitText(std::string(description), width, 1), 1,
       style.selected ? SDL_Color{38, 48, 54, 255}
                      : SDL_Color{165, 181, 204, 255});
}

} // namespace launcher::ui

#pragma once

#include <SDL.h>

#include <array>
#include <string_view>

#include "ui/Layout.hpp"

namespace launcher::ui {

// One two-choice modal: title, one line of body text, and a centred pair of
// buttons. Every confirmation in the launcher uses this geometry, so cancel is
// always on the left and the confirming verb is always on the right.
struct DialogLayout {
  Rect bounds;
  Rect title;
  Rect body;
  LinearLayout buttons;
};

[[nodiscard]] DialogLayout dialogLayout();

enum class DialogResult { Pending, Cancelled, Confirmed };

// Owns the choice and consumes modal input. The caller must not forward a
// handled modal event to its background page, even when the result is Pending.
class ConfirmDialog {
public:
  void reset() noexcept;
  [[nodiscard]] int choice() const noexcept;
  void selectDirection(int direction) noexcept;
  [[nodiscard]] DialogResult handleEvent(const SDL_Event &event,
                                         bool hover = true);

private:
  int choice_ = 0;
};

void drawDialog(SDL_Renderer *renderer, const DialogLayout &layout,
                std::string_view title, std::string_view body,
                const std::array<std::string_view, 2> &actions, int choice,
                SDL_Color accent, bool destructive = false);

[[nodiscard]] int dialogChoiceAt(const DialogLayout &layout, float x, float y);

} // namespace launcher::ui

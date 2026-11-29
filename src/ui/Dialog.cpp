#include "ui/Dialog.hpp"

#include <algorithm>

#include "ui/Primitives.hpp"

namespace launcher::ui {

DialogLayout dialogLayout() {
  const float width =
      std::min(608.0f, static_cast<float>(kCanvasWidth) - 96.0f);
  constexpr float height = 240.0f;
  const Rect bounds{(static_cast<float>(kCanvasWidth) - width) * 0.5f,
                    (static_cast<float>(kCanvasHeight) - height) * 0.5f, width,
                    height};
  const Rect inner = bounds.inset(44, 34, 44, 26);
  const float buttonWidth = std::min(180.0f, (inner.w - 18.0f) * 0.5f);
  const float groupWidth = buttonWidth * 2.0f + 18.0f;
  return {bounds,
          {inner.x, bounds.y + 34, inner.w, 34},
          {inner.x, bounds.y + 92, inner.w, 30},
          {{bounds.centerX() - groupWidth * 0.5f, bounds.y + 158, buttonWidth,
            64},
           2, 18, Axis::Horizontal}};
}

void drawDialog(SDL_Renderer *renderer, const DialogLayout &layout,
                std::string_view title, std::string_view body,
                const std::array<std::string_view, 2> &actions, int choice,
                SDL_Color accent, bool destructive) {
  fill(renderer, 0, 0, kCanvasWidth, kCanvasHeight, {2, 5, 12, 205});
  drawPanel(renderer, layout.bounds, 28, {12, 21, 37, 245},
            layout.bounds.translated(8, 10), {0, 0, 0, 70});

  const int titleWidth = textWidth(std::string(title), 6);
  const int barX = static_cast<int>(layout.bounds.centerX()) - titleWidth / 2 - 16;
  rounded(renderer, static_cast<float>(barX),
          layout.title.y + static_cast<float>(layout.title.h) * 0.5f - 16.0f, 4,
          32, 2, accent);
  const std::string fittedTitle =
      fitText(std::string(title), static_cast<int>(layout.title.w), 6);
  centeredText(renderer, static_cast<int>(layout.bounds.centerX()),
               textCenteredY(fittedTitle,
                             static_cast<int>(layout.title.centerY()), 6),
               fittedTitle, 6, accent);
  const std::string fittedBody =
      fitText(std::string(body), static_cast<int>(layout.body.w), 2);
  centeredText(renderer, static_cast<int>(layout.bounds.centerX()),
               textCenteredY(fittedBody,
                             static_cast<int>(layout.body.centerY()), 2),
               fittedBody, 2, {224, 229, 239, 255});

  const std::array<std::string, 2> labels{std::string(actions[0]),
                                          std::string(actions[1])};
  drawChoiceButtons(renderer, layout.buttons, labels, choice, accent,
                    destructive ? SDL_Color{255, 98, 94, 34}
                                : SDL_Color{255, 255, 255, 18},
                    destructive ? SDL_Color{255, 170, 166, 255}
                                : SDL_Color{230, 235, 245, 255});
}

int dialogChoiceAt(const DialogLayout &layout, float x, float y) {
  return layout.buttons.hit(x, y);
}

} // namespace launcher::ui

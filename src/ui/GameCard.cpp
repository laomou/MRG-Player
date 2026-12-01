#include "ui/GameCard.hpp"

#include <algorithm>

#include "ui/Primitives.hpp"
#include "ui/Theme.hpp"

namespace launcher::ui {

std::string_view gamePlatformBadge(game::GamePlatform platform) noexcept {
  const auto label = game::platformDescriptor(platform).cardDirectory;
  return label.empty() ? "?" : label;
}

void drawGameCard(SDL_Renderer *renderer, const SDL_FRect &bounds,
                  const library::GameEntry *entry, CoverSource *covers,
                  GameCardStyle style, GameCardState state, SDL_Color accent) {
  const float x = bounds.x;
  const float y = bounds.y;
  const float width = bounds.w;
  const float height = bounds.h;
  if (width <= 0.0f || height <= 0.0f)
    return;
  const bool shelf = style == GameCardStyle::Shelf;
  const float unit = width / 199.0f;
  const Uint8 alpha = shelf && !state.selected ? 150 : 255;
  const float radius = shelf ? (state.selected ? 22.0f : 18.0f) * unit
                             : 14.0f;
  const auto focusRing = [&] {
    if (state.focused)
      drawFocusRing(renderer, x, y, width, height, radius,
                    state.focusOpacity);
  };
  if (entry == nullptr) {
    drawCardSlot(renderer, x, y, width, height, radius, {13, 20, 36, 255},
                 {19, 28, 48, 255});
    focusRing();
    return;
  }

  SDL_Texture *art = covers ? covers->cover(renderer, *entry) : nullptr;
  if (art) {
    // A borrowed texture can be reused by another card or screen immediately.
    Uint8 previousAlpha = 255;
    SDL_GetTextureAlphaMod(art, &previousAlpha);
    if (shelf)
      SDL_SetTextureAlphaMod(art, alpha);
    drawTexture(renderer, art, x, y, width, height);
    if (shelf)
      SDL_SetTextureAlphaMod(art, previousAlpha);
  } else {
    drawCardPanel(renderer, x, y, width, height, radius, kGameCardTop,
                  kGameCardBottom, alpha);
  }

  const float margin = 12.0f * unit;
  // Only the shelf advertises favorites. The wall keeps its compact art-only
  // presentation; this is a deliberate difference, not another painter.
  if (shelf && entry->favorite) {
    const float badge = 28.0f * unit;
    circle(renderer, static_cast<int>(x + badge), static_cast<int>(y + badge),
           16.0f * unit, {255, 220, 114, static_cast<Uint8>(alpha * 0.9f)});
    centeredText(renderer, static_cast<int>(x + badge),
                 static_cast<int>(y + badge - 7.0f * unit), "*", 2,
                 {18, 18, 33, alpha});
  }
  const auto platformMark = [&] {
    const std::string label(gamePlatformBadge(entry->platform));
    const float badgeHeight = shelf ? 20.0f * unit : 18.0f;
    const float badgeWidth = std::max(badgeHeight,
        static_cast<float>(textWidth(label, 1)) +
            (shelf ? 10.0f * unit : 10.0f));
    const float inset = shelf ? margin : 8.0f;
    const float badgeX = x + width - inset - badgeWidth;
    const float badgeY = y + inset;
    SDL_Color plate = accent;
    if (shelf)
      plate.a = static_cast<Uint8>(alpha * 0.85f);
    rounded(renderer, badgeX, badgeY, badgeWidth, badgeHeight,
            badgeHeight * 0.5f, plate);
    centeredGlyph(renderer, static_cast<int>(badgeX + badgeWidth * 0.5f),
                  static_cast<int>(badgeY + badgeHeight * 0.5f), label, 1,
                  {10, 15, 28, alpha});
  };
  // Preserve the existing layer order in both presentations.
  if (!shelf)
    platformMark();
  const Uint8 scrim = art ? 246 :
      (shelf ? static_cast<Uint8>(alpha * 0.85f) : 210);
  // The fade follows the rounded bottom instead of adding a solid title bar.
  drawCardScrim(renderer, x, y + height * 0.50f, width, height * 0.50f,
                radius, {4, 6, 16, 255}, scrim, 1.6f);
  const int scale = shelf ? (state.selected && width >= 240.0f ? 3 : 2) : 6;
  const Uint8 titleAlpha = shelf ? (state.selected ? 255 : 220) : 245;
  centeredGlyph(renderer, static_cast<int>(x + width * 0.5f),
                static_cast<int>(y + height - margin - 14.0f),
                fitText(entry->title, static_cast<int>(width - margin * 2.0f),
                         scale),
                scale, {255, 255, 255, titleAlpha});
  if (shelf)
    platformMark();
  focusRing();
}

} // namespace launcher::ui

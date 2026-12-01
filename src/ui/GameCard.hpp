#pragma once

#include <SDL.h>

#include <string_view>

#include "ui/CoverSource.hpp"

namespace launcher::ui {

// The card and selected-game caption share the same short console name.
[[nodiscard]] std::string_view
gamePlatformBadge(game::GamePlatform platform) noexcept;

// The two existing presentations, not a per-screen bag of pixel settings.
enum class GameCardStyle { Shelf, Wall };

struct GameCardState {
  bool selected = false;
  bool focused = false;
  float focusOpacity = 1.0f;
};

// Paint only: the caller owns geometry (including selection scaling), clipping,
// navigation and activation. A null entry draws an empty slot. Covers and their
// textures are borrowed; no loading policy or texture lifetime is owned here.
void drawGameCard(SDL_Renderer *renderer, const SDL_FRect &bounds,
                  const library::GameEntry *entry, CoverSource *covers,
                  GameCardStyle style, GameCardState state, SDL_Color accent);

} // namespace launcher::ui

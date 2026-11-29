#pragma once

#include <SDL.h>

#include <string_view>

#include "ui/Layout.hpp"

namespace launcher::ui {

struct ActionRowStyle {
  bool selected = false;
  bool destructive = false;
  float radius = 12.0f;
  float textInset = 18.0f;
  SDL_Color idlePlate{255, 255, 255, 12};
};

// A drawer/menu row: optional description on a second line, destructive tint,
// and the shared focus ring. The label is vertically centred when there is no
// description, so short and long rows use the same geometry.
void drawActionRow(SDL_Renderer *renderer, Rect bounds, std::string_view label,
                   std::string_view description, SDL_Color accent,
                   const ActionRowStyle &style = {});

} // namespace launcher::ui

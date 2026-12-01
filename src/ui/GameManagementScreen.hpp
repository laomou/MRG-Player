#pragma once

#include <SDL.h>

#include "ui/ActionList.hpp"

#include "i18n/Localization.hpp"
#include "library/GameLibrary.hpp"

namespace launcher::ui {

enum class ManagementDialog { Menu, ConfirmRemoveRom, ConfirmDeleteSave, Info };

inline constexpr int kManagementActionCount = 4;
// The shelf's drawer drops the favourite row, so it offers one action less.
inline constexpr int kManagementShelfActionCount = kManagementActionCount - 1;

[[nodiscard]] ActionList managementActions(
    const library::GameEntry &entry, bool saveDataPresent,
    i18n::Language language, bool showFavorite = true);

void drawGameManagementOverlay(SDL_Renderer *renderer,
                               const library::GameEntry &entry,
                               const ActionList &actions,
                               ManagementDialog dialog,
                               int confirmationChoice, bool saveDataPresent,
                               i18n::Language language, SDL_Color accent,
                               bool showFavorite = true);
int managementActionAt(float x, float y, bool showFavorite = true);
int confirmationChoiceAt(float x, float y);
bool managementInfoBackAt(float x, float y);

} // namespace launcher::ui

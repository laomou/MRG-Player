#pragma once

#include <SDL.h>

#include <cstddef>
#include <string_view>
#include <vector>

#include "config/InputBindings.hpp"
#include "ui/CoverSource.hpp"
#include "ui/Primitives.hpp"
#include "i18n/Localization.hpp"
#include "library/GameLibrary.hpp"

namespace launcher::ui {

// Which part of the home screen the direction keys drive: the pills or the
// shelf. The strip along the bottom only names the keys, so the keys never
// stop on it.
enum class HomeFocus { Cards, Pills };

void drawHome(SDL_Renderer *renderer, int selectedGame, Uint64 toastUntil, std::string_view toastMessage, int startupPage,
              i18n::Language language, const library::GameLibrary &gameLibrary,
              const config::InputPrompts &prompts, HomeFocus focus,
              int focusedPill, float rowOffset,
              float focusOpacity, SDL_Color accent,
              CoverSource *covers = nullptr, bool showFooter = true,
              bool showPills = true);
void moveSelection(int &selectedGame, int direction, int count);

// The strip names what the focused thing answers to. It is a legend, not a
// focus stop: the keys stay on the shelf or the header. The pointer can still
// press an entry, and homeActionAt maps it back to 0 confirm, 1 options, or
// 2 quit so a click can never fall through to the wrong action.
[[nodiscard]] int homeActionAt(float x, float y, bool hasGame,
                               bool moreSelected, HomeFocus focus,
                               int focusedPill, i18n::Language language,
                               const config::InputPrompts &prompts);
[[nodiscard]] int homeCardAt(float x, float y, int count, float rowOffset,
                            int page);
// The shelf has ten fixed game positions, shown four at a time with the next
// position peeking in from the right. Empty positions remain selectable cards;
// More is always the eleventh position after the ten game slots.
inline constexpr int kHomeGameSlots = 4;
inline constexpr int kHomeColumns = 4;
[[nodiscard]] int homeSlotCount(const library::GameLibrary &library);
// The tile's grid position, or -1 when the page is full.
[[nodiscard]] int homeMoreSlot(const library::GameLibrary &library);

// The cover wall behind the "more" tile: every game ordered by title, without
// Home's favorite priority. The cursor is an index into this page-local order.
[[nodiscard]] std::vector<std::size_t>
alphabeticalOrder(const library::GameLibrary &library);
struct MoreGrid {
  int columns = 0;
  int rows = 0;
};
[[nodiscard]] MoreGrid moreGrid();
void drawMoreGames(SDL_Renderer *renderer,
                   const library::GameLibrary &gameLibrary,
                   const std::vector<std::size_t> &order, int cursor,
                   float rowOffset, i18n::Language language,
                   const config::InputPrompts &prompts, float focusOpacity,
                   SDL_Color accent, CoverSource *covers = nullptr,
                   bool showFooter = true);
// The wall scrolls by rows, so the hit test has to know where the grid sits
// while it is sliding; rowOffset is the same value the drawing uses.
[[nodiscard]] int moreGameAt(float x, float y, int count, float rowOffset);
// The wall only names OPTIONS and CONFIRM when there is a cover to act on.
// With an empty order the only action left is Back, so a dead key is not drawn.
[[nodiscard]] std::vector<Hint> moreFooterHints(
    int count, i18n::Language language, const config::InputPrompts &prompts);
// The shelf is a single page of four columns, so there is no sideways travel
// to animate and this stays zero.
[[nodiscard]] float homeRowTarget(int selectedGame, int count);
// The handheld has no file dialog, so the library pill could only run the ROM
// scan -- which lives in Settings -> Game Library now. Hiding it leaves the
// header with the one button the device needs.
[[nodiscard]] bool libraryPillVisible();
// 0 is the library pill, 1 is the settings pill; -1 when neither was hit. The
// pills are sized from their labels, so a hit test needs the same language.
[[nodiscard]] int homePillAt(float x, float y, i18n::Language language,
                             std::size_t count);

// The launcher asks before it closes: 0 is the cancel button, 1 the quit one.
// The dialog is only its two buttons -- cancel left, confirm right -- so it
// needs no key prompts.
void drawQuitConfirm(SDL_Renderer *renderer, int choice,
                     i18n::Language language, SDL_Color accent);
[[nodiscard]] int quitConfirmChoiceAt(float x, float y);

} // namespace launcher::ui

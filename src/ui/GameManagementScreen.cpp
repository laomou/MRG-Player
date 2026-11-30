#include "ui/GameManagementScreen.hpp"

#include <algorithm>
#include <array>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "game/GamePlatform.hpp"
#include "i18n/Localization.hpp"
#include "ui/Dialog.hpp"
#include "ui/Primitives.hpp"
#include "ui/Row.hpp"
#include "util/Utf8Path.hpp"

namespace launcher::ui {
namespace {

using i18n::TextId;
using i18n::tr;

// The drawer hugs the right edge and fills the canvas height; the dialogs stay
// centred on the canvas, so every rectangle keeps its 1280x720 pixels and only
// the drawer grows on a taller device.
struct ManagementLayout {
  PanelLayout panel;
  LinearLayout actions;
  Rect confirm;
  LinearLayout confirmButtons;
  Rect info;
  Rect infoBack;
};

ManagementLayout buildLayout(int actionCount) {
  constexpr float kMargin = 57.0f;
  constexpr float kPanelWidth = 442.0f;
  const float width = static_cast<float>(kCanvasWidth);
  const float height = static_cast<float>(kCanvasHeight);
  // The drawer is exactly as tall as its rows: it floats in the middle of the
  // canvas instead of running the full height with a hole under the last
  // action, where the footer legend used to live. The shelf's drawer drops one
  // row, so its height follows the count instead of a constant.
  constexpr float kTopInset = 29.0f;
  constexpr float kBottomInset = 24.0f;
  constexpr float kHeaderHeight = 103.0f;
  constexpr float kGap = 13.0f;
  // The rows start just under the header rule. Anything larger reads as a hole
  // between the game's name and its first action.
  constexpr float kRowsTop = 14.0f;
  constexpr float kRowHeight = 50.0f;
  constexpr float kRowGap = 8.0f;
  constexpr float kSectionGap = 8.0f;
  // Top inset + header + the gap under it + rows + bottom inset, so the panel
  // hugs its content instead of carrying empty space at either end.
  const float panelHeight =
      kTopInset + kHeaderHeight + kGap + kRowsTop +
      static_cast<float>(actionCount) * kRowHeight +
      static_cast<float>(actionCount - 1) * kRowGap + kBottomInset;
  const Rect bounds{width - kMargin - kPanelWidth, (height - panelHeight) / 2,
                    kPanelWidth, panelHeight};
  const PanelLayout panel = panelLayout(
      bounds, bounds.inset(26, kTopInset, 26, kBottomInset), kHeaderHeight, 0,
      kGap);
  ManagementLayout out;
  out.panel = panel;
  out.actions = {{panel.content.x, panel.content.y + kRowsTop,
                  panel.content.w, kRowHeight},
                 actionCount, kRowGap, Axis::Vertical, 4, kSectionGap};
  out.confirm = {(width - 792) / 2, (height - 480) / 2, 792, 480};
  out.confirmButtons =
      equalColumns({out.confirm.x + 51, out.confirm.y + 356,
                    out.confirm.w - 102, 53}, 2, 30);
  // The info sheet is a compact card: same width as the quit dialog, but tall
  // enough for four label/value pairs and a full-width Back button.
  out.info = {(width - 608) / 2, (height - 428) / 2, 608, 428};
  out.infoBack = {out.info.x + 24, out.info.y + 351, out.info.w - 48, 47};
  return out;
}

const ManagementLayout &managementLayout(int actionCount) {
  static const ManagementLayout full = buildLayout(kManagementActionCount);
  static const ManagementLayout shelf =
      buildLayout(kManagementShelfActionCount);
  return actionCount == kManagementShelfActionCount ? shelf : full;
}

void drawMenu(SDL_Renderer *renderer, const library::GameEntry &entry,
              int selectedAction, bool saveDataPresent, i18n::Language language,
              SDL_Color themeAccent, bool showFavorite) {
  const ManagementLayout &layout =
      managementLayout(showFavorite ? kManagementActionCount
                                    : kManagementShelfActionCount);
  const PanelLayout &panel = layout.panel;
  const int titleX = static_cast<int>(panel.bounds.x + 25);
  const int headerY = static_cast<int>(panel.header.y);
  drawPanel(renderer, panel.bounds, 28, {12, 21, 37, 232});
  text(renderer, titleX, headerY, tr(TextId::GameOptions, language), 3,
       {246, 248, 252, 255});
  text(renderer, titleX, headerY + 39,
       fitText(entry.title, static_cast<int>(panel.header.w), 2), 2,
       themeAccent);
  const auto &platform = game::platformDescriptor(entry.platform);
  // Name the thing before its state: a bare "不存在" after the platform read as
  // "this game is gone" instead of "no save file has been written yet".
  text(renderer, titleX, headerY + 70,
       std::string(platform.displayName) + "  /  " +
           tr(TextId::SaveData, language) + ": " +
           tr(saveDataPresent ? TextId::SaveDataPresent : TextId::None,
              language),
       1, {180, 195, 213, 255});
  fill(renderer, panel.header.x, panel.header.bottom(), panel.header.w, 1,
       {255, 255, 255, 30});

  // Frequent actions first; destructive actions are separated at the bottom.
  // The shelf drops the favourite row: favourites only order the library, so
  // the shelf would offer an action it cannot show the effect of.
  std::vector<std::pair<TextId, std::string>> rows;
  rows.reserve(static_cast<std::size_t>(kManagementActionCount));
  if (showFavorite)
    rows.push_back({entry.favorite ? TextId::Unfavorite : TextId::Favorite,
                    tr(TextId::FavoriteDescription, language)});
  rows.push_back({TextId::GameInfo, tr(TextId::GameInfoDescription, language)});
  rows.push_back(
      {TextId::RemoveFromLibrary, tr(TextId::RemoveRomDescription, language)});
  rows.push_back(
      {TextId::DeleteSaveData,
       tr(saveDataPresent ? TextId::DeleteSaveDescription : TextId::NoSaveData,
          language)});
  const int firstDestructive = showFavorite ? 2 : 1;
  for (int index = 0; index < static_cast<int>(rows.size()); ++index) {
    ActionRowStyle style;
    style.selected = index == selectedAction;
    style.destructive = index >= firstDestructive;
    style.radius = 12.0f;
    style.textInset = 18.0f;
    drawActionRow(renderer, layout.actions.item(index),
                  tr(rows[static_cast<std::size_t>(index)].first, language),
                  rows[static_cast<std::size_t>(index)].second, themeAccent,
                  style);
  }
  // The destructive group opens with a hairline. The rows are packed, so the
  // rule has to sit in the gap above them: anchored 18 px up it painted across
  // the bottom of the previous plate and read as a stray line inside the row.
  const float ruleY = (layout.actions.item(firstDestructive - 1).bottom() +
                       layout.actions.item(firstDestructive).y) /
                      2.0f;
  fill(renderer, panel.content.x, static_cast<int>(ruleY), panel.content.w, 1,
       {255, 157, 150, 36});
  // No key legend: the drawer has a CANCEL row of its own, so a strip under it
  // would only name the same two keys a second time.
}

void drawConfirmation(SDL_Renderer *renderer, const library::GameEntry &entry,
                      ManagementDialog dialog, int confirmationChoice,
                      i18n::Language language, SDL_Color accent) {
  (void)entry;
  const bool removeRom = dialog == ManagementDialog::ConfirmRemoveRom;
  drawDialog(
      renderer, dialogLayout(),
      tr(removeRom ? TextId::RemoveConfirmTitle
                   : TextId::DeleteSaveConfirmTitle,
         language),
      tr(removeRom ? TextId::RemoveConfirmDescription
                   : TextId::DeleteSaveConfirmDescription,
         language),
      {tr(TextId::Cancel, language),
       tr(removeRom ? TextId::RemoveRom : TextId::Delete, language)},
      confirmationChoice, accent, true);
}

std::string lastPlayedText(std::int64_t timestamp, i18n::Language language) {
  if (timestamp <= 0)
    return tr(TextId::NeverPlayed, language);
  const std::time_t value = static_cast<std::time_t>(timestamp);
  const std::tm *local = std::localtime(&value);
  if (local == nullptr)
    return tr(TextId::NeverPlayed, language);
  std::ostringstream output;
  output << std::put_time(local, "%Y-%m-%d %H:%M");
  return output.str();
}

void drawInfo(SDL_Renderer *renderer, const library::GameEntry &entry,
              bool saveDataPresent, i18n::Language language, SDL_Color accent) {
  // The info sheet is centred and independent of the drawer's row count.
  const ManagementLayout &layout = managementLayout(kManagementActionCount);
  const Rect &info = layout.info;
  const int x = static_cast<int>(info.x);
  const int y = static_cast<int>(info.y);
  const int fileWidth = static_cast<int>(info.w - 64);
  fill(renderer, 0, 0, kCanvasWidth, kCanvasHeight, {2, 5, 12, 205});
  rounded(renderer, info.x, info.y, info.w, info.h, 32, {8, 16, 31, 255});
  centeredText(renderer, static_cast<int>(info.centerX()), y + 40,
               tr(TextId::GameInfo, language), 4, {255, 255, 255, 255});
  text(renderer, x + 32, y + 85, tr(TextId::Title, language), 1,
       {132, 145, 169, 255});
  text(renderer, x + 32, y + 107, fitText(entry.title, fileWidth - 8, 3), 3,
       accent);
  text(renderer, x + 32, y + 154, tr(TextId::File, language), 1,
       {132, 145, 169, 255});
  // The whole path, not just the file name: the row above promises the ROM's
  // location, and a bare "俄罗斯方块.nes" says nothing about which folder or
  // which card it lives on.
  const std::string romPath = paths::toUtf8(paths::fromUtf8(entry.filePath));
  const int pathScale = textWidth(romPath, 2) <= fileWidth ? 2 : 1;
  text(renderer, x + 32, y + 176, fitText(romPath, fileWidth, pathScale),
       pathScale, {235, 239, 247, 255});

  text(renderer, x + 32, y + 222, tr(TextId::PlayTime, language), 1,
       {132, 145, 169, 255});
  text(renderer, x + 32, y + 245,
       i18n::durationText(entry.playSeconds, language), 2,
       {235, 239, 247, 255});
  text(renderer, x + 296, y + 222, tr(TextId::LastPlayed, language), 1,
       {132, 145, 169, 255});
  text(renderer, x + 296, y + 245, lastPlayedText(entry.lastPlayed, language),
       2, {235, 239, 247, 255});

  text(renderer, x + 32, y + 291, tr(TextId::FavoriteStatus, language), 1,
       {132, 145, 169, 255});
  text(renderer, x + 32, y + 314,
       tr(entry.favorite ? TextId::On : TextId::Off, language), 2,
       entry.favorite ? accent : SDL_Color{180, 190, 210, 255});
  text(renderer, x + 296, y + 291, tr(TextId::SaveData, language), 1,
       {132, 145, 169, 255});
  text(renderer, x + 296, y + 314,
       tr(saveDataPresent ? TextId::SaveDataPresent : TextId::None, language),
       2,
       saveDataPresent ? SDL_Color{132, 220, 157, 255}
                       : SDL_Color{180, 190, 210, 255});
  drawButton(renderer, layout.infoBack, 18, tr(TextId::Back, language), 2,
             accent, {23, 23, 38, 255}, true);
}

} // namespace

void drawGameManagementOverlay(SDL_Renderer *renderer,
                               const library::GameEntry &entry,
                               int selectedAction, ManagementDialog dialog,
                               int confirmationChoice, bool saveDataPresent,
                               i18n::Language language, SDL_Color accent,
                               bool showFavorite) {
  fill(renderer, 0, 0, kCanvasWidth, kCanvasHeight, {3, 7, 16, 65});
  drawMenu(renderer, entry, selectedAction, saveDataPresent, language, accent,
           showFavorite);
  if (dialog == ManagementDialog::ConfirmRemoveRom ||
      dialog == ManagementDialog::ConfirmDeleteSave) {
    drawConfirmation(renderer, entry, dialog, confirmationChoice, language,
                     accent);
  } else if (dialog == ManagementDialog::Info) {
    drawInfo(renderer, entry, saveDataPresent, language, accent);
  }
}

int managementActionAt(float x, float y, bool showFavorite) {
  return managementLayout(showFavorite ? kManagementActionCount
                                       : kManagementShelfActionCount)
      .actions.hit(x, y);
}

int confirmationChoiceAt(float x, float y) {
  return dialogChoiceAt(dialogLayout(), x, y);
}

bool managementInfoBackAt(float x, float y) {
  // The info sheet is centred and independent of the drawer's row count.
  return managementLayout(kManagementActionCount).infoBack.contains(x, y);
}

} // namespace launcher::ui

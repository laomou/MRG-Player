#include "ui/PauseMenuScreen.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <vector>

#include "i18n/CoreOptionText.hpp"
#include "i18n/Localization.hpp"
#include "ui/Primitives.hpp"
#include "ui/Row.hpp"

namespace launcher::ui {
namespace {
using i18n::TextId;
using i18n::tr;

// The drawer hugs the right edge and takes whatever height the canvas offers,
// so a taller device grows the list instead of scaling it. On the 1280x720
// desktop canvas every rectangle here is the old hand-written one.
struct PauseLayout {
  PanelLayout panel;
  LinearLayout actions;
  LinearLayout videoRows;
  LinearLayout slots;
  Rect thumbnail;
  Rect toast;
};

const PauseLayout &pauseLayout() {
  static const PauseLayout layout = [] {
    constexpr float kMargin = 57.0f;
    constexpr float kPanelWidth = 442.0f;
    // The card is exactly as tall as its eight rows: it floats in the middle
    // of the canvas instead of running the full height with a key legend under
    // the last row.
    constexpr float kTopInset = 30.0f;
    constexpr float kBottomInset = 19.0f;
    constexpr float kHeaderHeight = 91.0f;
    constexpr float kGap = 13.0f;
    constexpr float kRowsTop = 130.0f;
    constexpr float kRowHeight = 32.0f;
    constexpr float kRowGap = 2.0f;
    const float rowsHeight =
        kPauseActionCount * kRowHeight + (kPauseActionCount - 1) * kRowGap;
    const float panelHeight = kTopInset + kHeaderHeight + 2 * kGap + kRowsTop +
                              rowsHeight + kBottomInset;
    const float width = static_cast<float>(kCanvasWidth);
    const float height = static_cast<float>(kCanvasHeight);
    const Rect bounds{width - kMargin - kPanelWidth, (height - panelHeight) / 2,
                      kPanelWidth, panelHeight};
    const PanelLayout panel = panelLayout(
        bounds, bounds.inset(29, kTopInset, 29, kBottomInset), kHeaderHeight, 0,
        kGap);
    const Rect &content = panel.content;
    PauseLayout out;
    out.panel = panel;
    out.slots = equalColumns({content.x, content.y + 34, content.w, 46},
                             kStateSlotCount, 10);
    // Eight rows fit without touching the footer, even on the shorter desktop.
    out.actions = {{content.x, content.y + 130, content.w, 32},
                   kPauseActionCount, 2};
    out.videoRows = {{content.x, content.y + 53, content.w, 56},
                     kPauseVideoRowCount, 8};
    // The card floats over the dimmed picture in the gutter left of the drawer.
    out.thumbnail = {std::max(24.0f, bounds.x - 240), 221, 214, 248};
    // The toast centres on that same gutter instead of running under the panel.
    const float toastWidth = std::min(496.0f, std::max(0.0f, bounds.x - 96));
    out.toast = {(bounds.x - toastWidth) / 2, height - 112, toastWidth, 46};
    return out;
  }();
  return layout;
}

struct CoreOptionsLayout {
  PanelLayout panel;
  LinearLayout rows;
};

// A core can declare a handful of options or dozens. The card shows at most
// six rows and scrolls the rest, but its height follows the rows that are
// actually visible instead of borrowing the pause menu's eight-row height.
CoreOptionsLayout coreOptionsLayout(int total) {
  constexpr float kTopInset = 30.0f;
  constexpr float kBottomInset = 24.0f;
  constexpr float kHeaderHeight = 91.0f;
  constexpr float kGap = 13.0f;
  constexpr float kRowsTop = 53.0f;
  constexpr float kRowHeight = 40.0f;
  constexpr float kRowGap = 5.0f;
  constexpr float kProgressGap = 23.0f;
  constexpr float kProgressHeight = 16.0f;
  const int visible = std::clamp(total, 0, kPauseCoreOptionRows);
  const float rowsHeight =
      visible > 0 ? visible * kRowHeight + (visible - 1) * kRowGap : 0.0f;
  // panelLayout() inserts the gap before the footer, so count it once here.
  const float panelHeight = kTopInset + kHeaderHeight + kGap + kRowsTop +
                            rowsHeight + kProgressGap + kProgressHeight +
                            kBottomInset;
  const Rect &base = pauseLayout().panel.bounds;
  const Rect bounds{base.x, (kCanvasHeight - panelHeight) / 2, base.w,
                    panelHeight};
  const PanelLayout panel = panelLayout(
      bounds, bounds.inset(29, kTopInset, 29, kBottomInset), kHeaderHeight,
      kProgressHeight, kGap);
  CoreOptionsLayout out;
  out.panel = panel;
  out.rows = {{panel.content.x, panel.content.y + kRowsTop, panel.content.w,
               kRowHeight},
              visible, kRowGap};
  return out;
}

void drawSidebar(SDL_Renderer *renderer, const PanelLayout &panel,
                 const std::string &subtitle, i18n::Language language,
                 SDL_Color accent) {
  fill(renderer, 0, 0, kCanvasWidth, kCanvasHeight, {2, 5, 12, 64});
  drawPanel(renderer, panel.bounds, 28, {12, 21, 37, 225});
  const Rect header = panel.header;
  rounded(renderer, header.x, header.y, 4, 32, 2, accent);
  text(renderer, header.x + 20, header.y + 2,
       tr(TextId::PauseTitle, language), 2, accent);
  text(renderer, header.x, header.y + 54,
       fitText(subtitle, static_cast<int>(header.w), 3), 3,
       {245, 247, 252, 255});
  fill(renderer, header.x, header.bottom(), header.w, 1,
       {255, 255, 255, 30});
}

} // namespace

SDL_Keycode pausePanelKey(const SDL_Event &event) {
  if (event.type == SDL_KEYDOWN && event.key.repeat == 0)
    return event.key.keysym.sym;
  if (event.type != SDL_CONTROLLERBUTTONDOWN)
    return SDLK_UNKNOWN;
  switch (event.cbutton.button) {
  case SDL_CONTROLLER_BUTTON_DPAD_UP: return SDLK_UP;
  case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return SDLK_DOWN;
  case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return SDLK_LEFT;
  case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return SDLK_RIGHT;
  case SDL_CONTROLLER_BUTTON_A: return SDLK_RETURN;
  case SDL_CONTROLLER_BUTTON_B:
  case SDL_CONTROLLER_BUTTON_BACK: return SDLK_ESCAPE;
  default: return SDLK_UNKNOWN;
  }
}

ActionList pauseActions(bool quitAfterGame, i18n::Language language) {
  std::array<TextId, kPauseActionCount> labels{
      TextId::ResumeGame, TextId::SaveState, TextId::LoadState,
      TextId::ConsoleReset, TextId::Display, TextId::CoreOptions,
      TextId::ControlHelp, TextId::ReturnToLibrary};
  if (quitAfterGame)
    labels.back() = TextId::Quit;
  std::vector<ActionItem> items;
  for (int id = 0; id < kPauseActionCount; ++id)
    items.push_back({id, tr(labels[id], language), {}});
  ActionRowStyle style;
  style.radius = 16.0f;
  style.textInset = 20.0f;
  style.idlePlate = {255, 255, 255, 16};
  ActionList list;
  list.update(pauseLayout().actions, std::move(items), style);
  return list;
}

void drawPauseMenu(
    SDL_Renderer *renderer, std::string_view gameTitle,
    const ActionList &actions,
    int stateSlot,
    const std::array<StateSlotView, kStateSlotCount> &slots,
    std::string_view feedback, Uint64 feedbackUntil, i18n::Language language,
    const config::InputPrompts &prompts, SDL_Color accent) {
  const StateSlotView &current = slots[static_cast<std::size_t>(
      std::clamp(stateSlot, 0, kStateSlotCount - 1))];
  const PauseLayout &layout = pauseLayout();
  const PanelLayout &panel = layout.panel;
  drawSidebar(renderer, panel, std::string(gameTitle), language, accent);
  text(renderer, panel.content.x, panel.content.y + 5,
       tr(TextId::StateSlot, language), 1, {174, 188, 208, 255});
  for (int slot = 0; slot < kStateSlotCount; ++slot) {
    const Rect bounds = layout.slots.item(slot);
    const float x = bounds.x;
    const bool selected = slot == stateSlot;
    rounded(renderer, bounds.x, bounds.y, bounds.w, bounds.h, 12,
            selected ? accent
                     : SDL_Color{255, 255, 255, 18});
    centeredText(
        renderer, static_cast<int>(x + bounds.w / 2),
        static_cast<int>(bounds.y + 12), std::to_string(slot + 1), 2,
        selected ? SDL_Color{23, 23, 38, 255} : SDL_Color{230, 235, 245, 255});
  }
  circle(renderer, static_cast<int>(panel.content.x + 4),
         static_cast<int>(panel.content.y + 106), 4,
         current.present ? SDL_Color{132, 220, 157, 255}
                         : SDL_Color{142, 155, 179, 255});
  text(renderer, static_cast<int>(panel.content.x + 16),
       static_cast<int>(panel.content.y + 97),
       tr(current.present ? TextId::StateAvailable : TextId::StateEmpty,
          language),
       1, {184, 204, 212, 255});
  // The frame-step legend names the action first, then the binding; it sits on
  // the slot heading row so it never crowds the action list.
  drawHintRow(renderer, panel.content.right(), panel.content.y,
              {{tr(TextId::FrameStep, language), prompts.frameStep, false}},
              accent);

  // Thumbnail card for the focused slot, parked over the dimmed game picture.
  if (current.present) {
    const float kCardX = layout.thumbnail.x;
    const float kCardY = layout.thumbnail.y;
    const float kCardWidth = layout.thumbnail.w;
    const float kCardHeight = layout.thumbnail.h;
    rounded(renderer, kCardX, kCardY, kCardWidth, kCardHeight, 20,
            {8, 16, 31, 245});
    rounded(renderer, kCardX + 6, kCardY + 6, kCardWidth - 12, 192, 14,
            {3, 7, 18, 255});
    if (current.thumbnail != nullptr) {
      drawTexture(renderer, current.thumbnail, kCardX + 6.0f, kCardY + 6.0f,
                  205.0f, 192.0f);
    }
    if (!current.savedAt.empty()) {
      text(renderer, static_cast<int>(kCardX + 10.0f),
           static_cast<int>(kCardY + 205.0f),
           std::string(tr(TextId::StateSavedAt, language)) + " " +
               current.savedAt,
           1,
           {184, 204, 212, 255});
    }
    if (!current.playTime.empty()) {
      text(renderer, static_cast<int>(kCardX + 10.0f),
           static_cast<int>(kCardY + 224.0f), current.playTime, 1,
           accent);
    }
  }
  actions.draw(renderer, accent);

  // No key legend under the list: CONTINUE and the leave action are rows of
  // their own, so a strip naming the same two keys would repeat them.

  if (SDL_GetTicks64() < feedbackUntil && !feedback.empty()) {
    const Rect &toast = layout.toast;
    rounded(renderer, toast.x, toast.y, toast.w, toast.h, 14, {3, 8, 20, 245});
    centeredText(renderer, static_cast<int>(toast.centerX()),
                 static_cast<int>(toast.y + 13), std::string(feedback), 2,
                 accent);
  }
}

int pauseSlotAt(float x, float y) {
  return pauseLayout().slots.hit(x, y);
}

int pauseVideoRowAt(float x, float y) {
  return pauseLayout().videoRows.hit(x, y);
}

void drawPauseVideoPanel(SDL_Renderer *renderer, int row,
                         const PauseVideoState &video, i18n::Language language,
                         SDL_Color accent) {
  const PauseLayout &layout = pauseLayout();
  const PanelLayout &panel = layout.panel;
  drawSidebar(renderer, panel, tr(TextId::GameDisplayTitle, language),
              language, accent);

  TextId aspectId = TextId::AspectPixel;
  if (video.aspect == 1)
    aspectId = TextId::AspectScreen4x3;
  else if (video.aspect == 2)
    aspectId = TextId::AspectPixels8x7;
  const std::string aspect = tr(aspectId, language);

  const std::array<std::string, kPauseVideoRowCount> titles{
      tr(TextId::AspectRatio, language), tr(TextId::IntegerScale, language),
      tr(TextId::Overscan, language), tr(TextId::UseGlobalDefaults, language)};
  const std::array<std::string, kPauseVideoRowCount> values{
      aspect, tr(video.integerScale ? TextId::On : TextId::Off, language),
      std::to_string(video.overscan) + " px",
      tr(video.overrideEnabled ? TextId::Off : TextId::On, language)};

  for (int index = 0; index < kPauseVideoRowCount; ++index) {
    const Rect bounds = layout.videoRows.item(index);
    const float y = bounds.y;
    const bool selected = index == row;
    drawFocusablePlate(renderer, bounds.x, bounds.y, bounds.w, bounds.h,
                       14,
                       selected ? accent : SDL_Color{255, 255, 255, 16},
                       selected);
    text(renderer, static_cast<int>(panel.content.x + 16),
         static_cast<int>(y + 9), titles[index], 2,
         selected ? SDL_Color{24, 24, 39, 255}
                  : SDL_Color{241, 245, 251, 255});
    text(renderer, static_cast<int>(panel.content.right() - 16) -
                       textWidth(values[index], 2),
         static_cast<int>(y + 12), values[index], 2,
         selected ? SDL_Color{24, 24, 39, 255}
                  : accent);
    if (index + 1 == kPauseVideoRowCount) {
      text(renderer, static_cast<int>(panel.content.x + 16),
           static_cast<int>(y + 34),
           tr(TextId::UseGlobalDefaultsDescription, language), 1,
           selected ? SDL_Color{70, 57, 39, 255}
                    : SDL_Color{165, 181, 204, 255});
    }
  }

  const float hintY =
      layout.videoRows.item(kPauseVideoRowCount - 1).bottom() + 26;
  // The hint is a sentence, not a label: truncating it hid the one instruction
  // that explains how to follow the launcher's defaults. Split it at a space
  // when it does not fit, and only fall back to eliding one impossible word.
  const std::string hint = tr(TextId::UseGlobalDefaultsHint, language);
  const int hintWidth = static_cast<int>(panel.content.w);
  std::string first = hint;
  std::string second;
  if (textWidth(hint, 1) > hintWidth) {
    std::size_t split = std::string::npos;
    for (std::size_t space = hint.find(' '); space != std::string::npos;
         space = hint.find(' ', space + 1)) {
      if (textWidth(hint.substr(0, space), 1) <= hintWidth) split = space;
    }
    if (split != std::string::npos) {
      first = hint.substr(0, split);
      second = hint.substr(split + 1);
    } else {
      first = fitText(hint, hintWidth, 1);
    }
  }
  text(renderer, static_cast<int>(panel.content.x), static_cast<int>(hintY),
       first, 1, {165, 181, 204, 255});
  if (!second.empty())
    text(renderer, static_cast<int>(panel.content.x),
         static_cast<int>(hintY + 22), fitText(second, hintWidth, 1), 1,
         {165, 181, 204, 255});

}

int pauseActionAt(float x, float y) {
  return pauseLayout().actions.hit(x, y);
}

int pauseCoreOptionAt(float x, float y, int scroll, int total) {
  if (total <= 0)
    return -1;
  const int row = coreOptionsLayout(total).rows.hit(x, y);
  return row < 0 ? -1 : scroll + row;
}

Rect pauseCoreOptionsPanelRect(int total) {
  return coreOptionsLayout(total).panel.bounds;
}

void drawPauseCoreOptionsPanel(SDL_Renderer *renderer, int cursor, int scroll,
                               const runtime::CoreOptionList &options,
                               i18n::Language language, SDL_Color accent) {
  const int total = static_cast<int>(options.size());
  const CoreOptionsLayout layout = coreOptionsLayout(total);
  const PanelLayout &panel = layout.panel;
  drawSidebar(renderer, panel, tr(TextId::CoreOptions, language), language,
              accent);

  if (total == 0) {
    text(renderer, static_cast<int>(panel.content.x),
         static_cast<int>(panel.content.y + 8),
         fitText(tr(TextId::CoreOptionsEmpty, language),
                 static_cast<int>(panel.content.w), 2),
         2, {165, 181, 204, 255});
  } else {
    const int offset =
        std::clamp(scroll, 0, std::max(0, total - layout.rows.count));
    for (int row = 0; row < layout.rows.count; ++row) {
      const int index = offset + row;
      if (index >= total)
        break;
      const runtime::CoreOption &option =
          options[static_cast<std::size_t>(index)];
      const bool selected = index == cursor;
      const Rect bounds = layout.rows.item(row);
      const float y = bounds.y;
      drawFocusablePlate(renderer, bounds.x, bounds.y, bounds.w, bounds.h, 14,
                         selected ? accent : SDL_Color{255, 255, 255, 16},
                         selected);
      const std::string label =
          i18n::coreOptionLabel(option.key, option.label, language);
      text(renderer, static_cast<int>(panel.content.x + 16),
            static_cast<int>(y + 10),
            fitText(label, static_cast<int>(panel.content.w / 2), 2), 2,
           selected ? SDL_Color{24, 24, 39, 255}
                    : SDL_Color{241, 245, 251, 255});
      std::string value;
      if (option.selected < option.values.size()) {
        const runtime::CoreOptionValue &entry = option.values[option.selected];
        value = i18n::coreOptionValue(entry.value, entry.label, language);
      }
      value = fitText(value, static_cast<int>(panel.content.w * 19 / 48), 2);
      text(renderer, static_cast<int>(panel.content.right() - 16) -
                         textWidth(value, 2),
           static_cast<int>(y + 10), value, 2,
           selected ? SDL_Color{24, 24, 39, 255}
                    : accent);
    }
    text(renderer, static_cast<int>(panel.content.x),
         static_cast<int>(panel.footer.y),
         std::to_string(cursor + 1) + " / " + std::to_string(total), 1,
         {165, 181, 204, 255});
  }
}

} // namespace launcher::ui

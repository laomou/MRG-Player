#include "ui/HomeScreen.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

#include "game/GamePlatform.hpp"
#include "i18n/Localization.hpp"
#include "model/Game.hpp"
#include "ui/Dialog.hpp"
#include "ui/Primitives.hpp"

namespace launcher::ui {
namespace {

// One accent for every screen, so the cards step back and let the box art say
// which console a game came from; only the corner badge wears the accent.
constexpr SDL_Color kCardTop{31, 42, 68, 255};
constexpr SDL_Color kCardBottom{9, 17, 36, 255};

// Two or three letters, so the badge fits the narrowest card.
const char *platformBadge(game::GamePlatform platform) {
  switch (platform) {
  case game::GamePlatform::Nes:
    return "FC";
  case game::GamePlatform::Gba:
    return "GBA";
  case game::GamePlatform::Snes:
    return "SFC";
  case game::GamePlatform::GameBoy:
    return "GB";
  case game::GamePlatform::Genesis:
    return "MD";
  case game::GamePlatform::Unknown:
    break;
  }
  return "?";
}

constexpr float kMaximumCardWidth = 199.0f;
// One row of cards. The first screen shows four whole cards and the beginning
// of the fifth, so the shelf reads as a continuous strip instead of a page.
constexpr int kHomeRows = 1;
constexpr int kHomePageSize = kHomeColumns * kHomeRows;
// The shelf keeps ten game positions; the More tile follows them, so a large
// library still opens the cover wall from a predictable place.
constexpr int kHomeMaxCards = 10;

// The shelf reads its margins from the canvas edges and its footer stack from
// the bottom edge. The same numbers copied into a 4:3 canvas would only fit by
// scaling the whole screen by 0.8, which is what turned the interface blurry on
// the handheld; letting the shelf absorb the difference keeps every pixel and
// every glyph at its natural size.
struct HomeLayout {
  float marginX = 0.0f;
  float centerX = 0.0f;
  float headerY = 0.0f;      // the two header pills
  float headerHeight = 0.0f;
  float brandX = 0.0f;
  float brandY = 0.0f;
  float brandTitleY = 0.0f;
  float brandSubtitleY = 0.0f;
  float sectionLabelY = 0.0f;
  float sectionTitleY = 0.0f;
  float sectionSubtitleY = 0.0f;
  float gridTop = 0.0f;
  float gridX = 0.0f;
  float gridRight = 0.0f;
  float gridGap = 0.0f;
  float cardWidth = 0.0f;
  float cardHeight = 0.0f;
  float rowLeft = 0.0f;
  float rowRight = 0.0f;
  float captionY = 0.0f;     // the selected game's title
  float captionWidth = 0.0f;
  float playTimeY = 0.0f;
  float dividerY = 0.0f;
  float footerY = 0.0f;
  float footerRight = 0.0f;
  float toastX = 0.0f;
  float toastWidth = 0.0f;
};

HomeLayout homeLayout() {
  HomeLayout layout;
  const float width = static_cast<float>(kCanvasWidth);
  const float height = static_cast<float>(kCanvasHeight);
  layout.centerX = width * 0.5f;
  // 46 of 1024: the same margin the design uses for the grid and the section
  // heading, so the footer line and the cards share one left edge.
  layout.marginX = std::round(width * (58.0f / 1024.0f));
  layout.brandX = layout.marginX;
  layout.brandY = 16.0f;
  layout.brandTitleY = 12.0f;
  layout.brandSubtitleY = 49.0f;
  layout.headerY = 16.0f;
  layout.headerHeight = 46.0f;
  layout.sectionLabelY = std::round(height * (76.0f / 768.0f));
  layout.sectionTitleY = std::round(height * (98.0f / 768.0f));
  layout.sectionSubtitleY = std::round(height * (136.0f / 768.0f));
  layout.gridGap = std::round(width * (9.0f / 1024.0f));
  layout.rowLeft = layout.marginX;
  layout.rowRight = width - layout.marginX;
  layout.gridX = layout.rowLeft;
  layout.gridRight = layout.rowRight;
  // The design pins one card at 199 x 276 on the 1024 canvas; the fifth starts
  // at 890 and is deliberately cut by the screen edge.
  layout.cardWidth = std::round(width * (199.0f / 1024.0f));
  layout.cardHeight = std::round(layout.cardWidth * (276.0f / 199.0f));
  layout.gridTop = std::round(height * (220.0f / 768.0f));
  layout.footerRight = layout.rowRight;
  // The footer stack is measured up from the bottom edge; the selected game
  // and its play time share the line above the divider, like the design.
  layout.footerY = height - 60.0f;
  layout.dividerY = height - 78.0f;
  layout.captionY = height - 132.0f;
  layout.playTimeY = layout.captionY;
  layout.captionWidth =
      std::min(920.0f, layout.rowRight - layout.rowLeft);
  layout.toastWidth = std::min(506.0f, layout.rowRight - layout.rowLeft);
  layout.toastX = layout.centerX - layout.toastWidth * 0.5f;
  return layout;
}
struct CardBox {
  float x = 0.0f;
  float y = 0.0f;
  float width = 0.0f;
  float height = 0.0f;
};

// The two header pills are sized from their labels and anchored against the
// right margin, so a longer translation never runs past the edge of the
// canvas; with the current Chinese labels the pair keeps its old geometry.
SDL_FRect pillRect(const HomeLayout &layout, bool settings,
                    i18n::Language language, std::size_t count) {
  using i18n::TextId;
  using i18n::tr;
  const int libraryLabel = textWidth(tr(TextId::Library, language), 2);
  const int settingsLabel = textWidth(tr(TextId::Settings, language), 2);
  const int countLabel = textWidth(std::to_string(count), 1);
  const float settingsWidth =
      std::max(148.0f, 36.0f + static_cast<float>(settingsLabel) + 16.0f);
  const float libraryWidth =
      std::max(220.0f, 36.0f + static_cast<float>(libraryLabel) + 13.0f +
               static_cast<float>(countLabel) + 16.0f);
  const float settingsX = layout.rowRight - settingsWidth;
  if (settings)
    return SDL_FRect{settingsX, layout.headerY, settingsWidth,
                     layout.headerHeight};
  return SDL_FRect{settingsX - 13.0f - libraryWidth, layout.headerY,
                   libraryWidth, layout.headerHeight};
}

// One cell of the single-row shelf. The selected card grows a little around
// its centre, so the ring has room without shifting its neighbours.
CardBox gridCardBox(const HomeLayout &layout, int slot, bool selected) {
  const float scale = selected ? 1.04f : 1.0f;
  const float width = layout.cardWidth * scale;
  const float height = layout.cardHeight * scale;
  const float centreX = layout.gridX +
                        static_cast<float>(slot) *
                            (layout.cardWidth + layout.gridGap) +
                        layout.cardWidth * 0.5f;
  const float centreY = layout.gridTop + layout.cardHeight * 0.5f;
  return {centreX - width * 0.5f, centreY - height * 0.5f, width, height};
}

// A title over box art needs contrast, but a solid plate reads as a black bar.
// Fading the card's bottom instead keeps the art readable and the corners stay
// round, because every row is inset by the radius the card already uses.
void drawTitleScrim(SDL_Renderer *renderer, float x, float y, float width,
                    float height, float radius, Uint8 strength) {
  drawCardScrim(renderer, x, y + height * 0.50f, width, height * 0.50f,
                radius, {4, 6, 16, 255}, strength, 1.6f);
}

void drawCard(SDL_Renderer *renderer, const CardBox &box, bool selected,
              bool focused, float focusOpacity, SDL_Color accent,
              const library::GameEntry *entry, CoverSource *covers) {
  const float x = box.x;
  // The selected card sits still: the highlight does the work. A vertical
  // float here only moved it a fraction of a pixel per frame, which the
  // rasteriser turned into a one-pixel hop every few frames.
  const float y = box.y;
  const float width = box.width;
  const float height = box.height;
  const Uint8 alpha = selected ? 255 : 150;
  const float unit = width / kMaximumCardWidth;
  const float radius = (selected ? 22.0f : 18.0f) * unit;

  if (entry == nullptr) {
    drawCardSlot(renderer, x, y, width, height, radius, {13, 20, 36, 255},
                 {19, 28, 48, 255});
    if (focused)
      drawFocusRing(renderer, x, y, width, height, radius, focusOpacity);
    return;
  }

  SDL_Texture *art =
      covers != nullptr ? covers->cover(renderer, *entry) : nullptr;
  if (art != nullptr) {
    // The art already carries rounded corners, so it can sit under the title
    // plate untouched; the plate hides whatever the crop would show there.
    SDL_SetTextureAlphaMod(art, alpha);
    drawTexture(renderer, art, x, y, width, height);
    SDL_SetTextureAlphaMod(art, 255);
  } else {
    drawCardPanel(renderer, x, y, width, height, radius, kCardTop, kCardBottom,
                  alpha);
  }

  const float margin = 12.0f * unit;
  // The console badge owns the top-right corner, so the favourite marker moves
  // to the left where it never fights with it.
  if (entry->favorite) {
    const float badge = 28.0f * unit;
    circle(renderer, static_cast<int>(x + badge), static_cast<int>(y + badge),
           16.0f * unit, {255, 220, 114, static_cast<Uint8>(alpha * 0.9f)});
    centeredText(renderer, static_cast<int>(x + badge),
                 static_cast<int>(y + badge - 7.0f * unit), "*", 2,
                 {18, 18, 33, alpha});
  }

  // Box art is busy and a solid plate reads as a black bar across the bottom of
  // the card, so the title sits on a fade that follows the rounded corners and
  // keeps the art visible underneath.
  drawTitleScrim(renderer, x, y, width, height, radius,
                 art != nullptr ? 246 : static_cast<Uint8>(alpha * 0.85f));
  const int scale = selected && width >= 240.0f ? 3 : 2;
  // The dimmed cards keep a brighter title than the rest of the card so the
  // name stays readable over the art.
  const Uint8 titleAlpha = selected ? 255 : 220;
  centeredGlyph(renderer, static_cast<int>(x + width * 0.5f),
                static_cast<int>(y + height - margin - 14.0f),
                fitText(entry->title, static_cast<int>(width - margin * 2.0f),
                         scale),
                scale, {255, 255, 255, titleAlpha});

  // The console badge: a small mark in the corner instead of a second line of
  // text, so the card says what it is without shouting it.
  const char *badgeLabel = platformBadge(entry->platform);
  const float badgeHeight = 20.0f * unit;
  const float badgeWidth =
      std::max(badgeHeight,
               static_cast<float>(textWidth(badgeLabel, 1)) + 10.0f * unit);
  const float badgeX = x + width - margin - badgeWidth;
  const float badgeY = y + margin;
  rounded(renderer, badgeX, badgeY, badgeWidth, badgeHeight,
          badgeHeight * 0.5f,
          {accent.r, accent.g, accent.b, static_cast<Uint8>(alpha * 0.85f)});
  centeredGlyph(renderer, static_cast<int>(badgeX + badgeWidth * 0.5f),
                static_cast<int>(badgeY + badgeHeight * 0.5f), badgeLabel, 1,
                {10, 15, 28, alpha});
  // Selection fills the card and scales it up; the ring says the direction keys
  // are on it, so it fades away when they move to a pill or a footer action.
  if (focused)
    drawFocusRing(renderer, x, y, width, height, radius, focusOpacity);
}

// The tile at the end of the shelf is not a card: a ring and four squares say
// "there is more" without pretending to be a game. There is no outline
// primitive, so the band is filled row by row the way circle() is: stroking it
// in short radial segments left gaps wherever the rounding landed the segment
// ends on a new pixel, and the ring read as a dotted outline.
void drawRing(SDL_Renderer *renderer, float centreX, float centreY, float radius,
              float thickness, SDL_Color color) {
  if (renderer == nullptr || radius <= 0.0f || thickness <= 0.0f)
    return;
  SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
  const float inner = std::max(0.0f, radius - thickness * 0.5f);
  const float outer = radius + thickness * 0.5f;
  const int firstRow = static_cast<int>(std::lround(centreY - outer));
  const int rows = std::max(1, static_cast<int>(std::lround(outer * 2.0f)));
  // Four samples per row, blended once through the row's alpha, so the edge is
  // soft without the band being painted over itself four times.
  constexpr int kRowSamples = 4;
  for (int row = 0; row < rows; ++row) {
    const float rowTop = static_cast<float>(firstRow + row);
    int covered = 0;
    float widest = 0.0f;
    float hole = 0.0f;
    for (int part = 0; part < kRowSamples; ++part) {
      const float offset =
          rowTop + (static_cast<float>(part) + 0.5f) / kRowSamples - centreY;
      const float distance = std::abs(offset);
      if (distance >= outer)
        continue;
      ++covered;
      widest = std::max(widest, std::sqrt(outer * outer - distance * distance));
      if (distance < inner)
        hole = std::max(hole, std::sqrt(inner * inner - distance * distance));
    }
    if (covered == 0)
      continue;
    SDL_Color shade = color;
    shade.a = static_cast<Uint8>(std::lround(static_cast<float>(color.a) *
                                            covered / kRowSamples));
    SDL_SetRenderDrawColor(renderer, shade.r, shade.g, shade.b, shade.a);
    const int leftOuter = static_cast<int>(std::lround(centreX - widest));
    const int leftInner = static_cast<int>(std::lround(centreX - hole));
    const int rightInner = static_cast<int>(std::lround(centreX + hole));
    const int rightOuter = static_cast<int>(std::lround(centreX + widest));
    if (leftInner > leftOuter)
      SDL_RenderDrawLine(renderer, leftOuter, firstRow + row, leftInner - 1,
                         firstRow + row);
    if (rightOuter > rightInner)
      SDL_RenderDrawLine(renderer, rightInner, firstRow + row, rightOuter - 1,
                         firstRow + row);
  }
}

void drawMoreTile(SDL_Renderer *renderer, const CardBox &box, bool selected,
                  bool focused, float focusOpacity, SDL_Color accent,
                  i18n::Language language) {
  const float centreX = box.x + box.width * 0.5f;
  // The disc and its label read as one mark, so the pair is centred in the
  // cell instead of the disc alone: a disc centred on its own left the label
  // pinned to the cell's top edge with barely a hair of air under it.
  const float radius = box.width * 0.35f;
  const float focusRadius = radius + radius * 0.18f;
  const float labelHeight = 20.0f;
  // The label keeps its distance to the focus ring, not to the disc: most of a
  // gap measured from the disc went on the ring itself, so the text ended up
  // resting on the tile whenever the shelf had it selected.
  const float labelGap = box.width * 0.10f + (focusRadius - radius) + 1.0f;
  const float group = labelHeight + labelGap + radius * 2.0f;
  const float groupTop = box.y + (box.height - group) * 0.5f;
  const float centreY = groupTop + labelHeight + labelGap + radius;
  const std::string label =
      i18n::tr(i18n::TextId::MoreGames, language);
  // The label belongs to the tile, not to the row: fit it to the tile's own
  // width so the last column cannot push it through the shelf's clip edge.
  centeredText(renderer, static_cast<int>(centreX),
               static_cast<int>(groupTop),
               fitText(label, static_cast<int>(box.width), 2), 2,
               {255, 255, 255, 255});
  // The ring is the tile's body: a lighter stroke when it is merely on screen,
  // the full accent when it holds the selection.
  const SDL_Color ringColor{accent.r, accent.g, accent.b,
                            static_cast<Uint8>(selected ? 255 : 200)};
  drawRing(renderer, centreX, centreY, radius, 4.0f, ringColor);
  const float square = radius * 0.42f;
  const float gap = radius * 0.14f;
  const float offset = (square + gap) * 0.5f;
  const float corner = square * 0.22f;
  for (int i = 0; i < 4; ++i) {
    const float x = centreX + ((i % 2) == 0 ? -offset : offset) - square * 0.5f;
    const float y = centreY + (i < 2 ? -offset : offset) - square * 0.5f;
    rounded(renderer, x, y, square, square, corner, accent);
  }
  if (focused) {
    // A second, whiter ring outside the accent one, so the tile reads as chosen
    // even when the accent is close to the background. It keeps a real gap:
    // hugging the accent stroke made the two rings read as one thick outline.
    drawRing(renderer, centreX, centreY, focusRadius, 2.0f,
             {255, 255, 255, static_cast<Uint8>(235.0f * focusOpacity)});
  }
}

// The keys the shelf answers to, written as a legend rather than a row of
// buttons: the cards stay the only thing the direction keys act on, so the
// strip never takes focus and the pointer never has to aim at a word. One word
// per key, because the shelf above already says which game it is. B always
// leaves the launcher, so its hint stays even on an empty slot.
std::vector<Hint> footerHints(bool hasGame, bool moreSelected, HomeFocus focus,
                              i18n::Language language,
                              const config::InputPrompts &prompts) {
  std::vector<Hint> hints;
  hints.push_back(
      {i18n::tr(i18n::TextId::Quit, language), prompts.back, false});
  if (focus == HomeFocus::Pills) {
    // A pill is opened, not managed: X OPTIONS belongs to a game card and used
    // to appear here even though it did nothing on the pill.
    hints.push_back(
        {i18n::tr(i18n::TextId::ConfirmControl, language), prompts.confirm,
         true});
  } else if (moreSelected) {
    // The tile opens the cover wall: there is nothing to manage yet, so it
    // only names the one button that does something on it.
    hints.push_back(
        {i18n::tr(i18n::TextId::ConfirmControl, language), prompts.confirm,
         true});
  } else if (hasGame) {
    // Confirming is the primary action, so it sits on the right where every
    // other screen puts it; the drawer is secondary and takes the middle slot.
    hints.push_back({i18n::tr(i18n::TextId::HintOptions, language),
                     prompts.options, false});
    hints.push_back(
        {i18n::tr(i18n::TextId::ConfirmControl, language), prompts.confirm,
         true});
  }
  return hints;
}

} // namespace

void drawHome(SDL_Renderer *renderer, int selectedGame, Uint64 toastUntil, std::string_view toastMessage, int startupPage,
              i18n::Language language, const library::GameLibrary &gameLibrary,
              const config::InputPrompts &prompts, HomeFocus focus,
              int focusedPill, float rowOffset,
              float focusOpacity, SDL_Color accent, CoverSource *covers,
              bool showFooter, bool showPills) {
  using i18n::TextId;
  using i18n::tr;
  (void)rowOffset;
  // Four game cells; when the last page would otherwise end on a bare cell,
  // the tile opens the cover wall. The selection may rest on any of them: an
  // empty card says nothing, and the tile only offers the one action it has.
  const int cellCount = homeSlotCount(gameLibrary);
  const int moreSlot = homeMoreSlot(gameLibrary);
  selectedGame = std::clamp(selectedGame, 0, cellCount - 1);
  const bool libraryEmpty = gameLibrary.entries().empty();
  const bool moreSelected = moreSlot >= 0 && selectedGame == moreSlot;
  const library::GameEntry *selectedEntry =
      selectedGame < static_cast<int>(gameLibrary.entries().size())
          ? &gameLibrary.entries()[static_cast<std::size_t>(selectedGame)]
          : nullptr;
  // The background is the launcher's own, not the selected game's: one accent
  // paints every screen so the chrome never changes colour with the library.
  Game style{};
  style.top = kCardTop;
  style.bottom = kCardBottom;
  style.accent = accent;

  SDL_Texture *wallpaper =
      covers != nullptr && selectedEntry != nullptr
          ? covers->wallpaper(renderer, *selectedEntry)
          : nullptr;
  const HomeLayout layout = homeLayout();
  drawBackground(renderer, style, wallpaper);
  rounded(renderer, layout.brandX, layout.brandY, 4, 22, 2, style.accent);
  text(renderer, static_cast<int>(layout.brandX) + 16,
       static_cast<int>(layout.brandTitleY), "MRG PLAYER", 6,
       {255, 255, 255, 255});
  const std::size_t libraryCount = gameLibrary.entries().size();
  const SDL_FRect libraryPill = pillRect(layout, false, language, libraryCount);
  const SDL_FRect settingsPill = pillRect(layout, true, language, libraryCount);
  const int pillCenterY =
      static_cast<int>(layout.headerY + layout.headerHeight * 0.5f);
  const int pillLabelY = static_cast<int>(layout.headerY) + 8;
  const int pillCountY = static_cast<int>(layout.headerY) + 15;
  if (showPills) {
    if (libraryPillVisible()) {
      rounded(renderer, libraryPill.x, libraryPill.y, libraryPill.w,
              libraryPill.h, 23, {4, 10, 26, 145});
      circle(renderer, libraryPill.x + 26, pillCenterY, 12, style.accent);
      text(renderer, static_cast<int>(libraryPill.x) + 19, pillLabelY, "+", 2,
           {18, 18, 33, 255});
      text(renderer, static_cast<int>(libraryPill.x) + 48, pillLabelY,
           tr(TextId::Library, language), 2, {255, 255, 255, 255});
      const std::string countLabel = std::to_string(libraryCount);
      text(renderer,
           static_cast<int>(libraryPill.x + libraryPill.w - 29.0f -
                            static_cast<float>(textWidth(countLabel, 1))),
           pillCountY, countLabel, 1, {191, 201, 220, 255});
    }
    rounded(renderer, settingsPill.x, settingsPill.y, settingsPill.w,
            settingsPill.h, 23, {4, 10, 26, 175});
    circle(renderer, settingsPill.x + 26, pillCenterY, 12, {255, 255, 255, 45});
    gearIcon(renderer, settingsPill.x + 26.0f,
             static_cast<float>(pillCenterY), 10.0f, style.accent);
    text(renderer, static_cast<int>(settingsPill.x) + 47, pillLabelY,
         tr(TextId::Settings, language), 2, {255, 255, 255, 255});
    // The pills are buttons too, so they take the same ring when the direction
    // keys are on them. The ring is drawn over the pills rather than under them,
    // because they are translucent and would tint it.
    if (focus == HomeFocus::Pills) {
      const SDL_FRect pill =
          focusedPill == 0 && libraryPillVisible() ? libraryPill : settingsPill;
      drawFocusRing(renderer, pill.x, pill.y, pill.w, pill.h, 23.0f,
                    focusOpacity);
    }
  }

  const TextId sectionTitle =
      libraryEmpty
          ? TextId::GameLibrary
          : (startupPage == 0 ? TextId::ContinuePlaying : TextId::GameLibrary);
  const TextId sectionSubtitle =
      libraryEmpty ? (libraryPillVisible() ? TextId::ChooseRom
                                           : TextId::ChooseRomHandheld)
                   : (startupPage == 0 ? TextId::ContinueSubtitle
                                       : TextId::LibrarySubtitle);
  text(renderer, static_cast<int>(layout.marginX),
       static_cast<int>(layout.sectionLabelY), tr(sectionTitle, language), 1,
       style.accent);
  text(renderer, static_cast<int>(layout.marginX),
       static_cast<int>(layout.sectionTitleY),
       tr(TextId::ChooseYourGame, language), 3, {255, 255, 255, 255});
  text(renderer, static_cast<int>(layout.marginX),
       static_cast<int>(layout.sectionSubtitleY),
       tr(sectionSubtitle, language), 1, {191, 201, 220, 255});

  const bool cardsFocused = focus == HomeFocus::Cards;
  // The page is the block of four cells that holds the selection. Empty cells
  // stay drawn so a short library keeps the same page shape, and the optional
  // More tile takes the first free cell when there is one.
  const int pageCount = std::max(1, (cellCount + kHomePageSize - 1) / kHomePageSize);
  const int page = std::clamp(selectedGame / kHomePageSize, 0, pageCount - 1);
  // The clip runs to the screen edge, not to the right margin, because the
  // fifth card is meant to be cut in half by the panel edge.
  const SDL_Rect gridClip{
      static_cast<int>(layout.gridX - layout.gridGap * 0.5f),
      static_cast<int>(layout.gridTop - layout.gridGap),
      kCanvasWidth - static_cast<int>(layout.gridX) +
          static_cast<int>(layout.gridGap),
      static_cast<int>(layout.cardHeight + layout.gridGap * 2.0f)};
  SDL_RenderSetClipRect(renderer, &gridClip);
  for (int slot = 0; slot < kHomePageSize; ++slot) {
    const int index = page * kHomePageSize + slot;
    const bool selected = index == selectedGame;
    const CardBox box = gridCardBox(layout, slot, selected);
    if (index == moreSlot) {
      drawMoreTile(renderer, box, selected, selected && cardsFocused,
                   focusOpacity, accent, language);
      continue;
    }
    // The More tile ends the shelf: a slot after it would read as a game that
    // failed to load instead of as empty page shape.
    if (moreSlot >= 0 && index > moreSlot)
      break;
    const library::GameEntry *entry =
        index >= 0 && index < static_cast<int>(gameLibrary.entries().size())
            ? &gameLibrary.entries()[static_cast<std::size_t>(index)]
            : nullptr;
    drawCard(renderer, box, selected, selected && cardsFocused, focusOpacity,
             accent, entry, covers);
  }
  // The next page begins one card past the four cells; drawing its first cell
  // here is the half card that tells the player the shelf continues.
  const int peekIndex = (page + 1) * kHomePageSize;
  if (peekIndex < cellCount) {
    const CardBox peek = gridCardBox(layout, kHomePageSize, false);
    if (peekIndex == moreSlot) {
      drawMoreTile(renderer, peek, false, false, focusOpacity, accent, language);
    } else {
      const library::GameEntry *peekEntry =
          peekIndex < static_cast<int>(gameLibrary.entries().size())
              ? &gameLibrary.entries()[static_cast<std::size_t>(peekIndex)]
              : nullptr;
      drawCard(renderer, peek, false, false, focusOpacity, accent, peekEntry,
               covers);
    }
  }
  SDL_RenderSetClipRect(renderer, nullptr);

  // A toast takes the caption's place instead of covering the play time: the
  // two lines would otherwise be laid on top of each other whenever the
  // importer reports back.
  const bool toastVisible =
      SDL_GetTicks64() < toastUntil && !toastMessage.empty();
  if ((selectedEntry != nullptr || moreSelected) && !toastVisible) {
    const std::string caption =
        moreSelected ? tr(TextId::MoreGames, language) : selectedEntry->title;
    const int titleRoom =
        static_cast<int>((layout.rowRight - layout.rowLeft) * 0.62f);
    text(renderer, static_cast<int>(layout.rowLeft),
         static_cast<int>(layout.captionY),
         fitText(caption, titleRoom, 3), 3, style.accent);
    const std::string detail =
        moreSelected
            ? std::string(tr(TextId::MoreSubtitle, language))
            : std::string(platformBadge(selectedEntry->platform)) + "  " +
                  i18n::durationText(selectedEntry->playSeconds, language);
    text(renderer,
         static_cast<int>(layout.rowRight) -
             textWidth(detail, 1),
         static_cast<int>(layout.playTimeY), detail, 1,
         {232, 236, 244, 255});
  }
  // The shelf is the only screen with a legend of its own; the management
  // drawer covers it, so the caller can turn it off. Nothing here takes focus,
  // so the row is always drawn idle.
  if (showFooter) {
    fill(renderer, layout.rowLeft, layout.dividerY,
         layout.rowRight - layout.rowLeft, 1, {255, 255, 255, 24});
    const std::vector<Hint> hints = footerHints(
        selectedEntry != nullptr, moreSelected, focus, language, prompts);
    drawActionRow(renderer, layout.footerRight, layout.footerY, hints);
  }

  if (toastVisible) {
    rounded(renderer, layout.toastX, layout.captionY, layout.toastWidth, 53, 14,
            {4, 8, 22, 235});
    centeredText(renderer, static_cast<int>(layout.centerX),
                 static_cast<int>(layout.captionY + 15),
                 std::string(toastMessage), 2, style.accent);
  }
}


int homeMoreSlot(const library::GameLibrary &library) {
  const std::size_t count = library.entries().size();
  // The first ten games fill fixed shelf positions. Only a library that spills
  // past them grows the More tile, which is the eleventh position.
  if (count <= static_cast<std::size_t>(kHomeMaxCards))
    return -1;
  return kHomeMaxCards;
}

int homeSlotCount(const library::GameLibrary &library) {
  const int count = static_cast<int>(library.entries().size());
  const int moreSlot = homeMoreSlot(library);
  // The shelf itself stops at the tenth game; everything after it lives on the
  // cover wall, so the More tile is the last position rather than an extra one.
  if (moreSlot >= 0)
    return moreSlot + 1;
  // Always expose one full page so empty cells are still part of the page
  // shape.
  return std::max(kHomePageSize, count);
}

std::vector<std::size_t> recentOrder(const library::GameLibrary &library) {
  const auto &entries = library.entries();
  std::vector<std::size_t> order(entries.size());
  for (std::size_t index = 0; index < order.size(); ++index)
    order[index] = index;
  std::stable_sort(order.begin(), order.end(),
                   [&entries](std::size_t left, std::size_t right) {
                     if (entries[left].lastPlayed != entries[right].lastPlayed)
                       return entries[left].lastPlayed >
                              entries[right].lastPlayed;
                     std::string leftTitle = entries[left].title;
                     std::string rightTitle = entries[right].title;
                     for (char &c : leftTitle)
                       c = static_cast<char>(std::tolower(
                           static_cast<unsigned char>(c)));
                     for (char &c : rightTitle)
                       c = static_cast<char>(std::tolower(
                           static_cast<unsigned char>(c)));
                     return leftTitle < rightTitle;
                   });
  return order;
}

namespace {
struct MoreLayout {
  float marginX = 0.0f;
  float rowRight = 0.0f;
  float gridTop = 0.0f;
  float gridBottom = 0.0f;
  float gridX = 0.0f;
  float gridY = 0.0f;
  float gap = 0.0f;
  float gapY = 0.0f;
  float cardWidth = 0.0f;
  float cardHeight = 0.0f;
  int columns = 0;
  int rows = 0;
};

MoreLayout moreLayout() {
  const float width = static_cast<float>(kCanvasWidth);
  const float height = static_cast<float>(kCanvasHeight);
  MoreLayout layout;
  // Two rows of five give the covers more height and more air than the old
  // three-row page. The wall still reads as the same five-column shelf, but ten
  // covers fit per page instead of fifteen.
  layout.marginX = std::round(width * (46.0f / 1024.0f));
  layout.rowRight = width - layout.marginX;
  layout.gridTop = std::round(height * (156.0f / 768.0f));
  layout.gridBottom = std::round(height * (612.0f / 768.0f));
  layout.gap = std::round(width * (9.0f / 1024.0f));
  layout.gapY = std::round(height * (13.0f / 768.0f));
  layout.columns = 5;
  layout.rows = 2;
  const float span = layout.rowRight - layout.marginX;
  const float area = layout.gridBottom - layout.gridTop;
  layout.cardWidth =
      (span - static_cast<float>(layout.columns - 1) * layout.gap) /
      static_cast<float>(layout.columns);
  layout.cardHeight =
      (area - static_cast<float>(layout.rows - 1) * layout.gapY) /
      static_cast<float>(layout.rows);
  layout.gridX = layout.marginX;
  layout.gridY = layout.gridTop;
  return layout;
}

SDL_FRect moreCardBox(const MoreLayout &layout, int column, int row) {
  return {layout.gridX +
              static_cast<float>(column) * (layout.cardWidth + layout.gap),
          layout.gridY +
              static_cast<float>(row) * (layout.cardHeight + layout.gapY),
          layout.cardWidth, layout.cardHeight};
}

} // namespace

MoreGrid moreGrid() {
  const MoreLayout layout = moreLayout();
  return {layout.columns, layout.rows};
}

int moreGameAt(float x, float y, int count, float rowOffset) {
  if (count <= 0)
    return -1;
  const MoreLayout layout = moreLayout();
  const float shift = rowOffset * (layout.cardHeight + layout.gapY);
  const int topRow = static_cast<int>(std::floor(rowOffset));
  for (int row = topRow; row <= topRow + layout.rows; ++row) {
    for (int column = 0; column < layout.columns; ++column) {
      const int slot = row * layout.columns + column;
      if (slot < 0 || slot >= count)
        continue;
      SDL_FRect box = moreCardBox(layout, column, 0);
      box.y = moreCardBox(layout, 0, row).y - shift;
      if (x >= box.x && x <= box.x + box.w && y >= box.y &&
          y <= box.y + box.h)
        return slot;
    }
  }
  return -1;
}

void drawMoreGames(SDL_Renderer *renderer,
                   const library::GameLibrary &gameLibrary,
                   const std::vector<std::size_t> &order, int cursor,
                   float rowOffset, i18n::Language language,
                   const config::InputPrompts &prompts, float focusOpacity,
                   SDL_Color accent, CoverSource *covers) {
  using i18n::TextId;
  using i18n::tr;
  const MoreLayout layout = moreLayout();
  const int count = static_cast<int>(order.size());
  cursor = count > 0 ? std::clamp(cursor, 0, count - 1) : 0;
  const int columns = layout.columns;
  // A page is the block of rows the grid shows at once; the cursor picks the
  // page, and the grid slides a whole page when it changes.
  const int totalRows = (count + columns - 1) / columns;
  const int pageRows = std::max(1, layout.rows);
  const int page = count > 0 ? (cursor / columns) / pageRows : 0;
  const int pageCount = std::max(1, (totalRows + pageRows - 1) / pageRows);

  Game style{};
  style.top = kCardTop;
  style.bottom = kCardBottom;
  style.accent = accent;
  // The wall is a plain page of art: no brand row and no header pills, so the
  // covers start high and the page keeps its height for the grid.
  drawBackground(renderer, style, nullptr, /*scene=*/false);

  text(renderer, static_cast<int>(layout.marginX),
       static_cast<int>(std::round(kCanvasHeight * 28.0f / 768.0f)),
       tr(TextId::GameLibrary, language), 1, accent);
  text(renderer, static_cast<int>(layout.marginX),
       static_cast<int>(std::round(kCanvasHeight * 52.0f / 768.0f)),
       tr(TextId::MoreTitle, language), 3, {255, 255, 255, 255});
  text(renderer, static_cast<int>(layout.marginX),
       static_cast<int>(std::round(kCanvasHeight * 90.0f / 768.0f)),
       tr(TextId::MoreSubtitle, language), 1, {191, 201, 220, 255});

  const std::string sortLabel = tr(TextId::MoreSort, language);
  text(renderer,
       static_cast<int>(layout.rowRight) - textWidth(sortLabel, 1),
       static_cast<int>(std::round(kCanvasHeight * 28.0f / 768.0f)),
       sortLabel, 1, {191, 201, 220, 255});
  const std::string pageLabel =
      std::to_string(page + 1) + " / " + std::to_string(pageCount);
  text(renderer,
       static_cast<int>(layout.rowRight) - textWidth(pageLabel, 1),
       static_cast<int>(std::round(kCanvasHeight * 52.0f / 768.0f)),
       pageLabel, 1, {191, 201, 220, 255});

  // The grid slides by rows, so both the page above and the page below stay
  // drawn while the offset travels; the clip keeps the motion inside the grid.
  const float shift = rowOffset * (layout.cardHeight + layout.gapY);
  const int topRow = static_cast<int>(std::floor(rowOffset));
  const int lastRow = std::min(
      static_cast<int>(std::ceil(rowOffset)) + layout.rows,
      (count + columns - 1) / columns);
  const SDL_Rect clip{static_cast<int>(layout.marginX) - 8,
                      static_cast<int>(layout.gridY - layout.gapY * 0.5f),
                      static_cast<int>(layout.rowRight - layout.marginX) + 16,
                      static_cast<int>(layout.cardHeight * layout.rows +
                                       layout.gapY * (layout.rows - 1) +
                                       layout.gapY)};
  SDL_RenderSetClipRect(renderer, &clip);
  for (int row = std::max(0, topRow); row < lastRow; ++row) {
    for (int column = 0; column < columns; ++column) {
      const int slot = row * columns + column;
      if (slot >= count)
        continue;
      const library::GameEntry &entry =
          gameLibrary.entries()[order[static_cast<std::size_t>(slot)]];
      SDL_FRect box = moreCardBox(layout, column, 0);
      box.y = moreCardBox(layout, 0, row).y - shift;
      const float radius = 14.0f;
      SDL_Texture *art =
          covers != nullptr ? covers->cover(renderer, entry) : nullptr;
      if (art != nullptr) {
        drawTexture(renderer, art, box.x, box.y, box.w, box.h);
      } else {
        drawCardPanel(renderer, box.x, box.y, box.w, box.h, radius, kCardTop,
                      kCardBottom, 255);
      }
      const char *badgeLabel = platformBadge(entry.platform);
      const float badgeHeight = 18.0f;
      const float badgeWidth =
          std::max(badgeHeight,
                   static_cast<float>(textWidth(badgeLabel, 1)) + 10.0f);
      const float badgeX = box.x + box.w - 8.0f - badgeWidth;
      const float badgeY = box.y + 8.0f;
      rounded(renderer, badgeX, badgeY, badgeWidth, badgeHeight,
              badgeHeight * 0.5f, accent);
      centeredGlyph(renderer,
                    static_cast<int>(badgeX + badgeWidth * 0.5f),
                    static_cast<int>(badgeY + badgeHeight * 0.5f),
                    badgeLabel, 1, {10, 15, 28, 255});
      // The design puts the title on the card, not only in the line under the
      // page: every cover has to say what it is without moving the ring first.
      const float unit = box.w / kMaximumCardWidth;
      drawTitleScrim(renderer, box.x, box.y, box.w, box.h, radius,
                     art != nullptr ? 246 : 210);
      centeredGlyph(renderer, static_cast<int>(box.x + box.w * 0.5f),
                    static_cast<int>(box.y + box.h - 12.0f * unit - 14.0f),
                    fitText(entry.title,
                            static_cast<int>(box.w - 24.0f * unit), 6),
                    6, {255, 255, 255, 245});
      if (slot == cursor)
        drawFocusRing(renderer, box.x, box.y, box.w, box.h, radius,
                      focusOpacity);
    }
  }
  SDL_RenderSetClipRect(renderer, nullptr);

  if (count == 0) {
    // A wall with nothing on it still has to say why: the tile is reachable
    // even when the library is empty.
    const TextId emptyHint = libraryPillVisible()
                                 ? TextId::ChooseRom
                                 : TextId::ChooseRomHandheld;
    centeredText(renderer,
                 static_cast<int>((layout.marginX + layout.rowRight) * 0.5f),
                 static_cast<int>((layout.gridTop + layout.gridBottom) * 0.5f),
                 tr(emptyHint, language), 2, {191, 201, 220, 255});
  }

  // The one line under the grid says which game the ring is on: the covers are
  // unlabelled by design, so the page names the selection instead of printing a
  // caption under every card.
  const float dividerY = static_cast<float>(kCanvasHeight) - 78.0f;
  if (count > 0) {
    const library::GameEntry &selected =
        gameLibrary.entries()[order[static_cast<std::size_t>(cursor)]];
    const std::string playTime =
        std::string(tr(TextId::PlayTime, language)) + ": " +
        i18n::durationText(selected.playSeconds, language);
    const float playWidth = static_cast<float>(textWidth(playTime, 1));
    const int titleRoom = static_cast<int>(
        layout.rowRight - layout.marginX - playWidth - 28.0f);
    // One line, both ends: the title takes the space the play time leaves, so
    // neither runs into the divider under it.
    const int titleY = static_cast<int>(dividerY) - 54;
    text(renderer, static_cast<int>(layout.marginX), titleY,
         fitText(selected.title, titleRoom, 3), 3, accent);
    text(renderer,
         static_cast<int>(layout.rowRight - playWidth), titleY + 12,
         playTime, 1, {232, 236, 244, 255});
  }

  fill(renderer, layout.marginX, dividerY, layout.rowRight - layout.marginX, 1,
       {255, 255, 255, 24});
  std::vector<Hint> hints;
  hints.push_back({tr(TextId::HintOptions, language), prompts.options, false});
  hints.push_back({tr(TextId::Back, language), prompts.back, false});
  hints.push_back(
      {tr(TextId::ConfirmControl, language), prompts.confirm, true});
  drawActionRow(renderer, layout.rowRight,
                static_cast<float>(kCanvasHeight) - 60.0f, hints);
}

bool libraryPillVisible() {
#if defined(MRG_PLATFORM_TRIMUI)
  return false;
#else
  return true;
#endif
}

int homePillAt(float x, float y, i18n::Language language, std::size_t count) {
  const HomeLayout layout = homeLayout();
  if (y < layout.headerY - 3.0f ||
      y > layout.headerY + layout.headerHeight + 3.0f)
    return -1;
  if (libraryPillVisible()) {
    const SDL_FRect libraryPill = pillRect(layout, false, language, count);
    if (x >= libraryPill.x && x <= libraryPill.x + libraryPill.w)
      return 0;
  }
  const SDL_FRect settingsPill = pillRect(layout, true, language, count);
  if (x >= settingsPill.x && x <= settingsPill.x + settingsPill.w)
    return 1;
  return -1;
}

int homeActionAt(float x, float y, bool hasGame, bool moreSelected,
                 HomeFocus focus, int focusedPill, i18n::Language language,
                 const config::InputPrompts &prompts) {
  (void)focusedPill;
  const HomeLayout home = homeLayout();
  const std::vector<Hint> hints =
      footerHints(hasGame, moreSelected, focus, language, prompts);
  const auto layout =
      actionLayout(home.footerRight, home.footerY, hints);
  for (std::size_t index = 0; index < layout.size(); ++index) {
    // Retain a little pointer padding around the small frames.
    if (!layout[index].expanded(4, 6).contains(x, y))
      continue;
    // Map by key, not by drawing position: the strip grows and shrinks with
    // the focus, and a positional id made B open the game drawer.
    if (hints[index].key == prompts.confirm)
      return 0;
    if (hints[index].key == prompts.options)
      return 1;
    if (hints[index].key == prompts.back)
      return 2;
  }
  return -1;
}

int homeCardAt(float x, float y, int count, float rowOffset, int page) {
  const HomeLayout layout = homeLayout();
  (void)rowOffset;
  for (int slot = 0; slot < kHomePageSize; ++slot) {
    const int index = page * kHomePageSize + slot;
    if (index < 0 || index >= count)
      continue;
    for (const bool selected : {false, true}) {
      const CardBox box = gridCardBox(layout, slot, selected);
      if (x >= box.x && x <= box.x + box.width && y >= box.y &&
          y <= box.y + box.height)
        return index;
    }
  }
  return -1;
}

float homeRowTarget(int selectedGame, int count) {
  // The grid pages instead of sliding, so there is no row offset to animate.
  (void)selectedGame;
  (void)count;
  return 0.0f;
}

void drawQuitConfirm(SDL_Renderer *renderer, int choice,
                     i18n::Language language, SDL_Color accent) {
  using i18n::TextId;
  drawDialog(renderer, dialogLayout(), tr(TextId::QuitConfirmTitle, language),
             tr(TextId::QuitConfirmBody, language),
             {tr(TextId::Cancel, language), tr(TextId::Quit, language)}, choice,
             accent);
}

int quitConfirmChoiceAt(float x, float y) {
  return dialogChoiceAt(dialogLayout(), x, y);
}

void moveSelection(int &selectedGame, int direction, int count) {
  if (count <= 0)
    return;
  selectedGame = std::clamp(selectedGame + direction, 0, count - 1);
}

} // namespace launcher::ui

#include "ui/GameCard.hpp"
#include "ui/HomeScreen.hpp"
#include "ui/Primitives.hpp"
#include "ui/Theme.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace launcher;
using namespace launcher::ui;

void check(bool result, const char *message) {
  if (!result) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

struct FixtureDirectory {
  fs::path path = fs::temp_directory_path() /
      ("mrg-card-test-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()));
  FixtureDirectory() {
    check(fs::create_directory(path), "Create isolated card fixture");
  }
  ~FixtureDirectory() { fs::remove_all(path); }
};

class TestCovers final : public CoverSource {
public:
  SDL_Texture *texture = nullptr;
  int requests = 0;
  SDL_Texture *cover(SDL_Renderer *, const library::GameEntry &) override {
    ++requests;
    return texture;
  }
  SDL_Texture *wallpaper(SDL_Renderer *,
                         const library::GameEntry &) override {
    return nullptr;
  }
};

void testPainter(SDL_Renderer *renderer, SDL_Surface *surface,
                 TestCovers &covers, SDL_Texture *texture) {
  const SDL_FRect bounds{100, 100, 199, 276};
  library::GameEntry entry;
  entry.title = "A card with a long title 中文";
  entry.platform = game::GamePlatform::Nes;
  covers.texture = texture;
  const auto paint = [&](GameCardStyle style, GameCardState state,
                         const library::GameEntry *game) {
    fill(renderer, 0, 0, kCanvasWidth, kCanvasHeight, {0, 0, 0, 255});
    drawGameCard(renderer, bounds, game, &covers, style, state,
                 accentColor(0));
    SDL_RenderPresent(renderer);
  };
  const auto pixel = [&](int x, int y) {
    const auto *row = reinterpret_cast<const Uint32 *>(
        static_cast<const Uint8 *>(surface->pixels) + y * surface->pitch);
    SDL_Color color{};
    SDL_GetRGBA(row[x], surface->format, &color.r, &color.g, &color.b,
                &color.a);
    return color;
  };
  const auto image = [&] {
    const auto *bytes = static_cast<const Uint8 *>(surface->pixels);
    return std::vector<Uint8>(bytes,
        bytes + surface->pitch * surface->h);
  };
  paint(GameCardStyle::Shelf, {true, false, 1}, &entry);
  const auto bright = pixel(199, 200);
  check(bright.r == 100 && bright.g == 160 && bright.b == 220,
        "Selected shelf card keeps full cover brightness");
  check(pixel(199, 97).r == 0,
        "Selection alone does not steal focus from a header pill");
  paint(GameCardStyle::Shelf, {false, false, 1}, &entry);
  const auto dim = pixel(199, 200);
  check(dim.r < bright.r && dim.g < bright.g && dim.b < bright.b,
        "Idle shelf cover is dimmed");
  paint(GameCardStyle::Shelf, {false, true, 1}, &entry);
  const auto ring = pixel(199, 97);
  check(ring.r == kFocusColor.r && ring.g == kFocusColor.g &&
            ring.b == kFocusColor.b, "Focus uses the shared ring");
  paint(GameCardStyle::Wall, {false, false, 1}, &entry);
  check(pixel(199, 200).r == bright.r,
        "Unselected wall cards are not dimmed like shelf cards");
  const auto wall = image();
  entry.favorite = true;
  paint(GameCardStyle::Wall, {false, false, 1}, &entry);
  check(wall == image(), "Wall presentation does not add favorite markers");
  paint(GameCardStyle::Shelf, {true, false, 1}, &entry);
  const auto favorite = image();
  entry.favorite = false;
  paint(GameCardStyle::Shelf, {true, false, 1}, &entry);
  check(favorite != image(), "Shelf presentation retains favorite markers");
  const int requests = covers.requests;
  paint(GameCardStyle::Shelf, {true, true, 1}, nullptr);
  check(covers.requests == requests && pixel(199, 200).r != bright.r,
        "An empty slot paints without requesting a cover");
  const auto empty = image();
  drawGameCard(renderer, {100, 100, 0, 276}, &entry, &covers,
               GameCardStyle::Shelf, {}, accentColor(0));
  SDL_RenderPresent(renderer);
  check(covers.requests == requests && empty == image(),
        "Empty geometry performs no cover lookup or painting");
  covers.texture = nullptr;
  paint(GameCardStyle::Shelf, {true, false, 1}, &entry);
  const auto fallback = pixel(199, 200);
  check(fallback.r > 0 && fallback.b > fallback.r,
        "A missing cover still draws the navy card panel");
  covers.texture = texture;
  SDL_SetTextureAlphaMod(texture, 73);
  paint(GameCardStyle::Shelf, {false, false, 1}, &entry);
  Uint8 alpha = 0;
  SDL_GetTextureAlphaMod(texture, &alpha);
  check(alpha == 73, "Borrowed texture alpha is restored after painting");
  SDL_SetTextureAlphaMod(texture, 255);
  const SDL_Rect clip{150, 150, 40, 40};
  SDL_RenderSetClipRect(renderer, &clip);
  drawGameCard(renderer, bounds, &entry, &covers, GameCardStyle::Wall,
               {true, true, 1}, accentColor(0));
  SDL_Rect after{};
  SDL_RenderGetClipRect(renderer, &after);
  check(SDL_RenderIsClipEnabled(renderer) && after.x == clip.x &&
            after.y == clip.y && after.w == clip.w && after.h == clip.h,
        "Page clipping remains owned by the caller");
  SDL_RenderSetClipRect(renderer, nullptr);
  using game::GamePlatform;
  check(gamePlatformBadge(GamePlatform::Nes) == "FC" &&
            gamePlatformBadge(GamePlatform::Gba) == "GBA" &&
            gamePlatformBadge(GamePlatform::Snes) == "SFC" &&
            gamePlatformBadge(GamePlatform::GameBoy) == "GB" &&
            gamePlatformBadge(GamePlatform::Genesis) == "MD" &&
            gamePlatformBadge(GamePlatform::Unknown) == "?",
        "Cards and captions share all short platform labels");
}
} // namespace

// These screen fixtures also capture the pre-extraction pixel baseline. They
// run on both canvases, without downloads, installed cores or a user's ROMs.
void testGameCards() {
  FixtureDirectory fixture;
  library::GameLibrary games((fixture.path / "library").string());
  check(games.initialize(), "Initialize card fixture library");
  setOutputSize(kCanvasWidth, kCanvasHeight);
  setWindowSize(0, 0);
  SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(
      0, kCanvasWidth, kCanvasHeight, 32, SDL_PIXELFORMAT_RGBA32);
  check(surface != nullptr, SDL_GetError());
  SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(surface);
  check(renderer != nullptr, SDL_GetError());
  SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
  const auto snapshot = [&](const std::string &name) {
    SDL_RenderPresent(renderer);
    if (const char *dir = std::getenv("MRG_UI_SNAPSHOT_DIR")) {
      fs::create_directories(dir);
      const auto path = fs::path(dir) /
          ("cards-" + name + "-" + std::to_string(kCanvasWidth) + ".bmp");
      check(SDL_SaveBMP(surface, path.string().c_str()) == 0,
            "Save card screen snapshot");
    }
  };
  const auto prompts = config::inputPrompts(
      config::InputDeviceKind::KeyboardMouse, config::ControllerStyle::Xbox);
  TestCovers covers;
  check(homeSlotCount(games) == 11,
        "Empty Home keeps ten placeholders followed by More");
  check(homeMoreSlot(games) == 10,
        "Empty Home keeps More after the ten placeholders");
  drawHome(renderer, 0, 0, {}, 0, i18n::Language::English, games,
           prompts, HomeFocus::Cards, 0, 0, 1, accentColor(0), &covers);
  snapshot("empty-home");
  drawHome(renderer, 8, 0, {}, 0, i18n::Language::English, games,
           prompts, HomeFocus::Cards, 0, 0, 1, accentColor(0), &covers);
  snapshot("empty-home-last-page");
  drawMoreGames(renderer, games, {}, 0, 0, i18n::Language::English,
                prompts, 1, accentColor(0), &covers);
  snapshot("empty-wall");
  check(covers.requests == 0, "Empty slots do not request cover art");
  const auto english = i18n::Language::English;
  const auto emptyFooter = moreFooterHints(0, english, prompts);
  check(emptyFooter.size() == 1 &&
            emptyFooter[0].label == i18n::tr(i18n::TextId::Back, english) &&
            emptyFooter[0].key == prompts.back,
        "An empty wall footer only names Back");
  const auto fullFooter = moreFooterHints(1, english, prompts);
  check(fullFooter.size() == 3 &&
            fullFooter[0].label ==
                i18n::tr(i18n::TextId::HintOptions, english) &&
            fullFooter[1].label == i18n::tr(i18n::TextId::Back, english) &&
            fullFooter[2].label ==
                i18n::tr(i18n::TextId::ConfirmControl, english) &&
            fullFooter[2].accent,
        "A populated wall footer names options, back and confirm");

  game::GameKey favoriteKey;
  for (int i = 0; i < 20; ++i) {
    std::vector<unsigned char> rom(16 + 16384,
                                    static_cast<unsigned char>(i));
    const unsigned char header[16] = {'N', 'E', 'S', 0x1a, 1};
    std::copy(std::begin(header), std::end(header), rom.begin());
    const auto path = fixture.path / ("game" + std::to_string(i) + ".nes");
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char *>(rom.data()),
                 static_cast<std::streamsize>(rom.size()));
    output.close();
    const auto result = games.importGame(path.string());
    check(result.key.has_value(), "Import generated card fixture");
    check(games.setCustomTitle(*result.key, i % 2 == 0
              ? "A very long game title that must fit inside its own card"
              : "超级游戏 中文标题"), "Set long and CJK fixture titles");
    if (i == 1) {
      favoriteKey = *result.key;
      check(games.setFavorite(favoriteKey, true), "Set fixture favorite");
    }
  }
  check(games.recordPlaySession(favoriteKey, 1, 100),
        "Give the favorite a newer play time than alphabetic entries");
  // A deterministic opaque cover makes dimming, badges and title scrims
  // measurable without fetching or decoding real box art.
  SDL_Surface *art = SDL_CreateRGBSurfaceWithFormat(
      0, 32, 48, 32, SDL_PIXELFORMAT_RGBA32);
  check(art != nullptr, SDL_GetError());
  SDL_FillRect(art, nullptr, SDL_MapRGBA(art->format, 100, 160, 220, 255));
  SDL_Texture *texture = SDL_CreateTextureFromSurface(renderer, art);
  SDL_FreeSurface(art);
  check(texture != nullptr, SDL_GetError());
  check(homeSlotCount(games) == 11,
        "Overflowing Home keeps ten slots followed by More");
  check(homeMoreSlot(games) == 10,
        "More follows the ten fixed game slots");
  const auto order = alphabeticalOrder(games);
  check(!games.entries()[order.front()].favorite,
        "More title order ignores Home favorite priority");
  check(games.entries()[order.front()].title.rfind("A ", 0) == 0,
        "More title order ignores last-played priority");
  for (const auto language : {i18n::Language::English,
                               i18n::Language::SimplifiedChinese}) {
    for (int withArt = 0; withArt < 2; ++withArt) {
      covers.texture = withArt ? texture : nullptr;
      const std::string tag = std::to_string(static_cast<int>(language)) +
                              "-" + std::to_string(withArt);
      for (int selection : {0, 4}) {
        drawHome(renderer, selection, 0, {}, 0, language, games, prompts,
                 selection == 0 ? HomeFocus::Cards : HomeFocus::Pills,
                 1, 0, 0.65f, accentColor(0), &covers);
        snapshot("home-" + tag + "-" + std::to_string(selection));
      }
      for (float offset : {0.0f, 0.5f}) {
        drawMoreGames(renderer, games, order, 1, offset, language, prompts,
                      0.65f, accentColor(0), &covers);
        snapshot("wall-" + tag + "-" + std::to_string(offset));
      }
    }
  }
  Uint8 alpha = 0;
  SDL_GetTextureAlphaMod(texture, &alpha);
  check(alpha == 255, "Dimmed shelf cards do not dim later wall covers");
  check(covers.requests > 0, "Both screen painters use the cover source");
  testPainter(renderer, surface, covers, texture);
  SDL_DestroyTexture(texture);
  shutdownTextRenderer();
  SDL_DestroyRenderer(renderer);
  SDL_FreeSurface(surface);
}

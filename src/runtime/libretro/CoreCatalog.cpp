#include "runtime/libretro/CoreCatalog.hpp"

namespace launcher::runtime::libretro {
namespace {
// Preferred core per platform, most suitable first.
const std::vector<CorePackage> kPackages = {
    {game::GamePlatform::Nes, "mesen_libretro"},
    {game::GamePlatform::Nes, "nestopia_libretro"},
    {game::GamePlatform::Nes, "fceumm_libretro"},
    {game::GamePlatform::Nes, "quicknes_libretro"},
    {game::GamePlatform::Gba, "mgba_libretro"},
    {game::GamePlatform::Gba, "gpsp_libretro"},
    {game::GamePlatform::Gba, "vbam_libretro"},
    {game::GamePlatform::Gba, "vba_next_libretro"},
    {game::GamePlatform::Snes, "snes9x_libretro"},
    {game::GamePlatform::Snes, "bsnes_libretro"},
    {game::GamePlatform::Snes, "mesen-s_libretro"},
    {game::GamePlatform::GameBoy, "gambatte_libretro"},
    {game::GamePlatform::GameBoy, "sameboy_libretro"},
    {game::GamePlatform::GameBoy, "gearboy_libretro"},
    // mGBA also runs GB/GBC, so a build that ships only mGBA still works.
    {game::GamePlatform::GameBoy, "mgba_libretro"},
    {game::GamePlatform::Genesis, "genesis_plus_gx_libretro"},
    {game::GamePlatform::Genesis, "picodrive_libretro"},
};
} // namespace

const std::vector<CorePackage> &corePackages() { return kPackages; }

} // namespace launcher::runtime::libretro

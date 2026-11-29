#include "config/DataLayout.hpp"

#include <filesystem>
#include <system_error>

#include "config/AppPaths.hpp"
#include "util/Utf8Path.hpp"

namespace launcher::config {
namespace {
namespace fs = std::filesystem;
} // namespace

void clearRomCache() {
  const std::string root = dataRoot();
  if (root.empty())
    return;
  std::error_code ec;
  fs::remove_all(paths::fromUtf8(root) / "rom-cache", ec);
}

} // namespace launcher::config

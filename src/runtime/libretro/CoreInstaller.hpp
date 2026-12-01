#pragma once

#include <string>

#include "runtime/libretro/CoreCatalog.hpp"

namespace launcher::runtime::libretro {

[[nodiscard]] std::string coreArchiveUrl(const CorePackage &package);
[[nodiscard]] std::string coreLibraryName(const CorePackage &package);
// Base URL the archives are fetched from. MRG_CORES_BASE_URL overrides it, so a
// mirror, a local directory served over HTTP, or a test can stand in.
[[nodiscard]] std::string coreArchiveBaseUrl();

struct InstallOutcome {
  bool ok = false;
  std::string message;
};

// Blocking: downloads and unpacks one core into coresDirectory.
[[nodiscard]] InstallOutcome installCore(const CorePackage &package, const std::string &coresDirectory);

} // namespace launcher::runtime::libretro

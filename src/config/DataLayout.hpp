#pragma once

namespace launcher::config {

// Drops the staged ROM copies a crash can leave behind. A run puts back the one
// it needs, so nothing of value is lost.
void clearRomCache();

} // namespace launcher::config

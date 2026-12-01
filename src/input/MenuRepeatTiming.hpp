#pragma once

#include <SDL.h>

namespace launcher::input {

// Shared cadence for held menu directions on Home and Settings.
inline constexpr Uint64 kMenuRepeatDelayMs = 320;
inline constexpr Uint64 kMenuRepeatIntervalMs = 150;

} // namespace launcher::input

#pragma once

#include <string>

namespace launcher::util {

// The swap script is shell code, so every path interpolated into it must be a
// single shell word even when the pak lives under a path with spaces or quotes.
[[nodiscard]] std::string renderUpdateApplyScript(
    const std::string &pakDirectory, const std::string &stagedDirectory);

// Starts the already-written script without asking a shell to parse its path.
[[nodiscard]] bool launchUpdateApplyScript(const std::string &scriptPath,
                                           std::string &error);

} // namespace launcher::util

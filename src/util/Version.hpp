#pragma once

#include <string>
#include <string_view>

namespace launcher::util {

// Release tags are spelled "v0.1.2" while the version compiled into the binary
// is "0.1.2", so the comparison has to ignore the prefix instead of trusting
// the two strings to match.
//
// Returns < 0 when left is older, 0 when the releases are the same, > 0 when
// left is newer. Only the dotted numbers decide; a suffix after them ("-rc1")
// makes a version older than the same numbers without one, which is how a
// prerelease is supposed to sort.
[[nodiscard]] int compareVersions(std::string_view left, std::string_view right);

// The version as a player should read it: the tag without its "v".
[[nodiscard]] std::string displayVersion(std::string_view tag);

} // namespace launcher::util

// Ordering tests for the version comparison the update check relies on: a tag
// is spelled "v1.2.3" while the binary carries "1.2.3", and a prerelease has to
// sort below the release with the same numbers.

#include <cstdio>
#include <string>

#include "util/Version.hpp"

namespace {

int failures = 0;

void expectCompare(const char *left, const char *right, int expected,
                   const char *what) {
  const int actual = launcher::util::compareVersions(left, right);
  const int sign = actual < 0 ? -1 : (actual > 0 ? 1 : 0);
  if (sign == expected)
    return;
  std::fprintf(stderr, "FAIL: %s\n  %s vs %s\n  expected %d, actual %d\n",
               what, left, right, expected, actual);
  ++failures;
}

void expectText(const std::string &actual, const std::string &expected,
                const char *what) {
  if (actual == expected)
    return;
  std::fprintf(stderr, "FAIL: %s\n  expected %s\n  actual   %s\n", what,
               expected.c_str(), actual.c_str());
  ++failures;
}

} // namespace

int main() {
  using launcher::util::compareVersions;
  using launcher::util::displayVersion;

  expectCompare("1.2.3", "1.2.3", 0, "the same version is equal");
  expectCompare("v1.2.3", "1.2.3", 0, "the tag prefix does not matter");
  expectCompare("V1.2.3", "v1.2.3", 0, "either case of the prefix");
  expectCompare("1.2.4", "1.2.3", 1, "a bigger patch is newer");
  expectCompare("1.3.0", "1.2.9", 1, "a bigger minor is newer");
  expectCompare("2.0.0", "1.99.99", 1, "a bigger major is newer");
  expectCompare("1.2", "1.2.0", 0, "a missing component counts as zero");
  expectCompare("1.10.0", "1.9.0", 1, "numbers compare as numbers, not text");
  expectCompare("0.1.2", "0.1.10", -1, "ten beats two");
  expectCompare("1.2.0-rc1", "1.2.0", -1, "a prerelease is older");
  expectCompare("1.2.0", "1.2.0-rc1", 1, "the release is newer");
  expectCompare("1.2.0-rc2", "1.2.0-rc1", 1, "suffixes order among themselves");
  expectCompare("0.0.0-dev", "0.1.0", -1, "a development build is older");
  expectText(displayVersion("v0.1.2"), "0.1.2", "the tag loses its prefix");
  expectText(displayVersion("1.0"), "1.0", "a bare version is left alone");

  if (failures != 0) {
    std::fprintf(stderr, "%d version checks failed\n", failures);
    return 1;
  }
  std::printf("version checks passed\n");
  return 0;
}

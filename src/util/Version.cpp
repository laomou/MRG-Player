#include "util/Version.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace launcher::util {
namespace {

// A version is a dotted run of numbers, optionally followed by a suffix such as
// "-rc1". The numbers decide; when they are equal the suffix decides, and a
// version with no suffix beats one with a suffix, so 1.2.0 sorts above
// 1.2.0-rc1 the way a release is supposed to.
struct ParsedVersion {
  std::vector<int> numbers;
  std::string suffix;
};

ParsedVersion parse(std::string_view value) {
  std::size_t at = 0;
  while (at < value.size() && (value[at] == 'v' || value[at] == 'V'))
    ++at;
  ParsedVersion parsed;
  while (at < value.size()) {
    if (std::isdigit(static_cast<unsigned char>(value[at])) == 0)
      break;
    int number = 0;
    while (at < value.size() &&
           std::isdigit(static_cast<unsigned char>(value[at])) != 0) {
      number = number * 10 + (value[at] - '0');
      ++at;
    }
    parsed.numbers.push_back(number);
    if (at < value.size() && value[at] == '.') {
      ++at;
      continue;
    }
    break;
  }
  if (at < value.size())
    parsed.suffix = std::string(value.substr(at));
  return parsed;
}

} // namespace

int compareVersions(std::string_view left, std::string_view right) {
  const ParsedVersion a = parse(left);
  const ParsedVersion b = parse(right);
  const std::size_t count = std::max(a.numbers.size(), b.numbers.size());
  for (std::size_t index = 0; index < count; ++index) {
    // A missing component counts as zero, so 1.2 and 1.2.0 are the same release.
    const int leftNumber =
        index < a.numbers.size() ? a.numbers[index] : 0;
    const int rightNumber =
        index < b.numbers.size() ? b.numbers[index] : 0;
    if (leftNumber != rightNumber)
      return leftNumber < rightNumber ? -1 : 1;
  }
  if (a.suffix == b.suffix)
    return 0;
  if (a.suffix.empty())
    return 1;
  if (b.suffix.empty())
    return -1;
  return a.suffix < b.suffix ? -1 : 1;
}

std::string displayVersion(std::string_view tag) {
  std::size_t at = 0;
  while (at < tag.size() && (tag[at] == 'v' || tag[at] == 'V'))
    ++at;
  return std::string(tag.substr(at));
}

} // namespace launcher::util

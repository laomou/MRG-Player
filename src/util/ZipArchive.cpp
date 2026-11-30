#include "util/ZipArchive.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#if defined(MRG_HAVE_ZLIB)
#include <zlib.h>
#endif

#include "util/Utf8Path.hpp"

namespace launcher::util {
namespace {

namespace fs = std::filesystem;

constexpr std::uint32_t kEndOfCentralDirectorySignature = 0x06054b50U;
constexpr std::uint32_t kCentralDirectorySignature = 0x02014b50U;
constexpr std::uint32_t kLocalHeaderSignature = 0x04034b50U;
constexpr std::uint16_t kFlagEncrypted = 0x0001U;
constexpr std::uint32_t kZip64Marker = 0xFFFFFFFFU;
constexpr std::size_t kEndOfCentralDirectoryBytes = 22;
constexpr std::size_t kMaximumEntryCount = 4096;

std::uint16_t read16(const std::uint8_t *data) {
  return static_cast<std::uint16_t>(data[0] |
                                    (static_cast<std::uint16_t>(data[1]) << 8));
}

std::uint32_t read32(const std::uint8_t *data) {
  return static_cast<std::uint32_t>(data[0]) |
         (static_cast<std::uint32_t>(data[1]) << 8) |
         (static_cast<std::uint32_t>(data[2]) << 16) |
         (static_cast<std::uint32_t>(data[3]) << 24);
}

// zip stores the CRC-32 of the uncompressed bytes. The check must not depend on
// zlib: a build without inflate support still reads stored entries and has to
// reject a corrupted one.
std::uint32_t crc32Of(const std::uint8_t *data, std::size_t size) {
  static const std::array<std::uint32_t, 256> table = [] {
    std::array<std::uint32_t, 256> values{};
    for (std::uint32_t index = 0; index < values.size(); ++index) {
      std::uint32_t value = index;
      for (int bit = 0; bit < 8; ++bit)
        value = (value >> 1U) ^ (0xEDB88320U & (0U - (value & 1U)));
      values[index] = value;
    }
    return values;
  }();
  std::uint32_t checksum = 0xFFFFFFFFU;
  for (std::size_t index = 0; index < size; ++index)
    checksum = table[(checksum ^ data[index]) & 0xFFU] ^ (checksum >> 8U);
  return ~checksum;
}

bool inRange(std::size_t offset, std::size_t length, std::size_t size) {
  return offset <= size && length <= size - offset;
}

bool readWholeFile(const std::string &path, std::vector<std::uint8_t> &bytes,
                   std::string &error) {
  std::error_code code;
  const fs::path filePath = paths::fromUtf8(path);
  const std::uintmax_t size = fs::file_size(filePath, code);
  if (code || size == 0) {
    error = "cannot read " + path;
    return false;
  }
  if (size > ZipArchive::kMaximumArchiveBytes) {
    error = "the archive is larger than 128 MiB";
    return false;
  }
  std::ifstream input(filePath, std::ios::binary);
  if (!input) {
    error = "cannot open " + path;
    return false;
  }
  bytes.resize(static_cast<std::size_t>(size));
  input.read(reinterpret_cast<char *>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
  if (!input) {
    error = "cannot read " + path;
    return false;
  }
  return true;
}

// The end record sits at the tail, but a trailing comment may push it back up to
// 64 KiB, so scan backwards from the end.
bool findEndOfCentralDirectory(const std::vector<std::uint8_t> &bytes,
                               std::size_t &offset) {
  if (bytes.size() < kEndOfCentralDirectoryBytes)
    return false;
  const std::size_t last = bytes.size() - kEndOfCentralDirectoryBytes;
  const std::size_t lowest = last > 0xFFFFU ? last - 0xFFFFU : 0;
  for (std::size_t position = last + 1; position-- > lowest;) {
    if (read32(bytes.data() + position) == kEndOfCentralDirectorySignature) {
      offset = position;
      return true;
    }
  }
  return false;
}

#if defined(MRG_HAVE_ZLIB)
bool inflateRaw(const std::uint8_t *source, std::size_t sourceSize,
                std::size_t expectedSize, std::vector<std::uint8_t> &output) {
  output.assign(expectedSize, 0);
  z_stream stream{};
  if (inflateInit2(&stream, -MAX_WBITS) != Z_OK)
    return false;
  stream.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(source));
  stream.avail_in = static_cast<uInt>(sourceSize);
  stream.next_out = reinterpret_cast<Bytef *>(output.data());
  stream.avail_out = static_cast<uInt>(output.size());
  const int status = inflate(&stream, Z_FINISH);
  const bool complete = status == Z_STREAM_END && stream.total_out == expectedSize;
  inflateEnd(&stream);
  return complete;
}
#endif

} // namespace

bool ZipEntry::isDirectory() const noexcept {
  return !name.empty() && (name.back() == '/' || name.back() == '\\');
}

int ZipEntry::unixPermissions() const noexcept {
  const std::uint32_t mode = externalAttributes >> 16;
  // Only a regular file carries a mode worth restoring: directories are made
  // by the unpacker and a zero means the archive came from a system that does
  // not record one.
  if ((mode & 0170000U) != 0100000U)
    return 0;
  return static_cast<int>(mode & 0777U);
}

bool ZipArchive::open(const std::string &path, std::string &error) {
  error.clear();
  bytes_.clear();
  entries_.clear();
  if (!readWholeFile(path, bytes_, error))
    return false;

  std::size_t end = 0;
  if (!findEndOfCentralDirectory(bytes_, end)) {
    error = "the archive has no central directory";
    return false;
  }
  if (!inRange(end, kEndOfCentralDirectoryBytes, bytes_.size())) {
    error = "the central directory record is truncated";
    return false;
  }
  const std::uint16_t count = read16(bytes_.data() + end + 10);
  const std::uint32_t directorySize = read32(bytes_.data() + end + 12);
  const std::uint32_t directoryOffset = read32(bytes_.data() + end + 16);
  if (directorySize == kZip64Marker || directoryOffset == kZip64Marker) {
    error = "zip64 archives are not supported";
    return false;
  }
  if (count > kMaximumEntryCount) {
    error = "the archive has too many entries";
    return false;
  }
  if (!inRange(directoryOffset, directorySize, bytes_.size())) {
    error = "the central directory runs past the archive";
    return false;
  }

  std::size_t position = directoryOffset;
  for (std::uint16_t index = 0; index < count; ++index) {
    if (!inRange(position, 46, bytes_.size())) {
      error = "the central directory is truncated";
      return false;
    }
    const std::uint8_t *header = bytes_.data() + position;
    if (read32(header) != kCentralDirectorySignature) {
      error = "the central directory is corrupt";
      return false;
    }
    const std::uint16_t nameLength = read16(header + 28);
    const std::uint16_t extraLength = read16(header + 30);
    const std::uint16_t commentLength = read16(header + 32);
    if (!inRange(position + 46, nameLength, bytes_.size())) {
      error = "an entry name runs past the archive";
      return false;
    }
    ZipEntry entry;
    entry.flags = read16(header + 8);
    entry.method = read16(header + 10);
    entry.crc = read32(header + 16);
    entry.compressedSize = read32(header + 20);
    entry.uncompressedSize = read32(header + 24);
    entry.localHeaderOffset = read32(header + 42);
    entry.externalAttributes = read32(header + 38);
    entry.name.assign(reinterpret_cast<const char *>(header + 46), nameLength);
    entries_.push_back(std::move(entry));
    position += 46 + nameLength + extraLength + commentLength;
    if (position > bytes_.size()) {
      error = "the central directory runs past the archive";
      return false;
    }
  }
  return true;
}

bool ZipArchive::extract(const ZipEntry &entry,
                         std::vector<std::uint8_t> &content,
                         std::size_t maxBytes, std::string &error) const {
  error.clear();
  content.clear();
  if ((entry.flags & kFlagEncrypted) != 0) {
    error = "the archive entry is encrypted";
    return false;
  }
  if (entry.compressedSize == kZip64Marker ||
      entry.uncompressedSize == kZip64Marker ||
      entry.localHeaderOffset == kZip64Marker) {
    error = "zip64 archives are not supported";
    return false;
  }
  if (entry.uncompressedSize == 0) {
    error = "the archive entry is empty";
    return false;
  }
  if (entry.uncompressedSize > maxBytes) {
    error = "the archive entry is larger than the game size limit";
    return false;
  }
  if (!inRange(entry.localHeaderOffset, 30, bytes_.size())) {
    error = "the local header runs past the archive";
    return false;
  }
  const std::uint8_t *header = bytes_.data() + entry.localHeaderOffset;
  if (read32(header) != kLocalHeaderSignature) {
    error = "the local header is corrupt";
    return false;
  }
  const std::size_t dataOffset = entry.localHeaderOffset + 30 +
                                 read16(header + 26) + read16(header + 28);
  if (!inRange(dataOffset, entry.compressedSize, bytes_.size())) {
    error = "the compressed data runs past the archive";
    return false;
  }
  const std::uint8_t *source = bytes_.data() + dataOffset;
  if (entry.method == 0) {
    if (entry.compressedSize != entry.uncompressedSize) {
      error = "a stored entry has mismatched sizes";
      return false;
    }
    content.assign(source, source + entry.compressedSize);
  } else if (entry.method == 8) {
#if defined(MRG_HAVE_ZLIB)
    if (!inflateRaw(source, entry.compressedSize, entry.uncompressedSize,
                    content)) {
      error = "the compressed data could not be inflated";
      return false;
    }
#else
    error = "zip decompression is not available in this build";
    return false;
#endif
  } else {
    error = "the archive uses unsupported compression method " +
            std::to_string(entry.method);
    return false;
  }
  if (crc32Of(content.data(), content.size()) != entry.crc) {
    error = "the archive entry failed its checksum";
    return false;
  }
  return true;
}

} // namespace launcher::util

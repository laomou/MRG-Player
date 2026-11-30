#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace launcher::util {

// One regular file recorded in a zip central directory. The archive object owns
// the bytes, so an entry is only meaningful while its ZipArchive is alive.
struct ZipEntry {
  std::string name;
  std::uint16_t flags = 0;
  std::uint16_t method = 0;
  std::uint32_t crc = 0;
  std::uint32_t compressedSize = 0;
  std::uint32_t uncompressedSize = 0;
  std::uint32_t localHeaderOffset = 0;
  // Set on entries written by a Unix zip: the upper half is the st_mode the
  // file had when it was packed, which is how a launcher keeps its +x.
  std::uint32_t externalAttributes = 0;

  [[nodiscard]] bool isDirectory() const noexcept;

  // The permission bits recorded by a Unix zip, or zero when the archive does
  // not carry any (a zip written on Windows only has hidden/read-only flags).
  [[nodiscard]] int unixPermissions() const noexcept;
};

// A small read-only zip reader for the ROMs players download as archives. It
// reads the whole file (the cap below is the guard), because the card holds
// single games, not multi-gigabyte bundles. Encrypted entries and zip64 are
// reported as unsupported instead of being guessed at.
class ZipArchive {
public:
  // 128 MiB is enough for a compressed console ROM and keeps a hostile file from
  // being loaded into memory just to be rejected later.
  static constexpr std::uint64_t kMaximumArchiveBytes = 128U * 1024U * 1024U;

  bool open(const std::string &path, std::string &error);

  [[nodiscard]] const std::vector<ZipEntry> &entries() const noexcept { return entries_; }

  // Decompress one entry, refusing anything larger than maxBytes. The contents
  // are verified against the CRC in the central directory.
  bool extract(const ZipEntry &entry, std::vector<std::uint8_t> &content,
               std::size_t maxBytes, std::string &error) const;

private:
  std::vector<std::uint8_t> bytes_;
  std::vector<ZipEntry> entries_;
};

} // namespace launcher::util

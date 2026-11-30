#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#if defined(MRG_HAVE_ZLIB)
#include <zlib.h>
#endif

#include "util/ZipArchive.hpp"

namespace {
namespace fs = std::filesystem;
using launcher::util::ZipArchive;

bool check(bool condition, const std::string &message) {
  if (!condition)
    std::cerr << "FAIL: " << message << '\n';
  return condition;
}

void append16(std::vector<std::uint8_t> &bytes, std::uint16_t value) {
  bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
  bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

void append32(std::vector<std::uint8_t> &bytes, std::uint32_t value) {
  for (unsigned shift = 0; shift < 32; shift += 8)
    bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
}

std::uint32_t crc32Of(const std::vector<std::uint8_t> &bytes) {
  std::uint32_t crc = 0xFFFFFFFFU;
  for (const std::uint8_t byte : bytes) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit)
      crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
  }
  return ~crc;
}

bool deflateRaw(const std::vector<std::uint8_t> &input,
                std::vector<std::uint8_t> &output) {
#if defined(MRG_HAVE_ZLIB)
  z_stream stream{};
  if (deflateInit2(&stream, Z_BEST_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK)
    return false;
  output.resize(compressBound(input.size()));
  stream.next_in = const_cast<Bytef *>(
      reinterpret_cast<const Bytef *>(input.data()));
  stream.avail_in = static_cast<uInt>(input.size());
  stream.next_out = reinterpret_cast<Bytef *>(output.data());
  stream.avail_out = static_cast<uInt>(output.size());
  const int status = deflate(&stream, Z_FINISH);
  const bool complete = status == Z_STREAM_END;
  output.resize(stream.total_out);
  deflateEnd(&stream);
  return complete;
#else
  (void)input;
  (void)output;
  return false;
#endif
}

struct Entry {
  std::string name;
  std::vector<std::uint8_t> contents;
  bool deflated = false;
  bool corruptChecksum = false;
  std::uint32_t externalAttributes = 0;
};

bool writeZip(const fs::path &path, const std::vector<Entry> &entries) {
  std::vector<std::uint8_t> archive;
  std::vector<std::uint32_t> offsets;
  for (const Entry &entry : entries) {
    std::vector<std::uint8_t> compressed;
    if (entry.deflated && !deflateRaw(entry.contents, compressed))
      return false;
    if (!entry.deflated)
      compressed = entry.contents;
    offsets.push_back(static_cast<std::uint32_t>(archive.size()));
    const std::uint32_t crc =
        entry.corruptChecksum ? (crc32Of(entry.contents) ^ 0xFFFFFFFFU)
                              : crc32Of(entry.contents);
    const std::uint16_t method = entry.deflated ? 8 : 0;
    append32(archive, 0x04034b50U);
    append16(archive, 20);
    append16(archive, 0);
    append16(archive, method);
    append16(archive, 0);
    append16(archive, 0);
    append32(archive, crc);
    append32(archive, static_cast<std::uint32_t>(compressed.size()));
    append32(archive, static_cast<std::uint32_t>(entry.contents.size()));
    append16(archive, static_cast<std::uint16_t>(entry.name.size()));
    append16(archive, 0);
    archive.insert(archive.end(), entry.name.begin(), entry.name.end());
    archive.insert(archive.end(), compressed.begin(), compressed.end());
  }
  const std::uint32_t directoryOffset =
      static_cast<std::uint32_t>(archive.size());
  for (std::size_t index = 0; index < entries.size(); ++index) {
    const Entry &entry = entries[index];
    std::vector<std::uint8_t> compressed;
    if (entry.deflated && !deflateRaw(entry.contents, compressed))
      return false;
    if (!entry.deflated)
      compressed = entry.contents;
    const std::uint32_t crc =
        entry.corruptChecksum ? (crc32Of(entry.contents) ^ 0xFFFFFFFFU)
                              : crc32Of(entry.contents);
    append32(archive, 0x02014b50U);
    append16(archive, 20);
    append16(archive, 20);
    append16(archive, 0);
    append16(archive, entry.deflated ? 8 : 0);
    append16(archive, 0);
    append16(archive, 0);
    append32(archive, crc);
    append32(archive, static_cast<std::uint32_t>(compressed.size()));
    append32(archive, static_cast<std::uint32_t>(entry.contents.size()));
    append16(archive, static_cast<std::uint16_t>(entry.name.size()));
    append16(archive, 0);
    append16(archive, 0);
    append16(archive, 0);
    append16(archive, 0);
    append32(archive, entry.externalAttributes);
    append32(archive, offsets[index]);
    archive.insert(archive.end(), entry.name.begin(), entry.name.end());
  }
  const std::uint32_t directorySize =
      static_cast<std::uint32_t>(archive.size()) - directoryOffset;
  append32(archive, 0x06054b50U);
  append16(archive, 0);
  append16(archive, 0);
  append16(archive, static_cast<std::uint16_t>(entries.size()));
  append16(archive, static_cast<std::uint16_t>(entries.size()));
  append32(archive, directorySize);
  append32(archive, directoryOffset);
  append16(archive, 0);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  return output.good() && static_cast<bool>(output.write(
                              reinterpret_cast<const char *>(archive.data()),
                              static_cast<std::streamsize>(archive.size())));
}

std::vector<std::uint8_t> makePayload() {
  std::vector<std::uint8_t> payload(4096);
  for (std::size_t index = 0; index < payload.size(); ++index)
    payload[index] = static_cast<std::uint8_t>((index * 37U) & 0xFFU);
  return payload;
}

} // namespace

int main() {
  bool ok = true;
  const fs::path directory = fs::temp_directory_path() / "mrg-zip-archive-test";
  std::error_code code;
  fs::remove_all(directory, code);
  fs::create_directories(directory, code);
  if (!check(!code, "create the test directory"))
    return 1;

  const std::vector<std::uint8_t> payload = makePayload();
  const fs::path storedPath = directory / "stored.zip";
  ok &= check(writeZip(storedPath, {{"inside/Game.nes", payload, false, false}}),
              "write a stored zip");

  ZipArchive stored;
  std::string error;
  ok &= check(stored.open(storedPath.string(), error),
              "open a stored zip: " + error);
  ok &= check(stored.entries().size() == 1, "the stored zip has one entry");
  if (stored.entries().size() == 1) {
    std::vector<std::uint8_t> extracted;
    error.clear();
    ok &= check(stored.extract(stored.entries().front(), extracted, 1U << 20U,
                               error),
                "extract a stored entry: " + error);
    ok &= check(extracted == payload, "a stored entry keeps its bytes");
  }

  // A release packs the launcher with its mode bits, which is how the updater
  // knows to put its +x back; an archive written on a system that records no
  // mode must report none rather than a guessed one.
  const fs::path modesPath = directory / "modes.zip";
  ok &= check(writeZip(modesPath,
                       {{"pak/mrg-player", payload, false, false, 0100755U << 16},
                        {"pak/readme.txt", payload, false, false, 0100644U << 16},
                        {"pak/plain.txt", payload, false, false, 0}}),
              "write a zip with Unix modes");
  ZipArchive modes;
  error.clear();
  ok &= check(modes.open(modesPath.string(), error),
              "open a zip with Unix modes: " + error);
  if (modes.entries().size() == 3) {
    ok &= check(modes.entries()[0].unixPermissions() == 0755,
                "an executable mode comes back from the central directory");
    ok &= check(modes.entries()[1].unixPermissions() == 0644,
                "a plain mode comes back from the central directory");
    ok &= check(modes.entries()[2].unixPermissions() == 0,
                "an archive without modes reports none");
  }

#if defined(MRG_HAVE_ZLIB)
  const fs::path deflatedPath = directory / "deflated.zip";
  ok &= check(writeZip(deflatedPath, {{"Game.gba", payload, true, false}}),
              "write a deflated zip");
  ZipArchive deflated;
  error.clear();
  ok &= check(deflated.open(deflatedPath.string(), error),
              "open a deflated zip: " + error);
  ok &= check(deflated.entries().size() == 1,
              "the deflated zip has one entry");
  if (deflated.entries().size() == 1) {
    std::vector<std::uint8_t> extracted;
    error.clear();
    ok &= check(deflated.extract(deflated.entries().front(), extracted,
                                 1U << 20U, error),
                "extract a deflated entry: " + error);
    ok &= check(extracted == payload,
                "a deflated entry restores its bytes");
  }
#endif

  const fs::path corruptPath = directory / "corrupt.zip";
  ok &= check(writeZip(corruptPath, {{"Game.nes", payload, false, true}}),
              "write a zip with a bad checksum");
  ZipArchive corrupt;
  error.clear();
  ok &= check(corrupt.open(corruptPath.string(), error),
              "open a zip with a bad checksum: " + error);
  if (corrupt.entries().size() == 1) {
    std::vector<std::uint8_t> extracted;
    error.clear();
    ok &= check(!corrupt.extract(corrupt.entries().front(), extracted,
                                 1U << 20U, error),
                "a bad checksum is rejected");
    ok &= check(error.find("checksum") != std::string::npos,
                "a bad checksum is explained: " + error);
  }

  // A truncated archive cannot pretend to have a central directory.
  {
    std::ofstream truncated(directory / "truncated.zip",
                            std::ios::binary | std::ios::trunc);
    truncated << "PK";
  }
  ZipArchive broken;
  error.clear();
  ok &= check(!broken.open((directory / "truncated.zip").string(), error),
              "a truncated zip is rejected");
  ok &= check(error.find("central directory") != std::string::npos,
              "a truncated zip explains the missing directory: " + error);

  fs::remove_all(directory, code);
  if (ok)
    std::cout << "zip-archive: ok\n";
  return ok ? 0 : 1;
}

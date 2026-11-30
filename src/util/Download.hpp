#pragma once

#include <cstdint>
#include <string>

namespace launcher::io {

// What happened to a download. Callers need the difference: a missing picture
// is normal and should move on to the next candidate, while an unreachable
// host means every later request will fail the same way.
enum class DownloadStatus {
  Ok,
  NotFound,  // The server answered, but not with the file.
  Network,   // Name resolution, connection or timeout: the host is unreachable.
  Failed,    // The file could not be written or was rejected.
};

// How to trust the server. The handheld firmware ships no CA store at all, so
// an HTTPS download there either carries its own bundle or runs unverified;
// WinHTTP on Windows uses the system store and ignores both fields.
struct DownloadOptions {
  // Path to a PEM bundle. Empty means whatever the OS or the client default to.
  std::string caBundle;
  // Skip certificate verification. Only for a device with no CA store and no
  // bundle next to the executable.
  bool allowInsecure = false;
};

// Downloads a URL into a file, replacing whatever was there. On Windows this
// goes through WinHTTP so a stock install does not need curl.exe; elsewhere it
// shells out to curl and falls back to wget-ssl, then to wget, because the
// firmware's plain wget has no TLS. Bytes beyond maximumBytes abort
// the download, and written reports what actually landed on disk. The fetcher
// never writes to the launcher's terminal: its errors come back as a status
// and a message.
[[nodiscard]] DownloadStatus downloadFile(const std::string &url, const std::string &target,
                                          std::uint64_t maximumBytes, std::uint64_t &written,
                                          std::string &error,
                                          const DownloadOptions &options = {});

}  // namespace launcher::io

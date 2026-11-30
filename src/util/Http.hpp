#pragma once

#include <cstdint>
#include <string>

#include "util/Download.hpp"

namespace launcher::io {

// Fetches one https:// URL with the launcher's own TLS client. The handheld has
// no curl, no wget and no CA store of its own, so the device build carries the
// client rather than looking for one on the card; every other build keeps
// shelling out. Only built when MRG_HAVE_OPENSSL is set - elsewhere it reports
// a failure instead of pulling OpenSSL in.
DownloadStatus httpsGetFile(const std::string &url, const std::string &target,
                            std::uint64_t maximumBytes, std::uint64_t &written,
                            std::string &error, const DownloadOptions &options);

} // namespace launcher::io

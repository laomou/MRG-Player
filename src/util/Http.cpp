#include "util/Http.hpp"

#include <cstdint>
#include <fstream>
#include <string>

#if defined(MRG_HAVE_OPENSSL)

#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <cctype>
#include <utility>

namespace launcher::io {
namespace {

constexpr const char *kUserAgent = "MRG-Player";
constexpr int kMaximumRedirects = 5;
constexpr std::size_t kMaximumHeadBytes = 64U * 1024U;
constexpr int kTimeoutSeconds = 30;

struct Url {
  std::string host;
  std::string port{"443"};
  std::string target{"/"};
};

bool parseUrl(const std::string &url, Url &out) {
  constexpr const char *kScheme = "https://";
  if (url.compare(0, 8, kScheme) != 0)
    return false;
  const std::size_t authorityEnd = url.find('/', 8);
  const std::string authority =
      url.substr(8, authorityEnd == std::string::npos ? std::string::npos
                                                      : authorityEnd - 8);
  if (authority.empty())
    return false;
  out = Url{};
  if (authorityEnd != std::string::npos)
    out.target = url.substr(authorityEnd);
  const std::size_t colon = authority.rfind(':');
  if (colon != std::string::npos) {
    out.host = authority.substr(0, colon);
    out.port = authority.substr(colon + 1);
  } else {
    out.host = authority;
  }
  return !out.host.empty() && !out.port.empty();
}

// Resolves and connects, trying each address the resolver returns. The socket
// carries receive/send timeouts so a stalled server cannot park the worker
// thread for the life of the process.
int connectTcp(const Url &url, std::string &error) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *addresses = nullptr;
  if (getaddrinfo(url.host.c_str(), url.port.c_str(), &hints, &addresses) !=
      0) {
    error = "Cannot resolve " + url.host;
    return -1;
  }
  int socketFd = -1;
  for (addrinfo *address = addresses; address != nullptr;
       address = address->ai_next) {
    const int candidate = ::socket(address->ai_family, address->ai_socktype,
                                  address->ai_protocol);
    if (candidate < 0)
      continue;
    timeval timeout{};
    timeout.tv_sec = kTimeoutSeconds;
    ::setsockopt(candidate, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                 sizeof(timeout));
    ::setsockopt(candidate, SOL_SOCKET, SO_SNDTIMEO, &timeout,
                 sizeof(timeout));
    if (::connect(candidate, address->ai_addr, address->ai_addrlen) == 0) {
      socketFd = candidate;
      break;
    }
    ::close(candidate);
  }
  freeaddrinfo(addresses);
  if (socketFd < 0)
    error = "Cannot reach " + url.host;
  return socketFd;
}

// One TLS connection to one host: connect, handshake, send, read. Everything
// the response needs (headers, body, trailers) comes back through pending, so
// bytes read past the header block are never lost.
class Connection {
public:
  Connection() = default;
  ~Connection() { close(); }
  Connection(const Connection &) = delete;
  Connection &operator=(const Connection &) = delete;

  bool open(const Url &url, const DownloadOptions &options,
            std::string &error) {
    fd_ = connectTcp(url, error);
    if (fd_ < 0)
      return false;
    context_ = SSL_CTX_new(TLS_client_method());
    if (context_ == nullptr) {
      error = "Cannot start TLS";
      return false;
    }
    SSL_CTX_set_min_proto_version(context_, TLS1_2_VERSION);
    // A firmware with no CA store at all is why the bundle travels in the pak.
    // Without one the request either runs unverified (only when the caller
    // allows it) or refuses to continue rather than falling back to plaintext.
    if (!options.caBundle.empty()) {
      if (SSL_CTX_load_verify_locations(context_, options.caBundle.c_str(),
                                        nullptr) != 1) {
        error = "Cannot read the certificate bundle";
        return false;
      }
      SSL_CTX_set_verify(context_, SSL_VERIFY_PEER, nullptr);
    } else if (options.allowInsecure) {
      SSL_CTX_set_verify(context_, SSL_VERIFY_NONE, nullptr);
    } else {
      if (SSL_CTX_set_default_verify_paths(context_) != 1) {
        error = "No certificate store is available";
        return false;
      }
      SSL_CTX_set_verify(context_, SSL_VERIFY_PEER, nullptr);
    }
    session_ = SSL_new(context_);
    if (session_ == nullptr) {
      error = "Cannot start TLS";
      return false;
    }
    SSL_set_tlsext_host_name(session_, url.host.c_str());
    SSL_set1_host(session_, url.host.c_str());
    SSL_set_fd(session_, fd_);
    ERR_clear_error();
    if (SSL_connect(session_) != 1) {
      error = "Cannot open a secure connection to " + url.host;
      return false;
    }
    return true;
  }

  bool send(const std::string &request, std::string &error) {
    std::size_t sent = 0;
    while (sent < request.size()) {
      ERR_clear_error();
      const int wrote = SSL_write(session_, request.data() + sent,
                                  static_cast<int>(request.size() - sent));
      if (wrote <= 0) {
        error = "The request was not sent";
        return false;
      }
      sent += static_cast<std::size_t>(wrote);
    }
    return true;
  }

  // Appends at least one more chunk; closed says the server ended the body.
  bool readMore(std::string &pending, bool &closed, std::string &error) {
    char buffer[64 * 1024];
    ERR_clear_error();
    const int got = SSL_read(session_, buffer, sizeof(buffer));
    if (got > 0) {
      pending.append(buffer, static_cast<std::size_t>(got));
      closed = false;
      return true;
    }
    const int reason = SSL_get_error(session_, got);
    if (reason == SSL_ERROR_ZERO_RETURN || reason == SSL_ERROR_SYSCALL) {
      closed = true;
      return true;
    }
    closed = true;
    error = reason == SSL_ERROR_WANT_READ || reason == SSL_ERROR_WANT_WRITE
                ? "The download timed out"
                : "The download was interrupted";
    return false;
  }

  void close() {
    if (session_ != nullptr) {
      SSL_shutdown(session_);
      SSL_free(session_);
      session_ = nullptr;
    }
    if (context_ != nullptr) {
      SSL_CTX_free(context_);
      context_ = nullptr;
    }
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

private:
  int fd_ = -1;
  SSL_CTX *context_ = nullptr;
  SSL *session_ = nullptr;
};

struct Response {
  int status = 0;
  std::string location;
  bool chunked = false;
  std::uint64_t length = 0;
  bool hasLength = false;
};

std::string lowerCase(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return text;
}

bool readHead(Connection &connection, std::string &pending, Response &response,
              std::string &error) {
  std::size_t end = std::string::npos;
  for (;;) {
    end = pending.find("\r\n\r\n");
    if (end != std::string::npos)
      break;
    if (pending.size() > kMaximumHeadBytes) {
      error = "The download server sent no usable answer";
      return false;
    }
    bool closed = false;
    if (!connection.readMore(pending, closed, error))
      return false;
    if (closed) {
      error = "The download server closed the connection";
      return false;
    }
  }
  const std::string head = pending.substr(0, end);
  pending.erase(0, end + 4);

  const std::size_t lineEnd = head.find("\r\n");
  const std::string statusLine =
      lineEnd == std::string::npos ? head : head.substr(0, lineEnd);
  if (statusLine.rfind("HTTP/", 0) != 0) {
    error = "The download server sent no usable answer";
    return false;
  }
  const std::size_t space = statusLine.find(' ');
  if (space == std::string::npos || statusLine.size() < space + 4) {
    error = "The download server sent no usable answer";
    return false;
  }
  response.status = std::stoi(statusLine.substr(space + 1, 3));

  std::size_t at = lineEnd == std::string::npos ? head.size() : lineEnd + 2;
  while (at < head.size()) {
    const std::size_t next = head.find("\r\n", at);
    const std::string line = head.substr(
        at, next == std::string::npos ? std::string::npos : next - at);
    at = next == std::string::npos ? head.size() : next + 2;
    const std::size_t colon = line.find(':');
    if (colon == std::string::npos)
      continue;
    const std::string name = lowerCase(line.substr(0, colon));
    std::string value = line.substr(colon + 1);
    const std::size_t first = value.find_first_not_of(" \t");
    value = first == std::string::npos ? std::string() : value.substr(first);
    if (name == "location") {
      response.location = value;
    } else if (name == "transfer-encoding") {
      response.chunked = lowerCase(value).find("chunked") != std::string::npos;
    } else if (name == "content-length") {
      try {
        response.length = std::stoull(value);
        response.hasLength = true;
      } catch (...) {
        response.hasLength = false;
      }
    }
  }
  return true;
}

// Copies the body into target, honouring chunked framing when the server uses
// it and the announced length otherwise.
bool readBody(Connection &connection, std::string &pending, const Response &response,
              const std::string &target, std::uint64_t maximumBytes,
              std::uint64_t &written, std::string &error) {
  std::ofstream file(target, std::ios::binary | std::ios::trunc);
  if (!file) {
    error = "Cannot write the downloaded file";
    return false;
  }
  auto append = [&](const char *bytes, std::size_t count) {
    if (written + count > maximumBytes) {
      error = "The download is larger than expected";
      return false;
    }
    file.write(bytes, static_cast<std::streamsize>(count));
    if (!file)
      return false;
    written += count;
    return true;
  };
  auto take = [&](std::uint64_t want) {
    while (pending.size() < want) {
      bool closed = false;
      if (!connection.readMore(pending, closed, error))
        return false;
      if (closed) {
        error = "The download was interrupted";
        return false;
      }
    }
    return true;
  };

  if (response.chunked) {
    for (;;) {
      // A chunk size line is hex, and may carry ";ext" after the size.
      std::string line;
      for (;;) {
        const std::size_t end = pending.find("\r\n");
        if (end != std::string::npos) {
          line = pending.substr(0, end);
          pending.erase(0, end + 2);
          break;
        }
        bool closed = false;
        if (!connection.readMore(pending, closed, error))
          return false;
        if (closed) {
          error = "The download was interrupted";
          return false;
        }
      }
      const std::size_t mark = line.find(';');
      const std::string sizeText =
          mark == std::string::npos ? line : line.substr(0, mark);
      if (sizeText.empty()) {
        error = "The download server sent no usable answer";
        return false;
      }
      std::uint64_t size = 0;
      try {
        size = std::stoull(sizeText, nullptr, 16);
      } catch (...) {
        error = "The download server sent no usable answer";
        return false;
      }
      if (size == 0)
        break;
      if (!take(size))
        return false;
      if (!append(pending.data(), static_cast<std::size_t>(size)))
        return false;
      pending.erase(0, static_cast<std::size_t>(size));
      if (pending.size() < 2 && !take(2))
        return false;
      pending.erase(0, 2); // The CRLF that ends the chunk.
      if (error.empty() && !file)
        return false;
      if (error.empty())
        continue;
      return false;
    }
    return true;
  }

  if (response.hasLength) {
    if (!take(response.length))
      return false;
    return append(pending.data(), static_cast<std::size_t>(response.length));
  }

  // No length: the server closes when it is done.
  for (;;) {
    if (!pending.empty()) {
      if (!append(pending.data(), pending.size()))
        return false;
      pending.clear();
    }
    bool closed = false;
    if (!connection.readMore(pending, closed, error))
      return false;
    if (closed)
      return true;
  }
}

} // namespace

DownloadStatus httpsGetFile(const std::string &url, const std::string &target,
                            std::uint64_t maximumBytes, std::uint64_t &written,
                            std::string &error, const DownloadOptions &options) {
  error.clear();
  written = 0;
  std::string current = url;
  for (int redirect = 0; redirect <= kMaximumRedirects; ++redirect) {
    Url parsed;
    if (!parseUrl(current, parsed)) {
      error = "The download URL is not https";
      return DownloadStatus::Failed;
    }
    Connection connection;
    if (!connection.open(parsed, options, error))
      return DownloadStatus::Network;
    const std::string request = "GET " + parsed.target + " HTTP/1.1\r\n" +
                                "Host: " + parsed.host + "\r\n" +
                                "User-Agent: " + kUserAgent + "\r\n" +
                                "Accept: */*\r\n" +
                                "Connection: close\r\n\r\n";
    if (!connection.send(request, error))
      return DownloadStatus::Network;
    std::string pending;
    Response response;
    if (!readHead(connection, pending, response, error))
      return DownloadStatus::Network;
    if (response.status >= 300 && response.status < 400) {
      if (response.location.empty()) {
        error = "The download server sent an unusable redirect";
        return DownloadStatus::Failed;
      }
      current = response.location;
      continue;
    }
    if (response.status == 404 || response.status == 403 ||
        response.status == 410) {
      error = "The download server does not have that file";
      return DownloadStatus::NotFound;
    }
    if (response.status != 200) {
      error = "The download failed (HTTP status " +
              std::to_string(response.status) + ")";
      return DownloadStatus::Failed;
    }
    if (!readBody(connection, pending, response, target, maximumBytes, written,
                  error))
      return DownloadStatus::Failed;
    return written != 0 ? DownloadStatus::Ok : DownloadStatus::Failed;
  }
  error = "The download redirected too many times";
  return DownloadStatus::Failed;
}

} // namespace launcher::io

#else

namespace launcher::io {

DownloadStatus httpsGetFile(const std::string &, const std::string &,
                            std::uint64_t, std::uint64_t &written,
                            std::string &error, const DownloadOptions &) {
  written = 0;
  error = "This build has no HTTPS client";
  return DownloadStatus::Failed;
}

} // namespace launcher::io

#endif

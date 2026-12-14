#pragma once

#include <functional>
#include <map>
#include <stop_token>
#include <string>
#include <string_view>

namespace neoagent::net {

struct HttpRequestOptions {
  std::map<std::string, std::string> headers;
  long timeout_ms = 120000;
  long connect_timeout_ms = 15000;
  bool follow_redirects = true;
  long max_redirects = 10;
  bool verify_ssl = true;
  std::string user_agent = "NeoAgent/0.1.0";
};

struct HttpResponse {
  int status_code = 0;
  std::string body;
  std::string error;
  std::map<std::string, std::string> headers;

  [[nodiscard]] bool ok() const noexcept {
    return error.empty() && status_code >= 200 && status_code < 300;
  }
};

using StreamChunkCallback = std::function<bool(std::string_view)>;

class CurlGlobalGuard {
 public:
  CurlGlobalGuard();
  ~CurlGlobalGuard();
  CurlGlobalGuard(const CurlGlobalGuard&) = delete;
  CurlGlobalGuard& operator=(const CurlGlobalGuard&) = delete;
};

class HttpClient {
 public:
  HttpClient() = default;
  virtual ~HttpClient() = default;

  virtual HttpResponse get(std::string_view url,
                           const HttpRequestOptions& opts = {},
                           std::stop_token stop_token = {}) const;

  virtual HttpResponse post(std::string_view url,
                            std::string_view body,
                            const HttpRequestOptions& opts = {},
                            std::stop_token stop_token = {}) const;

  virtual HttpResponse post_stream(std::string_view url,
                                   std::string_view body,
                                   const HttpRequestOptions& opts,
                                   const StreamChunkCallback& on_chunk,
                                   std::stop_token stop_token = {}) const;
};

}  // namespace neoagent::net

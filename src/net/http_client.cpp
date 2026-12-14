#include "neoagent/net/http_client.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <mutex>

namespace neoagent::net {

namespace {

std::atomic<int> g_curl_init_count{0};
std::mutex g_curl_init_mutex;

void ensure_curl_initialized() {
  if (g_curl_init_count.load(std::memory_order_acquire) > 0) {
    return;
  }
  std::lock_guard lock(g_curl_init_mutex);
  if (g_curl_init_count.load(std::memory_order_relaxed) == 0) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    g_curl_init_count.store(1, std::memory_order_release);
  }
}

struct WriteContext {
  std::string* body = nullptr;
  const StreamChunkCallback* stream_cb = nullptr;
  std::stop_token stop_token;
  bool aborted = false;
};

size_t write_callback(char* ptr, size_t size, size_t nmemb, void* userdata) {
  auto* ctx = static_cast<WriteContext*>(userdata);
  const size_t total = size * nmemb;
  if (ctx->stop_token.stop_requested()) {
    ctx->aborted = true;
    return 0;
  }
  std::string_view chunk(ptr, total);
  if (ctx->stream_cb && *ctx->stream_cb) {
    if (!(*ctx->stream_cb)(chunk)) {
      ctx->aborted = true;
      return 0;
    }
  } else if (ctx->body) {
    ctx->body->append(chunk);
  }
  return total;
}

size_t header_callback(char* buffer, size_t size, size_t nitems, void* userdata) {
  const size_t total = size * nitems;
  auto* headers = static_cast<std::map<std::string, std::string>*>(userdata);
  std::string_view line(buffer, total);
  while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
    line.remove_suffix(1);
  }
  const auto colon = line.find(':');
  if (colon != std::string_view::npos) {
    std::string key(line.substr(0, colon));
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::string_view val = line.substr(colon + 1);
    while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) {
      val.remove_prefix(1);
    }
    (*headers)[std::move(key)] = std::string(val);
  }
  return total;
}

int progress_callback(void* clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  auto* st = static_cast<std::stop_token*>(clientp);
  if (st && st->stop_requested()) {
    return 1;
  }
  return 0;
}

HttpResponse perform_request(std::string_view method,
                             std::string_view url,
                             std::string_view body,
                             const HttpRequestOptions& opts,
                             const StreamChunkCallback* stream_cb,
                             std::stop_token stop_token) {
  ensure_curl_initialized();

  HttpResponse response;
  CURL* curl = curl_easy_init();
  if (!curl) {
    response.error = "curl_easy_init failed";
    return response;
  }

  struct curl_slist* header_list = nullptr;
  for (const auto& [k, v] : opts.headers) {
    std::string line = k + ": " + v;
    header_list = curl_slist_append(header_list, line.c_str());
  }

  std::string url_str(url);
  curl_easy_setopt(curl, CURLOPT_URL, url_str.c_str());
  curl_easy_setopt(curl, CURLOPT_USERAGENT, opts.user_agent.c_str());
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, opts.connect_timeout_ms);
  if (opts.timeout_ms > 0) {
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, opts.timeout_ms);
  }
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, opts.follow_redirects ? 1L : 0L);
  curl_easy_setopt(curl, CURLOPT_MAXREDIRS, opts.max_redirects);

  if (opts.verify_ssl) {
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
#ifdef _WIN32
    // Use Windows native root certificate store with static OpenSSL
    curl_easy_setopt(curl, CURLOPT_SSL_OPTIONS, CURLSSLOPT_NATIVE_CA);
#endif
  } else {
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
  }

  if (header_list) {
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
  }

  if (method == "POST") {
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
  }

  WriteContext write_ctx;
  write_ctx.body = &response.body;
  write_ctx.stream_cb = stream_cb;
  write_ctx.stop_token = stop_token;

  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &write_ctx);
  curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_callback);
  curl_easy_setopt(curl, CURLOPT_HEADERDATA, &response.headers);

  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_callback);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &stop_token);

  char errbuf[CURL_ERROR_SIZE] = {0};
  curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);

  const CURLcode rc = curl_easy_perform(curl);
  long http_code = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
  response.status_code = static_cast<int>(http_code);

  if (rc != CURLE_OK) {
    if (write_ctx.aborted || stop_token.stop_requested()) {
      response.error = "request cancelled";
    } else if (errbuf[0] != '\0') {
      response.error = errbuf;
    } else {
      response.error = curl_easy_strerror(rc);
    }
  }

  if (header_list) {
    curl_slist_free_all(header_list);
  }
  curl_easy_cleanup(curl);
  return response;
}

}  // namespace

CurlGlobalGuard::CurlGlobalGuard() {
  std::lock_guard lock(g_curl_init_mutex);
  if (g_curl_init_count.fetch_add(1, std::memory_order_acq_rel) == 0) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
  }
}

CurlGlobalGuard::~CurlGlobalGuard() {
  std::lock_guard lock(g_curl_init_mutex);
  if (g_curl_init_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
    curl_global_cleanup();
  }
}

HttpResponse HttpClient::get(std::string_view url,
                             const HttpRequestOptions& opts,
                             std::stop_token stop_token) const {
  return perform_request("GET", url, "", opts, nullptr, stop_token);
}

HttpResponse HttpClient::post(std::string_view url,
                              std::string_view body,
                              const HttpRequestOptions& opts,
                              std::stop_token stop_token) const {
  return perform_request("POST", url, body, opts, nullptr, stop_token);
}

HttpResponse HttpClient::post_stream(std::string_view url,
                                     std::string_view body,
                                     const HttpRequestOptions& opts,
                                     const StreamChunkCallback& on_chunk,
                                     std::stop_token stop_token) const {
  return perform_request("POST", url, body, opts, &on_chunk, stop_token);
}

}  // namespace neoagent::net

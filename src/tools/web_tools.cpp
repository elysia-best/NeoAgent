#include "neoagent/tools/tool.hpp"

#include "neoagent/config/settings.hpp"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <regex>
#include <sstream>

namespace neoagent::tools {

namespace {

std::string url_encode(std::string_view s) {
  std::ostringstream oss;
  oss << std::hex << std::uppercase;
  for (unsigned char c : s) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      oss << static_cast<char>(c);
    } else if (c == ' ') {
      oss << '+';
    } else {
      oss << '%' << std::setw(2) << std::setfill('0') << static_cast<int>(c);
    }
  }
  return oss.str();
}

std::string strip_html_to_markdown(const std::string& html) {
  // Remove <script> and <style> blocks
  std::string s = std::regex_replace(
      html, std::regex(R"(<(script|style|noscript)[^>]*>[\s\S]*?</\1>)", std::regex::icase), " ");
  // Convert basic block tags to newlines
  s = std::regex_replace(s, std::regex(R"(</?(p|div|br|li|tr|h[1-6])[^>]*>)", std::regex::icase),
                         "\n");
  // Strip remaining HTML tags
  s = std::regex_replace(s, std::regex(R"(<[^>]+>)"), "");
  // Decode common HTML entities
  auto replace_all = [&](const std::string& from, const std::string& to) {
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
      s.replace(pos, from.size(), to);
      pos += to.size();
    }
  };
  replace_all("&amp;", "&");
  replace_all("&lt;", "<");
  replace_all("&gt;", ">");
  replace_all("&quot;", "\"");
  replace_all("&#39;", "'");
  replace_all("&nbsp;", " ");

  // Collapse excessive blank lines
  std::istringstream iss(s);
  std::ostringstream oss;
  std::string line;
  int empty_run = 0;
  while (std::getline(iss, line)) {
    const auto first = line.find_first_not_of(" \t\r");
    if (first == std::string::npos) {
      if (++empty_run <= 1) oss << "\n";
    } else {
      empty_run = 0;
      const auto last = line.find_last_not_of(" \t\r");
      oss << line.substr(first, last - first + 1) << "\n";
    }
  }
  std::string out = oss.str();
  if (out.size() > 32000) {
    out.resize(32000);
    out += "\n... [truncated]";
  }
  return out;
}

ToolResult search_tavily(const std::string& query,
                         int num_results,
                         const std::string& api_key,
                         const std::string& endpoint,
                         const net::HttpClient& http,
                         std::stop_token stop_token) {
  nlohmann::json body = {{"api_key", api_key},
                         {"query", query},
                         {"max_results", num_results},
                         {"search_depth", "basic"}};
  net::HttpRequestOptions opts;
  opts.headers["content-type"] = "application/json";
  auto resp = http.post(endpoint, body.dump(), opts, stop_token);
  if (!resp.ok()) {
    return {"Tavily search failed: " + (!resp.error.empty() ? resp.error : resp.body), true, ""};
  }
  try {
    auto j = nlohmann::json::parse(resp.body);
    std::ostringstream oss;
    oss << "WebSearch (Tavily) results for: " << query << "\n\n";
    int idx = 1;
    if (j.contains("results") && j["results"].is_array()) {
      for (const auto& r : j["results"]) {
        oss << idx++ << ". " << r.value("title", "") << "\n"
            << "   URL: " << r.value("url", "") << "\n"
            << "   " << r.value("content", "") << "\n\n";
      }
    }
    return {oss.str(), false, ""};
  } catch (const std::exception& e) {
    return {std::string("Failed to parse Tavily JSON: ") + e.what(), true, ""};
  }
}

ToolResult search_brave(const std::string& query,
                        int num_results,
                        const std::string& api_key,
                        const std::string& endpoint,
                        const net::HttpClient& http,
                        std::stop_token stop_token) {
  const std::string url =
      endpoint + "?q=" + url_encode(query) + "&count=" + std::to_string(num_results);
  net::HttpRequestOptions opts;
  opts.headers["accept"] = "application/json";
  opts.headers["x-subscription-token"] = api_key;
  auto resp = http.get(url, opts, stop_token);
  if (!resp.ok()) {
    return {"Brave search failed: " + (!resp.error.empty() ? resp.error : resp.body), true, ""};
  }
  try {
    auto j = nlohmann::json::parse(resp.body);
    std::ostringstream oss;
    oss << "WebSearch (Brave) results for: " << query << "\n\n";
    int idx = 1;
    if (j.contains("web") && j["web"].contains("results") && j["web"]["results"].is_array()) {
      for (const auto& r : j["web"]["results"]) {
        oss << idx++ << ". " << r.value("title", "") << "\n"
            << "   URL: " << r.value("url", "") << "\n"
            << "   " << r.value("description", "") << "\n\n";
      }
    }
    return {oss.str(), false, ""};
  } catch (const std::exception& e) {
    return {std::string("Failed to parse Brave JSON: ") + e.what(), true, ""};
  }
}

ToolResult search_bing_fallback(const std::string& query,
                                int num_results,
                                const net::HttpClient& http,
                                std::stop_token stop_token) {
  const std::string url = "https://www.bing.com/search?q=" + url_encode(query);
  net::HttpRequestOptions opts;
  opts.headers["accept-language"] = "en-US,en;q=0.9";
  opts.user_agent =
      "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) "
      "Chrome/128.0.0.0 Safari/537.36";
  auto resp = http.get(url, opts, stop_token);
  if (!resp.ok()) {
    return {"Bing fallback search failed: " + resp.error, true, ""};
  }

  std::ostringstream oss;
  oss << "WebSearch (Bing fallback) results for: " << query << "\n\n";
  // Extract <li class="b_algo">...<a href="...">Title</a>...<p>Snippet</p>
  std::regex item_re(R"re(<h2[^>]*>\s*<a[^>]+href="([^"]+)"[^>]*>([\s\S]*?)</a>)re",
                     std::regex::icase);
  auto begin = std::sregex_iterator(resp.body.begin(), resp.body.end(), item_re);
  auto end = std::sregex_iterator();
  int count = 0;
  for (auto it = begin; it != end && count < num_results; ++it) {
    const std::string href = (*it)[1].str();
    const std::string title = strip_html_to_markdown((*it)[2].str());
    if (href.starts_with("http")) {
      oss << ++count << ". " << title << "   URL: " << href << "\n\n";
    }
  }
  if (count == 0) {
    oss << "(No structured results extracted; raw text excerpt)\n"
        << strip_html_to_markdown(resp.body).substr(0, 2000);
  }
  return {oss.str(), false, ""};
}

// ---- WebSearchTool ----
class WebSearchTool final : public Tool {
 public:
  std::string name() const override { return "WebSearch"; }
  std::string description() const override {
    return "Search the web using Tavily, Brave, or zero-key Bing fallback.";
  }
  nlohmann::json input_schema() const override {
    return {{"type", "object"},
            {"properties",
             {{"query", {{"type", "string"}, {"description", "Search query"}}},
              {"num_results", {{"type", "integer"}, {"description", "Max results (default 5)"}}}}},
            {"required", nlohmann::json::array({"query"})}};
  }
  bool is_read_only() const override { return true; }

  ToolResult execute(const nlohmann::json& input,
                     ToolExecutionContext& ctx,
                     std::stop_token stop_token) override {
    const std::string query = input.value("query", "");
    if (query.empty()) return {"Missing required 'query'", true, ""};
    if (!ctx.http) return {"HTTP client unavailable", true, ""};
    const int num_results = std::clamp(input.value("num_results", 5), 1, 20);

    const std::string adapter = ctx.settings ? ctx.settings->web_search_adapter : "auto";
    const std::string tavily_key = config::get_env_var("TAVILY_API_KEY");
    std::string brave_key = config::get_env_var("BRAVE_SEARCH_API_KEY");
    if (brave_key.empty()) brave_key = config::get_env_var("BRAVE_API_KEY");

    const std::string tavily_ep =
        ctx.settings ? ctx.settings->tavily_endpoint : "https://api.tavily.com/search";
    const std::string brave_ep =
        ctx.settings ? ctx.settings->brave_endpoint : "https://api.search.brave.com/res/v1/web/search";

    if (adapter == "tavily" || (adapter == "auto" && !tavily_key.empty())) {
      if (tavily_key.empty()) return {"TAVILY_API_KEY is not set", true, ""};
      return search_tavily(query, num_results, tavily_key, tavily_ep, *ctx.http, stop_token);
    }
    if (adapter == "brave" || (adapter == "auto" && !brave_key.empty())) {
      if (brave_key.empty()) return {"BRAVE_API_KEY / BRAVE_SEARCH_API_KEY is not set", true, ""};
      return search_brave(query, num_results, brave_key, brave_ep, *ctx.http, stop_token);
    }
    return search_bing_fallback(query, num_results, *ctx.http, stop_token);
  }
};

// ---- WebFetchTool ----
class WebFetchTool final : public Tool {
 public:
  std::string name() const override { return "WebFetch"; }
  std::string description() const override {
    return "Fetch a URL over HTTP/HTTPS using libcurl+OpenSSL and return clean text/Markdown.";
  }
  nlohmann::json input_schema() const override {
    return {{"type", "object"},
            {"properties",
             {{"url", {{"type", "string"}, {"description", "URL to fetch"}}}}},
            {"required", nlohmann::json::array({"url"})}};
  }
  bool is_read_only() const override { return true; }

  ToolResult execute(const nlohmann::json& input,
                     ToolExecutionContext& ctx,
                     std::stop_token stop_token) override {
    const std::string url = input.value("url", "");
    if (url.empty()) return {"Missing required 'url'", true, ""};
    if (!ctx.http) return {"HTTP client unavailable", true, ""};

    net::HttpRequestOptions opts;
    opts.timeout_ms = 30000;
    auto resp = ctx.http->get(url, opts, stop_token);
    if (!resp.ok()) {
      return {"WebFetch HTTP " + std::to_string(resp.status_code) + " error: " + resp.error, true,
              ""};
    }
    return {strip_html_to_markdown(resp.body), false, ""};
  }
};

}  // namespace

std::unique_ptr<Tool> make_web_search_tool() { return std::make_unique<WebSearchTool>(); }
std::unique_ptr<Tool> make_web_fetch_tool() { return std::make_unique<WebFetchTool>(); }

}  // namespace neoagent::tools

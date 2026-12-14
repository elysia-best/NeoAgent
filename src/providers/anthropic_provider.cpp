#include "neoagent/providers/provider.hpp"

#include "neoagent/net/sse_parser.hpp"

#include <map>

namespace neoagent::providers {

nlohmann::json build_anthropic_payload(const ModelRequest& req) {
  nlohmann::json messages = nlohmann::json::array();
  for (const auto& msg : req.messages) {
    if (msg.role == core::Role::System) continue;
    nlohmann::json content = nlohmann::json::array();
    for (const auto& b : msg.blocks) {
      content.push_back(b.to_json());
    }
    messages.push_back({{"role", core::to_string(msg.role)}, {"content", content}});
  }

  nlohmann::json payload = {
      {"model", req.model},
      {"max_tokens", req.max_tokens},
      {"stream", true},
      {"messages", messages},
  };

  if (!req.system_prompt.empty()) {
    payload["system"] = req.system_prompt;
  }

  if (!req.tools.empty()) {
    nlohmann::json tools = nlohmann::json::array();
    for (const auto& t : req.tools) {
      tools.push_back({{"name", t.name},
                       {"description", t.description},
                       {"input_schema", t.input_schema}});
    }
    payload["tools"] = std::move(tools);
  }
  return payload;
}

class AnthropicProvider final : public ModelProvider {
 public:
  AnthropicProvider(config::ProviderConfig cfg, std::shared_ptr<net::HttpClient> http)
      : cfg_(std::move(cfg)), http_(std::move(http)) {}

  std::string id() const override { return cfg_.id; }

  bool stream(const ModelRequest& req,
              const StreamEventCallback& on_event,
              std::stop_token stop_token) override {
    const std::string api_key = cfg_.resolve_api_key();
    if (api_key.empty()) {
      core::StreamEvent err;
      err.type = core::StreamEventType::Error;
      err.text = "Missing API key for provider '" + cfg_.id + "' (set " + cfg_.api_key_env + ")";
      if (on_event) on_event(err);
      return false;
    }

    std::string url = cfg_.base_url;
    while (!url.empty() && url.back() == '/') url.pop_back();
    url += "/v1/messages";

    net::HttpRequestOptions opts;
    opts.headers["Content-Type"] = "application/json";
    opts.headers["x-api-key"] = api_key;
    opts.headers["anthropic-version"] = "2023-06-01";
    opts.headers["Accept"] = "text/event-stream";

    const std::string body =
        build_anthropic_payload(req).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    net::SseParser parser;
    std::map<int, std::string> active_tool_ids;
    std::string raw_error_body;
    bool had_events = false;

    auto handle_sse = [&](const net::SseEvent& ev) {
      if (ev.data.empty()) return;
      had_events = true;
      try {
        auto j = nlohmann::json::parse(ev.data);
        const std::string type = j.value("type", ev.event);

        if (type == "message_start" && j.contains("message") && j["message"].contains("usage")) {
          const auto& u = j["message"]["usage"];
          core::StreamEvent se;
          se.type = core::StreamEventType::Usage;
          se.usage.cache_read_tokens = u.value("cache_read_input_tokens", int64_t{0});
          se.usage.cache_write_tokens = u.value("cache_creation_input_tokens", int64_t{0});
          se.usage.input_tokens = u.value("input_tokens", int64_t{0}) +
                                  se.usage.cache_read_tokens + se.usage.cache_write_tokens;
          if (on_event) on_event(se);
        } else if (type == "content_block_start" && j.contains("content_block")) {
          const int idx = j.value("index", 0);
          const auto& cb = j["content_block"];
          if (cb.value("type", "") == "tool_use") {
            const std::string tid = cb.value("id", "");
            active_tool_ids[idx] = tid;
            core::StreamEvent se;
            se.type = core::StreamEventType::ToolUseStart;
            se.tool_use_id = tid;
            se.tool_name = cb.value("name", "");
            if (on_event) on_event(se);
          }
        } else if (type == "content_block_delta" && j.contains("delta")) {
          const int idx = j.value("index", 0);
          const auto& d = j["delta"];
          const std::string dtype = d.value("type", "");
          if (dtype == "text_delta") {
            core::StreamEvent se;
            se.type = core::StreamEventType::TextDelta;
            se.text = d.value("text", "");
            if (on_event) on_event(se);
          } else if (dtype == "thinking_delta") {
            core::StreamEvent se;
            se.type = core::StreamEventType::ThinkingDelta;
            se.text = d.value("thinking", "");
            if (on_event) on_event(se);
          } else if (dtype == "input_json_delta") {
            core::StreamEvent se;
            se.type = core::StreamEventType::ToolUseInputDelta;
            se.tool_use_id = active_tool_ids[idx];
            se.text = d.value("partial_json", "");
            if (on_event) on_event(se);
          }
        } else if (type == "content_block_stop") {
          const int idx = j.value("index", 0);
          if (auto it = active_tool_ids.find(idx); it != active_tool_ids.end()) {
            core::StreamEvent se;
            se.type = core::StreamEventType::ToolUseEnd;
            se.tool_use_id = it->second;
            if (on_event) on_event(se);
            active_tool_ids.erase(it);
          }
        } else if (type == "message_delta") {
          if (j.contains("usage")) {
            core::StreamEvent se;
            se.type = core::StreamEventType::Usage;
            se.usage.output_tokens = j["usage"].value("output_tokens", int64_t{0});
            if (on_event) on_event(se);
          }
          if (j.contains("delta") && j["delta"].contains("stop_reason") &&
              j["delta"]["stop_reason"].is_string()) {
            core::StreamEvent se;
            se.type = core::StreamEventType::MessageStop;
            se.stop_reason = j["delta"]["stop_reason"].get<std::string>();
            if (on_event) on_event(se);
          }
        } else if (type == "error") {
          core::StreamEvent se;
          se.type = core::StreamEventType::Error;
          se.text = j.contains("error") ? j["error"].value("message", j.dump()) : j.dump();
          if (on_event) on_event(se);
        }
      } catch (...) {
      }
    };

    auto resp = http_->post_stream(
        url, body, opts,
        [&](std::string_view chunk) {
          if (raw_error_body.size() < 4096) raw_error_body.append(chunk);
          parser.feed(chunk, handle_sse);
          return !stop_token.stop_requested();
        },
        stop_token);
    parser.flush(handle_sse);

    if (!resp.ok()) {
      core::StreamEvent err;
      err.type = core::StreamEventType::Error;
      err.text = "Anthropic HTTP " + std::to_string(resp.status_code) + ": " +
                 (!resp.error.empty() ? resp.error : raw_error_body);
      if (on_event) on_event(err);
      return false;
    }
    return had_events || resp.ok();
  }

 private:
  config::ProviderConfig cfg_;
  std::shared_ptr<net::HttpClient> http_;
};

std::unique_ptr<ModelProvider> make_anthropic_provider(const config::ProviderConfig& cfg,
                                                       std::shared_ptr<net::HttpClient> http) {
  return std::make_unique<AnthropicProvider>(cfg, std::move(http));
}

}  // namespace neoagent::providers

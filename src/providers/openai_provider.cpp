#include "neoagent/providers/provider.hpp"

#include "neoagent/net/sse_parser.hpp"

#include <map>

namespace neoagent::providers {

std::unique_ptr<ModelProvider> make_anthropic_provider(const config::ProviderConfig& cfg,
                                                       std::shared_ptr<net::HttpClient> http);

nlohmann::json build_openai_payload(const ModelRequest& req, const std::string& compat_profile) {
  nlohmann::json messages = nlohmann::json::array();
  if (!req.system_prompt.empty()) {
    messages.push_back({{"role", "system"}, {"content", req.system_prompt}});
  }

  for (const auto& msg : req.messages) {
    if (msg.role == core::Role::System) {
      messages.push_back({{"role", "system"}, {"content", msg.plain_text()}});
      continue;
    }

    if (msg.role == core::Role::Assistant) {
      std::string text;
      std::string reasoning;
      nlohmann::json tool_calls = nlohmann::json::array();
      for (const auto& b : msg.blocks) {
        if (b.type == core::BlockType::Text) {
          text += b.text;
        } else if (b.type == core::BlockType::Thinking) {
          reasoning += b.text;
        } else if (b.type == core::BlockType::ToolUse) {
          tool_calls.push_back({{"id", b.tool_use_id},
                                {"type", "function"},
                                {"function",
                                 {{"name", b.tool_name},
                                  {"arguments", b.tool_input.dump()}}}});
        }
      }
      nlohmann::json am = {{"role", "assistant"}};
      if (!text.empty() || tool_calls.empty()) am["content"] = text;
      else am["content"] = nullptr;
      if (!tool_calls.empty()) am["tool_calls"] = std::move(tool_calls);
      if (compat_profile == "deepseek" && !reasoning.empty()) {
        am["reasoning_content"] = reasoning;
      }
      messages.push_back(std::move(am));
    } else {
      // User message may contain tool_result blocks (become role="tool") + text blocks
      std::string user_text;
      for (const auto& b : msg.blocks) {
        if (b.type == core::BlockType::ToolResult) {
          messages.push_back({{"role", "tool"},
                              {"tool_call_id", b.tool_use_id},
                              {"content", b.text}});
        } else if (b.type == core::BlockType::Text) {
          if (!user_text.empty()) user_text.push_back('\n');
          user_text += b.text;
        }
      }
      if (!user_text.empty()) {
        messages.push_back({{"role", "user"}, {"content", user_text}});
      }
    }
  }

  nlohmann::json payload = {
      {"model", req.model},
      {"messages", messages},
      {"stream", true},
      {"max_tokens", req.max_tokens},
  };

  // Compat matrix: omit stream_options for providers that reject it
  if (compat_profile != "groq") {
    payload["stream_options"] = {{"include_usage", true}};
  }

  if (!req.tools.empty()) {
    nlohmann::json tools = nlohmann::json::array();
    for (const auto& t : req.tools) {
      tools.push_back({{"type", "function"},
                       {"function",
                        {{"name", t.name},
                         {"description", t.description},
                         {"parameters", t.input_schema}}}});
    }
    payload["tools"] = std::move(tools);
  }

  return payload;
}

class OpenAiCompatProvider final : public ModelProvider {
 public:
  OpenAiCompatProvider(config::ProviderConfig cfg, std::shared_ptr<net::HttpClient> http)
      : cfg_(std::move(cfg)), http_(std::move(http)) {}

  std::string id() const override { return cfg_.id; }

  bool stream(const ModelRequest& req,
              const StreamEventCallback& on_event,
              std::stop_token stop_token) override {
    const std::string api_key = cfg_.resolve_api_key();
    const bool is_local = cfg_.base_url.find("localhost") != std::string::npos ||
                          cfg_.base_url.find("127.0.0.1") != std::string::npos;
    if (api_key.empty() && !is_local) {
      core::StreamEvent err;
      err.type = core::StreamEventType::Error;
      err.text = "Missing API key for provider '" + cfg_.id + "' (" + cfg_.base_url +
                 "). Set env var " + (cfg_.api_key_env.empty() ? "OPENAI_API_KEY" : cfg_.api_key_env) +
                 " or configure \"apiKey\" in ~/.neoagent/providers.json or settings.json.";
      if (on_event) on_event(err);
      return false;
    }

    std::string url = cfg_.base_url;
    while (!url.empty() && url.back() == '/') url.pop_back();
    url += "/chat/completions";

    net::HttpRequestOptions opts;
    opts.headers["Content-Type"] = "application/json";
    opts.headers["Accept"] = "text/event-stream";
    if (!api_key.empty()) {
      opts.headers["Authorization"] = "Bearer " + api_key;
    }

    const std::string body =
        build_openai_payload(req, cfg_.compat_profile)
            .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    net::SseParser parser;
    std::map<int, std::string> tool_ids;
    std::string raw_error_body;
    bool had_events = false;

    auto handle_sse = [&](const net::SseEvent& ev) {
      if (ev.data.empty() || ev.data == "[DONE]") return;
      had_events = true;
      try {
        auto j = nlohmann::json::parse(ev.data);
        if (j.contains("usage") && j["usage"].is_object()) {
          const auto& u = j["usage"];
          core::StreamEvent se;
          se.type = core::StreamEventType::Usage;
          se.usage.input_tokens = u.value("prompt_tokens", int64_t{0});
          se.usage.output_tokens = u.value("completion_tokens", int64_t{0});
          if (u.contains("prompt_tokens_details") && u["prompt_tokens_details"].is_object()) {
            se.usage.cache_read_tokens =
                u["prompt_tokens_details"].value("cached_tokens", int64_t{0});
          } else if (u.contains("prompt_cache_hit_tokens")) {
            se.usage.cache_read_tokens = u.value("prompt_cache_hit_tokens", int64_t{0});
          }
          if (on_event) on_event(se);
        }
        if (!j.contains("choices") || !j["choices"].is_array() || j["choices"].empty()) {
          return;
        }
        const auto& choice = j["choices"][0];
        if (choice.contains("delta") && choice["delta"].is_object()) {
          const auto& d = choice["delta"];
          if (d.contains("reasoning_content") && d["reasoning_content"].is_string()) {
            core::StreamEvent se;
            se.type = core::StreamEventType::ThinkingDelta;
            se.text = d["reasoning_content"].get<std::string>();
            if (on_event) on_event(se);
          }
          if (d.contains("content") && d["content"].is_string()) {
            core::StreamEvent se;
            se.type = core::StreamEventType::TextDelta;
            se.text = d["content"].get<std::string>();
            if (on_event) on_event(se);
          }
          if (d.contains("tool_calls") && d["tool_calls"].is_array()) {
            for (const auto& tc : d["tool_calls"]) {
              const int idx = tc.value("index", 0);
              if (tc.contains("id") && tc["id"].is_string()) {
                tool_ids[idx] = tc["id"].get<std::string>();
                core::StreamEvent se;
                se.type = core::StreamEventType::ToolUseStart;
                se.tool_use_id = tool_ids[idx];
                if (tc.contains("function") && tc["function"].is_object()) {
                  se.tool_name = tc["function"].value("name", "");
                }
                if (on_event) on_event(se);
              }
              if (tc.contains("function") && tc["function"].is_object() &&
                  tc["function"].contains("arguments") &&
                  tc["function"]["arguments"].is_string()) {
                core::StreamEvent se;
                se.type = core::StreamEventType::ToolUseInputDelta;
                se.tool_use_id = tool_ids[idx];
                se.text = tc["function"]["arguments"].get<std::string>();
                if (on_event) on_event(se);
              }
            }
          }
        }
        if (choice.contains("finish_reason") && choice["finish_reason"].is_string()) {
          for (const auto& [_, tid] : tool_ids) {
            core::StreamEvent te;
            te.type = core::StreamEventType::ToolUseEnd;
            te.tool_use_id = tid;
            if (on_event) on_event(te);
          }
          tool_ids.clear();

          core::StreamEvent se;
          se.type = core::StreamEventType::MessageStop;
          se.stop_reason = choice["finish_reason"].get<std::string>();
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
      err.text = "OpenAI-compat HTTP " + std::to_string(resp.status_code) + ": " +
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

std::unique_ptr<ModelProvider> create_provider(const config::ProviderConfig& cfg,
                                               std::shared_ptr<net::HttpClient> http) {
  if (cfg.kind == "anthropic") {
    return make_anthropic_provider(cfg, std::move(http));
  }
  return std::make_unique<OpenAiCompatProvider>(cfg, std::move(http));
}

}  // namespace neoagent::providers

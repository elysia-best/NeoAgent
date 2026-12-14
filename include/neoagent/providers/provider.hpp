#pragma once

#include "neoagent/config/settings.hpp"
#include "neoagent/core/message.hpp"
#include "neoagent/net/http_client.hpp"

#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <stop_token>
#include <string>
#include <vector>

namespace neoagent::providers {

struct ToolDefinition {
  std::string name;
  std::string description;
  nlohmann::json input_schema;
};

struct ModelRequest {
  std::string model;
  std::string system_prompt;
  std::vector<core::Message> messages;
  std::vector<ToolDefinition> tools;
  int max_tokens = 8192;
};

using StreamEventCallback = std::function<void(const core::StreamEvent&)>;

class ModelProvider {
 public:
  virtual ~ModelProvider() = default;
  virtual std::string id() const = 0;

  virtual bool stream(const ModelRequest& req,
                      const StreamEventCallback& on_event,
                      std::stop_token stop_token = {}) = 0;
};

// Pure wire-format helpers exposed for unit testing
nlohmann::json build_anthropic_payload(const ModelRequest& req);
nlohmann::json build_openai_payload(const ModelRequest& req, const std::string& compat_profile);

std::unique_ptr<ModelProvider> create_provider(const config::ProviderConfig& cfg,
                                               std::shared_ptr<net::HttpClient> http);

}  // namespace neoagent::providers

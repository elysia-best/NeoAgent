#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace neoagent::config {

struct ProviderConfig {
  std::string id;
  std::string kind = "openai-compat";  // "anthropic" or "openai-compat"
  std::string base_url;
  std::string api_key;                 // optional inline key
  std::string api_key_env;             // env var holding API key
  std::string default_model;
  std::string compat_profile = "strict-openai";  // "strict-openai", "deepseek", "groq", "permissive"

  std::string resolve_api_key() const;
};

struct Settings {
  std::string active_provider = "anthropic";
  std::string active_model;
  std::string permission_mode = "default";
  bool sandbox_enabled = true;
  bool sandbox_allow_network = false;
  std::string web_search_adapter = "auto";  // "auto", "tavily", "brave", "bing"
  std::string tavily_endpoint = "https://api.tavily.com/search";
  std::string brave_endpoint = "https://api.search.brave.com/res/v1/web/search";
  std::string plans_directory;
  std::string system_prompt;
  std::string append_system_prompt;
  int max_turns = 50;
  int max_tokens = 8192;
  int64_t compact_token_threshold = 120000;
  std::vector<std::string> allow_rules;
  std::vector<std::string> deny_rules;
  std::map<std::string, ProviderConfig> providers;

  std::optional<ProviderConfig> get_provider(const std::string& id) const;
  std::string effective_model() const;
};

std::filesystem::path get_home_dir();
std::filesystem::path get_neoagent_dir();
std::string get_env_var(const std::string& name);

Settings load_settings(const std::filesystem::path& working_dir,
                       const std::optional<std::filesystem::path>& explicit_config = std::nullopt);

}  // namespace neoagent::config

#include "neoagent/config/settings.hpp"

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <fstream>

namespace neoagent::config {

std::string get_env_var(const std::string& name) {
  if (name.empty()) return {};
  const char* val = std::getenv(name.c_str());
  return val ? std::string(val) : std::string{};
}

std::string ProviderConfig::resolve_api_key() const {
  if (!api_key.empty()) return api_key;
  if (!api_key_env.empty()) {
    auto v = get_env_var(api_key_env);
    if (!v.empty()) return v;
  }
  if (kind == "anthropic") {
    if (auto v = get_env_var("ANTHROPIC_API_KEY"); !v.empty()) return v;
  } else if (kind == "openai-compat") {
    if (auto v = get_env_var("OPENAI_API_KEY"); !v.empty()) return v;
  }
  return {};
}

std::optional<ProviderConfig> Settings::get_provider(const std::string& id) const {
  if (auto it = providers.find(id); it != providers.end()) {
    return it->second;
  }
  return std::nullopt;
}

std::string Settings::effective_model() const {
  if (!active_model.empty()) return active_model;
  if (auto p = get_provider(active_provider); p && !p->default_model.empty()) {
    return p->default_model;
  }
  return "claude-sonnet-4-20250514";
}

std::filesystem::path get_home_dir() {
#ifdef _WIN32
  if (auto h = get_env_var("USERPROFILE"); !h.empty()) return h;
  if (auto h = get_env_var("HOME"); !h.empty()) return h;
  return "C:\\";
#else
  if (auto h = get_env_var("HOME"); !h.empty()) return h;
  return "/tmp";
#endif
}

std::filesystem::path get_neoagent_dir() {
  if (auto custom = get_env_var("NEOAGENT_HOME"); !custom.empty()) {
    return custom;
  }
  return get_home_dir() / ".neoagent";
}

namespace {

void register_builtin_providers(Settings& s) {
  s.providers["anthropic"] = ProviderConfig{
      .id = "anthropic",
      .kind = "anthropic",
      .base_url = "https://api.anthropic.com",
      .api_key = "",
      .api_key_env = "ANTHROPIC_API_KEY",
      .default_model = "claude-sonnet-4-20250514",
      .compat_profile = "anthropic",
  };
  s.providers["openai"] = ProviderConfig{
      .id = "openai",
      .kind = "openai-compat",
      .base_url = "https://api.openai.com/v1",
      .api_key = "",
      .api_key_env = "OPENAI_API_KEY",
      .default_model = "gpt-4o",
      .compat_profile = "strict-openai",
  };
  s.providers["deepseek"] = ProviderConfig{
      .id = "deepseek",
      .kind = "openai-compat",
      .base_url = "https://api.deepseek.com/v1",
      .api_key = "",
      .api_key_env = "DEEPSEEK_API_KEY",
      .default_model = "deepseek-chat",
      .compat_profile = "deepseek",
  };
  s.providers["groq"] = ProviderConfig{
      .id = "groq",
      .kind = "openai-compat",
      .base_url = "https://api.groq.com/openai/v1",
      .api_key = "",
      .api_key_env = "GROQ_API_KEY",
      .default_model = "llama-3.3-70b-versatile",
      .compat_profile = "groq",
  };
  s.providers["qwen"] = ProviderConfig{
      .id = "qwen",
      .kind = "openai-compat",
      .base_url = "https://dashscope.aliyuncs.com/compatible-mode/v1",
      .api_key = "",
      .api_key_env = "DASHSCOPE_API_KEY",
      .default_model = "qwen-plus",
      .compat_profile = "permissive",
  };
  s.providers["ollama"] = ProviderConfig{
      .id = "ollama",
      .kind = "openai-compat",
      .base_url = "http://localhost:11434/v1",
      .api_key = "ollama",
      .api_key_env = "OLLAMA_API_KEY",
      .default_model = "qwen2.5-coder:14b",
      .compat_profile = "permissive",
  };
}

void merge_provider_array(Settings& s, const nlohmann::json& arr) {
  if (!arr.is_array()) return;
  for (const auto& item : arr) {
    if (!item.is_object() || !item.contains("id")) continue;
    const std::string id = item.value("id", "");
    if (id.empty()) continue;
    ProviderConfig p = s.providers.contains(id) ? s.providers[id] : ProviderConfig{};
    p.id = id;
    if (item.contains("kind")) p.kind = item["kind"].get<std::string>();
    if (item.contains("baseUrl")) p.base_url = item["baseUrl"].get<std::string>();
    else if (item.contains("base_url")) p.base_url = item["base_url"].get<std::string>();
    if (item.contains("apiKey")) p.api_key = item["apiKey"].get<std::string>();
    else if (item.contains("api_key")) p.api_key = item["api_key"].get<std::string>();
    if (item.contains("apiKeyEnv")) p.api_key_env = item["apiKeyEnv"].get<std::string>();
    else if (item.contains("api_key_env")) p.api_key_env = item["api_key_env"].get<std::string>();
    if (item.contains("defaultModel")) p.default_model = item["defaultModel"].get<std::string>();
    else if (item.contains("default_model")) p.default_model = item["default_model"].get<std::string>();
    if (item.contains("compatRule")) p.compat_profile = item["compatRule"].get<std::string>();
    else if (item.contains("compat_profile")) p.compat_profile = item["compat_profile"].get<std::string>();
    s.providers[p.id] = std::move(p);
  }
}

void merge_providers_file(Settings& s, const std::filesystem::path& path) {
  std::ifstream ifs(path);
  if (!ifs) return;
  try {
    auto j = nlohmann::json::parse(ifs);
    if (j.is_array()) {
      merge_provider_array(s, j);
    } else if (j.is_object() && j.contains("providers")) {
      merge_provider_array(s, j["providers"]);
    }
  } catch (...) {
  }
}

void merge_settings_file(Settings& s, const std::filesystem::path& path) {
  std::ifstream ifs(path);
  if (!ifs) return;
  try {
    auto j = nlohmann::json::parse(ifs);
    if (!j.is_object()) return;
    if (j.contains("env") && j["env"].is_object()) {
      for (const auto& [k, v] : j["env"].items()) {
        if (v.is_string()) {
#ifdef _WIN32
          _putenv_s(k.c_str(), v.get<std::string>().c_str());
#else
          setenv(k.c_str(), v.get<std::string>().c_str(), 0);
#endif
        }
      }
    }
    if (j.contains("provider")) s.active_provider = j["provider"].get<std::string>();
    if (j.contains("model")) s.active_model = j["model"].get<std::string>();
    if (j.contains("permissionMode")) s.permission_mode = j["permissionMode"].get<std::string>();
    if (j.contains("webSearchAdapter")) s.web_search_adapter = j["webSearchAdapter"].get<std::string>();
    if (j.contains("plansDirectory")) s.plans_directory = j["plansDirectory"].get<std::string>();
    if (j.contains("systemPrompt")) s.system_prompt = j["systemPrompt"].get<std::string>();
    if (j.contains("appendSystemPrompt")) {
      s.append_system_prompt = j["appendSystemPrompt"].get<std::string>();
    }
    if (j.contains("maxTurns")) s.max_turns = j["maxTurns"].get<int>();
    if (j.contains("maxTokens")) s.max_tokens = j["maxTokens"].get<int>();
    if (j.contains("sandbox") && j["sandbox"].is_object()) {
      const auto& sb = j["sandbox"];
      if (sb.contains("enabled")) s.sandbox_enabled = sb["enabled"].get<bool>();
      if (sb.contains("allowNetwork")) s.sandbox_allow_network = sb["allowNetwork"].get<bool>();
    }
    if (j.contains("permissions") && j["permissions"].is_object()) {
      const auto& p = j["permissions"];
      if (p.contains("defaultMode")) s.permission_mode = p["defaultMode"].get<std::string>();
      if (p.contains("allow") && p["allow"].is_array()) {
        for (const auto& r : p["allow"]) s.allow_rules.push_back(r.get<std::string>());
      }
      if (p.contains("deny") && p["deny"].is_array()) {
        for (const auto& r : p["deny"]) s.deny_rules.push_back(r.get<std::string>());
      }
    }
    if (j.contains("providers") && j["providers"].is_array()) {
      merge_provider_array(s, j["providers"]);
    }
    const std::string top_key = j.value("apiKey", j.value("api_key", ""));
    if (!top_key.empty() && s.providers.contains(s.active_provider)) {
      s.providers[s.active_provider].api_key = top_key;
    }
  } catch (...) {
  }
}

}  // namespace

Settings load_settings(const std::filesystem::path& working_dir,
                       const std::optional<std::filesystem::path>& explicit_config) {
  Settings s;
  register_builtin_providers(s);

  const auto home_neo = get_neoagent_dir();
  s.plans_directory = (home_neo / "plans").string();

  merge_providers_file(s, home_neo / "providers.json");
  merge_settings_file(s, home_neo / "settings.json");
  merge_settings_file(s, working_dir / ".neoagent" / "settings.json");
  merge_settings_file(s, working_dir / ".neoagent" / "settings.local.json");
  if (explicit_config) {
    merge_settings_file(s, *explicit_config);
  }

  // Environment overrides (aligned with claude-code conventions)
  if (auto base = get_env_var("ANTHROPIC_BASE_URL"); !base.empty()) {
    s.providers["anthropic"].base_url = base;
  }
  if (auto base = get_env_var("OPENAI_BASE_URL"); !base.empty()) {
    s.providers["openai"].base_url = base;
  }
  if (get_env_var("CLAUDE_CODE_USE_OPENAI") == "1" ||
      (!get_env_var("OPENAI_API_KEY").empty() && get_env_var("ANTHROPIC_API_KEY").empty())) {
    if (s.active_provider == "anthropic") {
      s.active_provider = "openai";
    }
  }
  if (auto p = get_env_var("NEOAGENT_PROVIDER"); !p.empty()) {
    s.active_provider = p;
  }
  if (auto m = get_env_var("NEOAGENT_MODEL"); !m.empty()) {
    s.active_model = m;
  } else if (auto m2 = get_env_var("OPENAI_MODEL"); !m2.empty() && s.active_provider == "openai") {
    s.active_model = m2;
  }
  if (auto ws = get_env_var("WEB_SEARCH_ADAPTER"); !ws.empty()) {
    s.web_search_adapter = ws;
  }

  return s;
}

}  // namespace neoagent::config

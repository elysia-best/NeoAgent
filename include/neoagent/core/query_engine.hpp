#pragma once

#include "neoagent/config/settings.hpp"
#include "neoagent/core/goal.hpp"
#include "neoagent/core/message.hpp"
#include "neoagent/core/permissions.hpp"
#include "neoagent/core/session_storage.hpp"
#include "neoagent/net/http_client.hpp"
#include "neoagent/providers/provider.hpp"
#include "neoagent/tools/tool.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <stop_token>
#include <string>
#include <vector>

namespace neoagent::core {

enum class AgentEventType {
  TextDelta,
  ThinkingDelta,
  ToolStart,
  ToolProgress,
  ToolEnd,
  ModeChanged,
  GoalUpdated,
  UsageUpdated,
  Info,
  Error,
  TurnComplete
};

struct AgentEvent {
  AgentEventType type = AgentEventType::Info;
  std::string text;
  std::string tool_use_id;
  std::string tool_name;
  nlohmann::json tool_input;
  std::string diff_preview;
  bool is_error = false;
  TokenUsage usage;
};

using AgentEventCallback = std::function<void(const AgentEvent&)>;

enum class TerminalReason {
  Completed,
  MaxTurns,
  Aborted,
  Error
};

struct QueryResult {
  TerminalReason reason = TerminalReason::Completed;
  std::string final_text;
  std::string error;
  int turns = 0;
  TokenUsage usage;
};

class QueryEngine {
 public:
  QueryEngine(std::filesystem::path working_dir,
              config::Settings settings,
              std::shared_ptr<net::HttpClient> http = nullptr,
              std::unique_ptr<providers::ModelProvider> custom_provider = nullptr);

  QueryResult submit_prompt(const std::string& prompt,
                            const AgentEventCallback& on_event = nullptr,
                            std::stop_token stop_token = {});

  bool set_provider(const std::string& provider_id);
  void set_model(const std::string& model);
  void set_permission_mode(PermissionMode mode);
  void set_permission_callback(PermissionCallback cb);
  void set_ask_user_callback(std::function<std::string(const std::string&)> cb);
  void set_sandbox_enabled(bool enabled);

  bool resume_session(const std::string& session_id);
  void clear_conversation();

  const std::string& session_id() const noexcept { return session_id_; }
  const std::filesystem::path& working_dir() const noexcept { return working_dir_; }
  config::Settings& settings() noexcept { return settings_; }
  const config::Settings& settings() const noexcept { return settings_; }
  PermissionContext& permissions() noexcept { return permissions_; }
  const PermissionContext& permissions() const noexcept { return permissions_; }
  GoalManager& goal() noexcept { return goal_; }
  const GoalManager& goal() const noexcept { return goal_; }
  const TokenUsage& total_usage() const noexcept { return total_usage_; }
  const std::vector<Message>& messages() const noexcept { return messages_; }
  const std::vector<tools::TodoItem>& todos() const noexcept { return todos_; }
  const SessionStorage& storage() const noexcept { return storage_; }
  tools::ToolRegistry& tools() noexcept { return tools_; }

 private:
  std::string build_system_prompt() const;
  void compact_if_needed(const AgentEventCallback& on_event);
  void ensure_provider();
  static int64_t now_ms();

  std::filesystem::path working_dir_;
  config::Settings settings_;
  std::shared_ptr<net::HttpClient> http_;
  std::unique_ptr<providers::ModelProvider> provider_;
  bool provider_injected_ = false;

  std::string session_id_;
  SessionStorage storage_;
  PermissionContext permissions_;
  GoalManager goal_;
  tools::ToolRegistry tools_;
  std::vector<Message> messages_;
  std::vector<tools::TodoItem> todos_;
  TokenUsage total_usage_;
  std::function<std::string(const std::string&)> on_ask_user_;
};

}  // namespace neoagent::core

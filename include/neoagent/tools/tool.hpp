#pragma once

#include "neoagent/config/settings.hpp"
#include "neoagent/core/goal.hpp"
#include "neoagent/core/permissions.hpp"
#include "neoagent/net/http_client.hpp"
#include "neoagent/providers/provider.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <stop_token>
#include <string>
#include <vector>

namespace neoagent::tools {

struct TodoItem {
  std::string id;
  std::string content;
  std::string status = "pending";  // pending | in_progress | completed
};

struct ToolExecutionContext {
  std::filesystem::path working_dir;
  std::string session_id;
  config::Settings* settings = nullptr;
  core::PermissionContext* permissions = nullptr;
  core::GoalManager* goal = nullptr;
  std::shared_ptr<net::HttpClient> http;
  std::vector<TodoItem>* todos = nullptr;
  std::function<void(const std::string&)> on_progress;
  std::function<std::string(const std::string& question)> on_ask_user;
};

struct ToolResult {
  std::string output;
  bool is_error = false;
  std::string diff_preview;  // Optional unified diff for TUI / ACP
};

class Tool {
 public:
  virtual ~Tool() = default;
  virtual std::string name() const = 0;
  virtual std::string description() const = 0;
  virtual nlohmann::json input_schema() const = 0;
  virtual bool is_read_only() const { return false; }
  virtual bool is_concurrency_safe() const { return is_read_only(); }
  virtual std::string extract_target_path(const nlohmann::json& /*input*/) const { return {}; }

  virtual ToolResult execute(const nlohmann::json& input,
                             ToolExecutionContext& ctx,
                             std::stop_token stop_token = {}) = 0;
};

class ToolRegistry {
 public:
  void register_tool(std::unique_ptr<Tool> tool);
  Tool* find(const std::string& name) const;
  std::vector<providers::ToolDefinition> definitions() const;
  std::vector<std::string> names() const;

  void register_builtins();

 private:
  std::vector<std::unique_ptr<Tool>> tools_;
};

}  // namespace neoagent::tools

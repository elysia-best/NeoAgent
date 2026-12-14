#pragma once

#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace neoagent::core {

enum class PermissionMode {
  Default,
  AcceptEdits,
  Plan,
  DontAsk,
  BypassPermissions
};

std::string to_string(PermissionMode mode);
PermissionMode permission_mode_from_string(const std::string& s);

enum class PermissionDecision { Allow, Deny, Ask };

struct PermissionRequest {
  std::string tool_name;
  std::string summary;
  nlohmann::json input;
  bool is_plan_exit = false;
  std::string plan_content;
};

struct PermissionResponse {
  bool approved = false;
  bool remember_for_session = false;
  PermissionMode next_mode = PermissionMode::Default;  // Used for ExitPlanMode
  std::string feedback;
};

using PermissionCallback = std::function<PermissionResponse(const PermissionRequest&)>;

struct PermissionContext {
  PermissionMode mode = PermissionMode::Default;
  PermissionMode pre_plan_mode = PermissionMode::Default;
  std::filesystem::path plan_file_path;
  std::vector<std::string> allow_rules;
  std::vector<std::string> deny_rules;
  std::vector<std::string> session_allowed_tools;
  PermissionCallback on_ask;

  PermissionDecision evaluate(const std::string& tool_name,
                              bool is_read_only,
                              const std::string& target_path = "") const;

  PermissionResponse authorize(const std::string& tool_name,
                               bool is_read_only,
                               const nlohmann::json& input,
                               const std::string& target_path = "");
};

}  // namespace neoagent::core

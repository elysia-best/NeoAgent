#include "neoagent/core/permissions.hpp"

#include <algorithm>

namespace neoagent::core {

std::string to_string(PermissionMode mode) {
  switch (mode) {
    case PermissionMode::Default: return "default";
    case PermissionMode::AcceptEdits: return "acceptEdits";
    case PermissionMode::Plan: return "plan";
    case PermissionMode::DontAsk: return "dontAsk";
    case PermissionMode::BypassPermissions: return "bypassPermissions";
  }
  return "default";
}

PermissionMode permission_mode_from_string(const std::string& s) {
  if (s == "acceptEdits" || s == "accept_edits") return PermissionMode::AcceptEdits;
  if (s == "plan") return PermissionMode::Plan;
  if (s == "dontAsk" || s == "dont_ask") return PermissionMode::DontAsk;
  if (s == "bypassPermissions" || s == "bypass_permissions" || s == "yolo") {
    return PermissionMode::BypassPermissions;
  }
  return PermissionMode::Default;
}

namespace {

bool matches_rule(const std::string& rule, const std::string& tool_name) {
  if (rule == "*" || rule == tool_name) return true;
  const auto paren = rule.find('(');
  if (paren != std::string::npos) {
    return rule.substr(0, paren) == tool_name;
  }
  return false;
}

bool is_same_file_path(const std::filesystem::path& a, const std::filesystem::path& b) {
  if (a.empty() || b.empty()) return false;
  std::error_code ec;
  auto ca = std::filesystem::weakly_canonical(a, ec);
  auto cb = std::filesystem::weakly_canonical(b, ec);
  return ca == cb;
}

}  // namespace

PermissionDecision PermissionContext::evaluate(const std::string& tool_name,
                                               bool is_read_only,
                                               const std::string& target_path) const {
  // 1. Explicit deny rules always win
  for (const auto& r : deny_rules) {
    if (matches_rule(r, tool_name)) return PermissionDecision::Deny;
  }

  // 2. Plan mode: allow read-only tools, plan control tools, and writes ONLY to the plan file
  if (mode == PermissionMode::Plan) {
    if (is_read_only || tool_name == "ExitPlanMode" || tool_name == "EnterPlanMode" ||
        tool_name == "AskUserQuestion" || tool_name == "TodoWrite") {
      return PermissionDecision::Allow;
    }
    if ((tool_name == "FileWrite" || tool_name == "FileEdit") &&
        !plan_file_path.empty() && !target_path.empty() &&
        is_same_file_path(plan_file_path, target_path)) {
      return PermissionDecision::Allow;
    }
    return PermissionDecision::Deny;
  }

  // 3. BypassPermissions allows everything not explicitly denied
  if (mode == PermissionMode::BypassPermissions) {
    return PermissionDecision::Allow;
  }

  // 4. Read-only tools are auto-allowed
  if (is_read_only) {
    return PermissionDecision::Allow;
  }

  // 5. Explicit allow rules and session allowlist
  for (const auto& r : allow_rules) {
    if (matches_rule(r, tool_name)) return PermissionDecision::Allow;
  }
  if (std::find(session_allowed_tools.begin(), session_allowed_tools.end(), tool_name) !=
      session_allowed_tools.end()) {
    return PermissionDecision::Allow;
  }

  // 6. AcceptEdits auto-allows file edit/write tools
  if (mode == PermissionMode::AcceptEdits &&
      (tool_name == "FileWrite" || tool_name == "FileEdit")) {
    return PermissionDecision::Allow;
  }

  // 7. DontAsk denies anything not pre-approved
  if (mode == PermissionMode::DontAsk) {
    return PermissionDecision::Deny;
  }

  return PermissionDecision::Ask;
}

PermissionResponse PermissionContext::authorize(const std::string& tool_name,
                                                bool is_read_only,
                                                const nlohmann::json& input,
                                                const std::string& target_path) {
  const auto decision = evaluate(tool_name, is_read_only, target_path);
  if (decision == PermissionDecision::Allow) {
    return {.approved = true};
  }
  if (decision == PermissionDecision::Deny) {
    std::string msg = "Permission denied for tool '" + tool_name + "'";
    if (mode == PermissionMode::Plan) {
      msg += " while in Plan Mode (only read-only tools and editing the plan file '" +
             plan_file_path.string() + "' are allowed)";
    }
    return {.approved = false, .feedback = std::move(msg)};
  }

  if (!on_ask) {
    return {.approved = false, .feedback = "Interactive permission required but no handler attached"};
  }

  PermissionRequest req;
  req.tool_name = tool_name;
  req.input = input;
  req.summary = tool_name + (target_path.empty() ? "" : (" -> " + target_path));
  auto resp = on_ask(req);
  if (resp.approved && resp.remember_for_session) {
    session_allowed_tools.push_back(tool_name);
  }
  return resp;
}

}  // namespace neoagent::core

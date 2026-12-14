#include "neoagent/tools/tool.hpp"

#include "neoagent/core/plan_mode.hpp"

namespace neoagent::tools {

namespace {

// ---- GoalTool ----
class GoalTool final : public Tool {
 public:
  std::string name() const override { return "Goal"; }
  std::string description() const override {
    return "Inspect or update the active Goal objective state (action: 'get' | 'update', "
           "status: 'complete' | 'blocked').";
  }
  nlohmann::json input_schema() const override {
    return {{"type", "object"},
            {"properties",
             {{"action", {{"type", "string"}, {"enum", nlohmann::json::array({"get", "update"})}}},
              {"status",
               {{"type", "string"}, {"enum", nlohmann::json::array({"complete", "blocked"})}}},
              {"reason", {{"type", "string"}, {"description", "Verification or blocker reason"}}}}},
            {"required", nlohmann::json::array({"action"})}};
  }
  bool is_read_only() const override { return true; }

  ToolResult execute(const nlohmann::json& input,
                     ToolExecutionContext& ctx,
                     std::stop_token) override {
    if (!ctx.goal) return {"Goal subsystem unavailable", true, ""};
    const std::string action = input.value("action", "get");
    if (action == "get") {
      return {ctx.goal->format_status(), false, ""};
    }
    const std::string status = input.value("status", "");
    const std::string reason = input.value("reason", "");
    if (status == "complete") {
      ctx.goal->mark_complete(reason);
      return {"Goal marked COMPLETE. " + ctx.goal->format_status(), false, ""};
    }
    if (status == "blocked") {
      const bool escalated = ctx.goal->record_blocked(reason);
      if (escalated) {
        return {"Goal reached consecutive blocked threshold and is now BLOCKED. " +
                    ctx.goal->format_status(),
                false, ""};
      }
      return {"Blocked attempt recorded (" + std::to_string(ctx.goal->state().blocked_attempts) +
                  "/" + std::to_string(core::GoalState::kBlockedConsecutiveThreshold) + "). " +
                  ctx.goal->format_status(),
              false, ""};
    }
    return {"Invalid status for Goal update; expected 'complete' or 'blocked'", true, ""};
  }
};

// ---- EnterPlanModeTool ----
class EnterPlanModeTool final : public Tool {
 public:
  std::string name() const override { return "EnterPlanMode"; }
  std::string description() const override {
    return "Enter Plan Mode (read-only codebase exploration; writes restricted to the session plan file).";
  }
  nlohmann::json input_schema() const override {
    return {{"type", "object"}, {"properties", nlohmann::json::object()}};
  }
  bool is_read_only() const override { return true; }

  ToolResult execute(const nlohmann::json&, ToolExecutionContext& ctx, std::stop_token) override {
    if (!ctx.permissions || !ctx.settings) return {"Permissions unavailable", true, ""};
    const auto plan_path =
        core::PlanModeController::enter(*ctx.permissions, ctx.settings->plans_directory,
                                        ctx.session_id);
    return {"Entered Plan Mode. Write your implementation plan to: " + plan_path.string() +
                "\nCall ExitPlanMode when ready for user approval.",
            false, ""};
  }
};

// ---- ExitPlanModeTool ----
class ExitPlanModeTool final : public Tool {
 public:
  std::string name() const override { return "ExitPlanMode"; }
  std::string description() const override {
    return "Submit the session implementation plan for user approval and exit Plan Mode.";
  }
  nlohmann::json input_schema() const override {
    return {{"type", "object"}, {"properties", nlohmann::json::object()}};
  }
  bool is_read_only() const override { return true; }

  ToolResult execute(const nlohmann::json&, ToolExecutionContext& ctx, std::stop_token) override {
    if (!ctx.permissions) return {"Permissions unavailable", true, ""};
    auto res = core::PlanModeController::exit(*ctx.permissions);
    if (res.approved) {
      return {"Plan approved! Exited Plan Mode (restored mode: " +
                  core::to_string(res.restored_mode) + "). Proceed with implementation.",
              false, ""};
    }
    return {"Plan was NOT approved; remaining in Plan Mode. Feedback: " + res.feedback, true, ""};
  }
};

// ---- TodoWriteTool ----
class TodoWriteTool final : public Tool {
 public:
  std::string name() const override { return "TodoWrite"; }
  std::string description() const override {
    return "Update the structured task checklist for the current session.";
  }
  nlohmann::json input_schema() const override {
    return {{"type", "object"},
            {"properties",
             {{"todos",
               {{"type", "array"},
                {"items",
                 {{"type", "object"},
                  {"properties",
                   {{"id", {{"type", "string"}}},
                    {"content", {{"type", "string"}}},
                    {"status",
                     {{"type", "string"},
                      {"enum", nlohmann::json::array({"pending", "in_progress", "completed"})}}}}},
                  {"required", nlohmann::json::array({"content", "status"})}}}}}}},
            {"required", nlohmann::json::array({"todos"})}};
  }
  bool is_read_only() const override { return true; }

  ToolResult execute(const nlohmann::json& input,
                     ToolExecutionContext& ctx,
                     std::stop_token) override {
    if (!ctx.todos) return {"Todo store unavailable", true, ""};
    if (!input.contains("todos") || !input["todos"].is_array()) {
      return {"Missing 'todos' array", true, ""};
    }
    ctx.todos->clear();
    int idx = 1;
    for (const auto& item : input["todos"]) {
      TodoItem t;
      t.id = item.value("id", std::to_string(idx++));
      t.content = item.value("content", "");
      t.status = item.value("status", "pending");
      ctx.todos->push_back(std::move(t));
    }
    return {"Updated " + std::to_string(ctx.todos->size()) + " todo item(s).", false, ""};
  }
};

// ---- AskUserQuestionTool ----
class AskUserQuestionTool final : public Tool {
 public:
  std::string name() const override { return "AskUserQuestion"; }
  std::string description() const override {
    return "Ask the user a clarifying question and wait for their answer.";
  }
  nlohmann::json input_schema() const override {
    return {{"type", "object"},
            {"properties",
             {{"question", {{"type", "string"}, {"description", "Question to ask the user"}}}}},
            {"required", nlohmann::json::array({"question"})}};
  }
  bool is_read_only() const override { return true; }

  ToolResult execute(const nlohmann::json& input,
                     ToolExecutionContext& ctx,
                     std::stop_token) override {
    const std::string q = input.value("question", "");
    if (q.empty()) return {"Missing 'question'", true, ""};
    if (!ctx.on_ask_user) {
      return {"No interactive user channel attached to answer: " + q, true, ""};
    }
    return {ctx.on_ask_user(q), false, ""};
  }
};

}  // namespace

std::unique_ptr<Tool> make_goal_tool() { return std::make_unique<GoalTool>(); }
std::unique_ptr<Tool> make_enter_plan_mode_tool() { return std::make_unique<EnterPlanModeTool>(); }
std::unique_ptr<Tool> make_exit_plan_mode_tool() { return std::make_unique<ExitPlanModeTool>(); }
std::unique_ptr<Tool> make_todo_write_tool() { return std::make_unique<TodoWriteTool>(); }
std::unique_ptr<Tool> make_ask_user_tool() { return std::make_unique<AskUserQuestionTool>(); }

}  // namespace neoagent::tools

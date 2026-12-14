#include "neoagent/tools/tool.hpp"

namespace neoagent::tools {

// Built-in tool factories declared here and implemented in src/tools/*.cpp
std::unique_ptr<Tool> make_file_read_tool();
std::unique_ptr<Tool> make_file_write_tool();
std::unique_ptr<Tool> make_file_edit_tool();
std::unique_ptr<Tool> make_glob_tool();
std::unique_ptr<Tool> make_grep_tool();
std::unique_ptr<Tool> make_shell_tool();
std::unique_ptr<Tool> make_goal_tool();
std::unique_ptr<Tool> make_enter_plan_mode_tool();
std::unique_ptr<Tool> make_exit_plan_mode_tool();
std::unique_ptr<Tool> make_todo_write_tool();
std::unique_ptr<Tool> make_ask_user_tool();
std::unique_ptr<Tool> make_web_search_tool();
std::unique_ptr<Tool> make_web_fetch_tool();

void ToolRegistry::register_tool(std::unique_ptr<Tool> tool) {
  if (tool) tools_.push_back(std::move(tool));
}

Tool* ToolRegistry::find(const std::string& name) const {
  for (const auto& t : tools_) {
    if (t->name() == name) return t.get();
  }
  return nullptr;
}

std::vector<providers::ToolDefinition> ToolRegistry::definitions() const {
  std::vector<providers::ToolDefinition> defs;
  defs.reserve(tools_.size());
  for (const auto& t : tools_) {
    defs.push_back({t->name(), t->description(), t->input_schema()});
  }
  return defs;
}

std::vector<std::string> ToolRegistry::names() const {
  std::vector<std::string> out;
  out.reserve(tools_.size());
  for (const auto& t : tools_) out.push_back(t->name());
  return out;
}

void ToolRegistry::register_builtins() {
  register_tool(make_file_read_tool());
  register_tool(make_file_write_tool());
  register_tool(make_file_edit_tool());
  register_tool(make_glob_tool());
  register_tool(make_grep_tool());
  register_tool(make_shell_tool());
  register_tool(make_goal_tool());
  register_tool(make_enter_plan_mode_tool());
  register_tool(make_exit_plan_mode_tool());
  register_tool(make_todo_write_tool());
  register_tool(make_ask_user_tool());
  register_tool(make_web_search_tool());
  register_tool(make_web_fetch_tool());
}

}  // namespace neoagent::tools

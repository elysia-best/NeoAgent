#include "neoagent/tools/tool.hpp"

#include "neoagent/sandbox/sandbox.hpp"

#include <sstream>

namespace neoagent::tools {

namespace {

class ShellTool final : public Tool {
 public:
  std::string name() const override { return "Shell"; }
  std::string description() const override {
    return "Execute a shell command inside the cross-platform sandbox (Landlock+Seccomp on Linux, "
           "Job Object+Restricted Token on Windows).";
  }
  nlohmann::json input_schema() const override {
    return {{"type", "object"},
            {"properties",
             {{"command", {{"type", "string"}, {"description", "Shell command to run"}}},
              {"timeout_ms", {{"type", "integer"}, {"description", "Timeout in milliseconds"}}},
              {"allow_network", {{"type", "boolean"}, {"description", "Allow network access"}}}}},
            {"required", nlohmann::json::array({"command"})}};
  }

  ToolResult execute(const nlohmann::json& input,
                     ToolExecutionContext& ctx,
                     std::stop_token stop_token) override {
    const std::string cmd = input.value("command", "");
    if (cmd.empty()) return {"Missing required 'command'", true, ""};

    sandbox::SandboxPolicy policy;
    policy.enabled = ctx.settings ? ctx.settings->sandbox_enabled : true;
    policy.working_dir = ctx.working_dir.string();
    policy.allow_network =
        input.value("allow_network", ctx.settings ? ctx.settings->sandbox_allow_network : false);
    policy.timeout_ms = static_cast<uint32_t>(input.value("timeout_ms", 60000));

    auto res = sandbox::SandboxRunner::run_shell(
        cmd, policy, {},
        [&](std::string_view chunk, bool) {
          if (ctx.on_progress) ctx.on_progress(std::string(chunk));
        },
        stop_token);

    if (!res.error.empty()) {
      return {"Shell execution error: " + res.error, true, ""};
    }

    std::ostringstream oss;
    oss << "[exit_code=" << res.exit_code;
    if (res.sandbox_applied) oss << ", sandbox=" << res.sandbox_note;
    if (res.timed_out) oss << ", TIMED_OUT";
    if (res.cancelled) oss << ", CANCELLED";
    oss << "]\n";
    if (!res.stdout_text.empty()) oss << res.stdout_text;
    if (!res.stderr_text.empty()) {
      if (!res.stdout_text.empty() && res.stdout_text.back() != '\n') oss << "\n";
      oss << "[stderr]\n" << res.stderr_text;
    }

    const bool is_err = (res.exit_code != 0) || res.timed_out || res.cancelled;
    return {oss.str(), is_err, ""};
  }
};

}  // namespace

std::unique_ptr<Tool> make_shell_tool() { return std::make_unique<ShellTool>(); }

}  // namespace neoagent::tools

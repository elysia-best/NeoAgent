#include "internal_use_only/config.hpp"
#include "neoagent/acp/acp_server.hpp"
#include "neoagent/config/settings.hpp"
#include "neoagent/core/plan_mode.hpp"
#include "neoagent/core/query_engine.hpp"
#include "neoagent/net/http_client.hpp"
#include "neoagent/sandbox/sandbox.hpp"
#include "neoagent/tui/tui_app.hpp"

#include <CLI/CLI.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>

int main(int argc, char** argv) {
  neoagent::net::CurlGlobalGuard curl_guard;

  CLI::App app{"NeoAgent - Cross-platform statically linked C++23 AI Coding Agent"};
  bool show_version = false;
  bool acp_mode = false;
  bool plan_mode = false;
  bool continue_latest = false;
  std::string print_prompt;
  std::string output_format = "text";
  std::string provider_id;
  std::string model_name;
  std::string permission_mode;
  std::string goal_objective;
  std::string resume_id;
  std::string sandbox_flag;
  std::string config_file;
  std::string system_prompt;
  std::string append_system_prompt;
  int max_turns = 0;

  app.add_flag("-v,--version", show_version, "Print version information and exit");
  app.add_flag("--acp", acp_mode, "Run as Agent Client Protocol (ACP) stdio JSON-RPC 2.0 server");
  app.add_option("-p,--print", print_prompt, "Run a single prompt headlessly and print output");
  app.add_option("--output-format", output_format, "Output format for --print: text|json|stream-json");
  app.add_option("--provider", provider_id, "Model provider ID (anthropic, openai, deepseek, groq, qwen, ollama, or custom)");
  app.add_option("--model", model_name, "Override active model name");
  app.add_option("--permission-mode", permission_mode, "Permission mode: default|acceptEdits|plan|dontAsk|bypassPermissions");
  app.add_flag("--plan", plan_mode, "Start session in Plan Mode");
  app.add_option("--goal", goal_objective, "Start session with an autonomous Goal objective");
  app.add_flag("-c,--continue", continue_latest, "Continue the most recent session in this workspace");
  auto* resume_opt = app.add_option("-r,--resume", resume_id,
                                    "Resume a session by ID/prefix (or omit ID to open picker)")
                         ->expected(0, 1);
  app.add_option("--sandbox", sandbox_flag, "Enable or disable command sandbox: on|off");
  app.add_option("--max-turns", max_turns, "Maximum agent turns per prompt");
  app.add_option("--config", config_file, "Explicit settings JSON path");
  app.add_option("--system-prompt", system_prompt, "Replace the default base system prompt");
  app.add_option("--append-system-prompt", append_system_prompt,
                 "Append custom instructions to the system prompt");

  CLI11_PARSE(app, argc, argv);

  if (show_version) {
    std::cout << neoagent::config::kProjectName << " " << neoagent::config::kProjectVersion << "\n"
              << neoagent::sandbox::SandboxRunner::describe_capabilities() << "\n";
    return 0;
  }

  // Always direct logs to stderr so stdout stays clean for --acp and --print
  auto err_logger = spdlog::stderr_color_mt("neoagent");
  spdlog::set_default_logger(err_logger);
  spdlog::set_level(spdlog::level::warn);

  const auto cwd = std::filesystem::current_path();
  std::optional<std::filesystem::path> cfg_path;
  if (!config_file.empty()) cfg_path = config_file;

  auto settings = neoagent::config::load_settings(cwd, cfg_path);
  if (!provider_id.empty()) settings.active_provider = provider_id;
  if (!model_name.empty()) settings.active_model = model_name;
  if (!permission_mode.empty()) settings.permission_mode = permission_mode;
  if (plan_mode) settings.permission_mode = "plan";
  if (sandbox_flag == "off" || sandbox_flag == "false") settings.sandbox_enabled = false;
  else if (sandbox_flag == "on" || sandbox_flag == "true") settings.sandbox_enabled = true;
  if (max_turns > 0) settings.max_turns = max_turns;
  if (!system_prompt.empty()) settings.system_prompt = system_prompt;
  if (!append_system_prompt.empty()) settings.append_system_prompt = append_system_prompt;

  // Mode 1: ACP stdio JSON-RPC 2.0 server
  if (acp_mode) {
    neoagent::acp::AcpServer server(cwd, settings, std::cin, std::cout);
    return server.run();
  }

  auto engine = std::make_shared<neoagent::core::QueryEngine>(cwd, settings);
  bool open_resume_picker = false;
  if (continue_latest) {
    if (!engine->resume_session("latest")) {
      std::cerr << "No previous session found to continue in " << cwd.string() << "\n";
    }
  } else if (resume_opt->count() > 0) {
    if (resume_id.empty()) {
      open_resume_picker = true;
    } else if (!engine->resume_session(resume_id)) {
      std::cerr << "Session not found: " << resume_id << "\n";
      return 1;
    }
  }
  if (plan_mode) {
    engine->set_permission_mode(neoagent::core::PermissionMode::Plan);
  }
  if (!goal_objective.empty()) {
    engine->goal().set_objective(goal_objective);
  }

  // Mode 2: Headless --print runner
  if (!print_prompt.empty()) {
    auto res = engine->submit_prompt(print_prompt, [&](const neoagent::core::AgentEvent& ev) {
      if (output_format == "stream-json") {
        nlohmann::json line = {{"type", static_cast<int>(ev.type)},
                               {"text", ev.text},
                               {"tool", ev.tool_name},
                               {"is_error", ev.is_error}};
        std::cout << line.dump() << "\n" << std::flush;
      } else if (output_format == "text" && ev.type == neoagent::core::AgentEventType::TextDelta) {
        std::cout << ev.text << std::flush;
      }
    });

    if (output_format == "json") {
      nlohmann::json out = {{"sessionId", engine->session_id()},
                            {"text", res.final_text},
                            {"turns", res.turns},
                            {"error", res.error},
                            {"usage",
                             {{"input_tokens", res.usage.input_tokens},
                              {"output_tokens", res.usage.output_tokens}}}};
      std::cout << out.dump(2) << "\n";
    } else if (output_format == "text") {
      if (!res.error.empty()) {
        std::cerr << "\nError: " << res.error << "\n";
        return 1;
      }
      std::cout << "\n";
    }
    return res.error.empty() ? 0 : 1;
  }

  // Mode 3: Interactive RTXUI TUI
  return neoagent::tui::run_tui(engine, open_resume_picker);
}

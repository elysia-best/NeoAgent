#include "neoagent/tui/completer.hpp"

#include <algorithm>
#include <cctype>

namespace neoagent::tui {

namespace {

std::string to_lower(std::string_view sv) {
  std::string out(sv);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

bool starts_with_icase(std::string_view text, std::string_view prefix) {
  if (prefix.size() > text.size()) return false;
  return to_lower(text.substr(0, prefix.size())) == to_lower(prefix);
}

struct CmdSpec {
  const char* name;
  const char* description;
  bool needs_args;
};

constexpr CmdSpec kCommands[] = {
    {"/resume", "Resume a previous session (opens picker or pass ID/latest)", false},
    {"/goal", "Start or manage autonomous Goal loop", true},
    {"/plan", "Enter, exit, or inspect Plan Mode", true},
    {"/provider", "Switch model provider (anthropic, openai, deepseek, ...)", true},
    {"/model", "Switch active model name", true},
    {"/mode", "Switch permission mode (default, acceptEdits, plan, bypassPermissions)", true},
    {"/sandbox", "Toggle or inspect cross-platform command sandbox", true},
    {"/status", "Show session, provider, sandbox, and Goal status", false},
    {"/clear", "Clear current conversation transcript", false},
    {"/help", "Show all slash commands and keyboard shortcuts", false},
    {"/exit", "Exit NeoAgent", false},
};

}  // namespace

std::vector<CompletionItem> SlashCompleter::complete(const std::string& input,
                                                     const config::Settings& settings,
                                                     size_t max_items,
                                                     const core::SessionStorage* storage) {
  std::vector<CompletionItem> results;
  if (input.empty() || input.front() != '/') {
    return results;
  }

  const auto space_pos = input.find(' ');
  if (space_pos == std::string::npos) {
    // Stage 1: complete top-level slash command
    for (const auto& cmd : kCommands) {
      if (starts_with_icase(cmd.name, input)) {
        CompletionItem item;
        item.display = cmd.name;
        item.insert_text = std::string(cmd.name) + (cmd.needs_args ? " " : "");
        item.description = cmd.description;
        item.needs_more_args = cmd.needs_args;
        results.push_back(std::move(item));
        if (results.size() >= max_items) break;
      }
    }
    return results;
  }

  // Stage 2: complete subcommand / argument
  const std::string cmd = to_lower(input.substr(0, space_pos));
  std::string arg_prefix = input.substr(space_pos + 1);
  while (!arg_prefix.empty() && arg_prefix.front() == ' ') {
    arg_prefix.erase(arg_prefix.begin());
  }
  // Only complete the first argument token
  if (arg_prefix.find(' ') != std::string::npos) {
    return results;
  }

  auto push_if_match = [&](const std::string& token, const std::string& desc) {
    if (starts_with_icase(token, arg_prefix) && results.size() < max_items) {
      CompletionItem item;
      item.display = cmd + " " + token;
      item.insert_text = cmd + " " + token;
      item.description = desc;
      item.needs_more_args = false;
      results.push_back(std::move(item));
    }
  };

  if (cmd == "/provider") {
    for (const auto& [id, cfg] : settings.providers) {
      std::string desc = cfg.kind + " (" + cfg.default_model + ")";
      if (id == settings.active_provider) desc += " [active]";
      push_if_match(id, desc);
    }
  } else if (cmd == "/mode") {
    push_if_match("default", "Ask before edits and shell commands");
    push_if_match("acceptEdits", "Auto-approve file edits; ask for shell");
    push_if_match("plan", "Read-only exploration; edit plan file only");
    push_if_match("dontAsk", "Deny any tool not explicitly pre-approved");
    push_if_match("bypassPermissions", "Auto-approve all non-denied tools");
  } else if (cmd == "/goal") {
    push_if_match("status", "Show active goal progress and token budget");
    push_if_match("pause", "Pause autonomous goal continuation");
    push_if_match("resume", "Resume paused or blocked goal");
    push_if_match("complete", "Mark current goal as complete");
    push_if_match("clear", "Clear active goal");
  } else if (cmd == "/plan") {
    push_if_match("enter", "Enter read-only Plan Mode");
    push_if_match("exit", "Request approval and exit Plan Mode");
    push_if_match("status", "Show current Plan Mode status and plan file");
  } else if (cmd == "/sandbox") {
    push_if_match("on", "Enable OS sandbox for Shell tool");
    push_if_match("off", "Disable OS sandbox for Shell tool");
    push_if_match("status", "Show platform sandbox capabilities");
  } else if (cmd == "/resume") {
    push_if_match("latest", "Resume the most recent session in this project");
    if (storage) {
      for (const auto& s : storage->list_session_summaries(max_items)) {
        const std::string short_id = s.session_id.substr(0, std::min<size_t>(8, s.session_id.size()));
        push_if_match(short_id, s.updated_at + " · " + s.preview);
      }
    }
  } else if (cmd == "/model") {
    if (auto p = settings.get_provider(settings.active_provider); p && !p->default_model.empty()) {
      push_if_match(p->default_model, "Default model for " + p->id);
    }
    push_if_match("claude-sonnet-4-20250514", "Anthropic Claude Sonnet 4");
    push_if_match("deepseek-chat", "DeepSeek V3 Chat");
    push_if_match("deepseek-reasoner", "DeepSeek R1 Reasoner");
    push_if_match("gpt-4o", "OpenAI GPT-4o");
  }

  return results;
}

}  // namespace neoagent::tui

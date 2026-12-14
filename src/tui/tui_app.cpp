#include "neoagent/tui/tui_app.hpp"

#include "internal_use_only/config.hpp"
#include "neoagent/core/plan_mode.hpp"
#include "neoagent/sandbox/sandbox.hpp"
#include "neoagent/tui/completer.hpp"

#include <rtxui/rtxui.hpp>

#include <algorithm>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <sstream>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace neoagent::tui {

using namespace rtxui;

struct UiMessage {
  std::string kind;   // "user", "assistant", "tool", "system", "error"
  std::string title;  // Header / tool name
  std::string body;   // Markdown or plain content
  std::string extra;  // Diff or detail line

  bool operator==(const UiMessage& other) const = default;
};

void Fields(const UiMessage& m, FieldSink& out) {
  out("kind", m.kind);
  out("title", m.title);
  out("body", m.body);
  out("extra", m.extra);
  out("is_user", m.kind == "user");
  out("is_assistant", m.kind == "assistant");
  out("is_tool", m.kind == "tool");
  out("is_system", m.kind == "system");
  out("is_error", m.kind == "error");
  out("has_extra", !m.extra.empty());
}

void Fields(const CompletionItem& c, FieldSink& out) {
  out("display", c.display);
  out("description", c.description);
  out("pointer", c.selected ? "❯" : " ");
  out("row_class", c.selected ? "sug-row selected" : "sug-row");
}

struct UiResumeItem {
  std::string session_id;
  std::string short_id;
  std::string updated_at;
  std::string count;
  std::string preview;
  bool selected = false;

  bool operator==(const UiResumeItem& other) const = default;
};

void Fields(const UiResumeItem& s, FieldSink& out) {
  out("short_id", s.short_id);
  out("updated_at", s.updated_at);
  out("count", s.count);
  out("preview", s.preview);
  out("pointer", s.selected ? "❯" : " ");
  out("row_class", s.selected ? "resume-row selected" : "resume-row");
}

namespace {

// Truncate UTF-8 string cleanly by display columns (CJK counts as 2) so rows never wrap.
std::string truncate_display_width(std::string_view s, size_t max_cols) {
  std::string out;
  size_t cols = 0;
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    size_t char_len = 1;
    size_t char_cols = 1;
    if (c < 0x80) {
      char_len = 1;
      char_cols = 1;
    } else if ((c & 0xE0) == 0xC0) {
      char_len = 2;
      char_cols = 1;
    } else if ((c & 0xF0) == 0xE0) {
      char_len = 3;
      char_cols = 2;  // CJK / fullwidth
    } else if ((c & 0xF8) == 0xF0) {
      char_len = 4;
      char_cols = 2;
    }
    if (i + char_len > s.size()) break;
    if (cols + char_cols > max_cols) {
      out += "...";
      break;
    }
    if (c == '\r' || c == '\n' || c == '\t') {
      out.push_back(' ');
    } else {
      out.append(s.substr(i, char_len));
    }
    cols += char_cols;
    i += char_len;
  }
  return out;
}

std::string truncate_modal_detail(const std::string& raw, size_t max_lines = 8, size_t max_chars = 480) {
  std::istringstream iss(raw);
  std::ostringstream oss;
  std::string line;
  size_t lines = 0;
  size_t chars = 0;
  bool truncated = false;
  while (std::getline(iss, line)) {
    if (lines >= max_lines || chars >= max_chars) {
      truncated = true;
      break;
    }
    if (line.size() > 100) {
      line = truncate_display_width(line, 96);
    }
    if (lines > 0) oss << "\n";
    oss << line;
    chars += line.size();
    ++lines;
  }
  if (truncated) oss << "\n... (truncated)";
  return oss.str();
}

constexpr std::string_view kMarkdownStylesheet = R"css(
  h1 { color: #38bdf8; font-weight: bold; margin-bottom: 1; }
  h2 { color: #7dd3fc; font-weight: bold; }
  h3 { color: #93c5fd; font-weight: bold; }
  strong { color: #f3f4f6; font-weight: bold; }
  em { color: #bae6fd; }
  code { color: #38bdf8; }
  pre {
    background-color: #161b22;
    border-left: solid;
    border-color: #30363d;
    padding-left: 1;
    display: block;
  }
  blockquote {
    border-left: solid;
    border-color: #4b5563;
    padding-left: 1;
    color: #9ca3af;
  }
  ul, ol { margin-left: 2; }
  a { color: #58a6ff; text-decoration: underline; }
)css";

}  // namespace

class NeoAgentTuiComponent : public Component<NeoAgentTuiComponent> {
 public:
  std::shared_ptr<core::QueryEngine> engine;
  Screen* screen_ptr = nullptr;

  // Welcome banner & status bar state
  std::string cat_art = " /\\_/\\\n( o.o )\n > ^ <";
  std::string app_title;
  std::string cwd_display;
  std::string model_display;
  std::string mode_indicator;
  std::string mode_class = "mode-default";
  std::string sandbox_display;
  std::string usage_display;
  std::string cache_display;
  std::string goal_banner;
  bool has_goal = false;
  bool show_welcome = true;

  // Structured conversation messages
  std::vector<UiMessage> messages;
  std::string streaming_text;
  std::string spinner_text = "Thinking...";
  bool is_running = false;
  bool had_stream_error = false;
  bool pending_scroll_to_bottom = false;
  std::string md_stylesheet{kMarkdownStylesheet};

  // Input & Slash Autocomplete state
  std::string prompt_input;
  std::string last_completed_input;
  std::vector<CompletionItem> suggestions;
  bool has_suggestions = false;
  size_t selected_suggestion = 0;
  std::vector<std::string> input_history;
  int history_index = -1;

  // Interactive permission / plan approval modal state
  bool has_pending_permission = false;
  std::string permission_title;
  std::string permission_detail;

  // Interactive Resume Session Picker modal state
  bool has_resume_picker = false;
  std::vector<UiResumeItem> resume_sessions;
  size_t selected_resume_idx = 0;

  bool show_composer() const { return !has_resume_picker && !has_pending_permission; }

  std::mutex worker_mutex;
  std::stop_source active_stop;
  std::shared_ptr<std::promise<core::PermissionResponse>> pending_perm_promise;
  std::chrono::steady_clock::time_point last_ctrl_c_{};
  bool ctrl_c_armed_ = false;

  void RefreshStatus() {
    app_title = "NeoAgent v" + std::string(config::kProjectVersion);
    cwd_display = engine->working_dir().string();
    model_display = engine->settings().active_provider + " / " + engine->settings().effective_model();
    sandbox_display = engine->settings().sandbox_enabled ? "sandbox:on" : "sandbox:off";
    usage_display = std::to_string(engine->total_usage().total()) + " tok";
    const int cache_pct = static_cast<int>(engine->total_usage().cache_hit_percent() + 0.5);
    cache_display = "cache " + std::to_string(cache_pct) + "%";

    const auto mode = engine->permissions().mode;
    switch (mode) {
      case core::PermissionMode::Default:
        mode_indicator = "▸  default";
        mode_class = "mode-default";
        break;
      case core::PermissionMode::AcceptEdits:
        mode_indicator = "»  accept edits";
        mode_class = "mode-accept";
        break;
      case core::PermissionMode::Plan:
        mode_indicator = "||  plan mode";
        mode_class = "mode-plan";
        break;
      case core::PermissionMode::DontAsk:
        mode_indicator = "×  don't ask";
        mode_class = "mode-default";
        break;
      case core::PermissionMode::BypassPermissions:
        mode_indicator = "!  bypass permissions";
        mode_class = "mode-bypass";
        break;
    }

    has_goal = engine->goal().state().status != core::GoalStatus::Inactive &&
               !engine->goal().state().objective.empty();
    goal_banner = has_goal ? engine->goal().format_status() : "";
  }

  void UpdateSuggestions() {
    if (prompt_input == last_completed_input) return;
    last_completed_input = prompt_input;
    suggestions = SlashCompleter::complete(prompt_input, engine->settings(), 7, &engine->storage());
    has_suggestions = !suggestions.empty();
    if (has_suggestions) {
      if (selected_suggestion >= suggestions.size()) selected_suggestion = 0;
      for (size_t i = 0; i < suggestions.size(); ++i) {
        suggestions[i].selected = (i == selected_suggestion);
      }
    } else {
      selected_suggestion = 0;
    }
  }

  void HydrateFromEngine() {
    messages.clear();
    for (const auto& m : engine->messages()) {
      if (m.is_meta) continue;
      if (m.role == core::Role::User) {
        std::string txt;
        for (const auto& b : m.blocks) {
          if (b.type == core::BlockType::Text) {
            if (!txt.empty()) txt.push_back('\n');
            txt += b.text;
          } else if (b.type == core::BlockType::ToolResult) {
            std::string summary = b.text;
            if (summary.size() > 300) summary = summary.substr(0, 300) + "...";
            PushMessage(b.is_error ? "error" : "tool",
                        b.is_error ? "Tool Result (failed)" : "Tool Result", summary);
          }
        }
        if (!txt.empty()) PushMessage("user", "You", txt);
      } else if (m.role == core::Role::Assistant) {
        for (const auto& b : m.blocks) {
          if (b.type == core::BlockType::Text && !b.text.empty()) {
            PushMessage("assistant", "NeoAgent", b.text);
          } else if (b.type == core::BlockType::ToolUse) {
            PushMessage("tool", b.tool_name, b.tool_input.dump());
          }
        }
      }
    }
    RefreshStatus();
  }

  void OpenResumePicker() {
    auto summaries = engine->storage().list_session_summaries(10);
    if (summaries.empty()) {
      PushMessage("system", "Resume", "No previous sessions found for this workspace.");
      return;
    }
    resume_sessions.clear();
    for (size_t i = 0; i < summaries.size(); ++i) {
      const auto& s = summaries[i];
      UiResumeItem item;
      item.session_id = s.session_id;
      item.short_id = s.session_id.substr(0, std::min<size_t>(8, s.session_id.size()));
      item.updated_at = s.updated_at;
      item.count = std::to_string(s.message_count) + " msgs";
      item.preview = truncate_display_width(s.preview, 44);
      item.selected = (i == 0);
      resume_sessions.push_back(std::move(item));
    }
    selected_resume_idx = 0;
    has_resume_picker = true;
  }

  void CloseResumePicker() { has_resume_picker = false; }

  void SetSelectedResume(size_t idx) {
    if (resume_sessions.empty()) return;
    selected_resume_idx = idx % resume_sessions.size();
    for (size_t i = 0; i < resume_sessions.size(); ++i) {
      resume_sessions[i].selected = (i == selected_resume_idx);
    }
  }

  void PickResumeSession(size_t idx) {
    if (idx >= resume_sessions.size()) return;
    const std::string target_id = resume_sessions[idx].session_id;
    has_resume_picker = false;
    if (engine->resume_session(target_id)) {
      HydrateFromEngine();
      PushMessage("system", "Resumed Session",
                  "Loaded session " + target_id.substr(0, 8) + " (" +
                      std::to_string(engine->messages().size()) + " messages).");
    } else {
      PushMessage("error", "Resume Failed", "Could not load session: " + target_id);
    }
  }

  void SetSelectedSuggestion(size_t idx) {
    if (suggestions.empty()) return;
    selected_suggestion = idx % suggestions.size();
    for (size_t i = 0; i < suggestions.size(); ++i) {
      suggestions[i].selected = (i == selected_suggestion);
    }
  }

  void PickSuggestion(size_t idx) {
    if (idx >= suggestions.size()) return;
    prompt_input = suggestions[idx].insert_text;
    last_completed_input.clear();
    UpdateSuggestions();
  }

  void ScrollToBottom() {
    if (auto el = QueryElement(".transcript")) {
      el.SetScrollY(100000000, false);
    }
    if (auto end = QueryElement("#transcript-end")) {
      end.ScrollIntoView();
    }
  }

  bool Digest() override {
    UpdateSuggestions();
    const bool changed = Component<NeoAgentTuiComponent>::Digest();
    if (pending_scroll_to_bottom) {
      pending_scroll_to_bottom = false;
      ScrollToBottom();
    }
    return changed;
  }

  void PushMessage(std::string kind, std::string title, std::string body, std::string extra = "") {
    messages.push_back({std::move(kind), std::move(title), std::move(body), std::move(extra)});
    if (messages.size() > 200) {
      messages.erase(messages.begin());
    }
    pending_scroll_to_bottom = true;
  }

  void HandleSlashCommand(const std::string& cmd) {
    std::istringstream iss(cmd);
    std::string head;
    iss >> head;
    std::string rest;
    std::getline(iss, rest);
    while (!rest.empty() && rest.front() == ' ') rest.erase(rest.begin());

    if (head == "/exit" || head == "/quit") {
      if (screen_ptr) screen_ptr->Exit();
      return;
    }
    if (head == "/clear") {
      engine->clear_conversation();
      messages.clear();
      streaming_text.clear();
      show_welcome = true;
      RefreshStatus();
      return;
    }
    if (head == "/help") {
      PushMessage("system", "Slash Commands",
                  "/resume [latest|<id>]     Open session picker or resume a previous session\n"
                  "/goal <objective> | status | pause | resume | complete | clear\n"
                  "/plan enter | exit | status\n"
                  "/provider <id>            Switch model provider (Tab to see all)\n"
                  "/model <name>             Switch active model\n"
                  "/mode <mode>              default | acceptEdits | plan | dontAsk | bypassPermissions\n"
                  "/sandbox on | off | status\n"
                  "/status                   Show session diagnostics\n"
                  "/clear                    Clear conversation\n"
                  "/exit                     Quit NeoAgent\n\n"
                  "Shortcuts: Tab = autocomplete · ↑/↓ = navigate completions/history · Esc = cancel");
      return;
    }
    if (head == "/resume" || head == "/continue") {
      if (head == "/continue" || !rest.empty()) {
        const std::string query = (head == "/continue") ? "latest" : rest;
        if (engine->resume_session(query)) {
          HydrateFromEngine();
          PushMessage("system", "Resumed Session",
                      "Loaded session " + engine->session_id().substr(0, 8) + " (" +
                          std::to_string(engine->messages().size()) + " messages).");
        } else {
          PushMessage("error", "Resume Failed", "No matching session found for: " + query);
        }
      } else {
        OpenResumePicker();
      }
      return;
    }
    if (head == "/status") {
      auto prov = engine->settings().get_provider(engine->settings().active_provider);
      std::string key_status = "MISSING";
      std::string base_url = "(unknown)";
      if (prov) {
        base_url = prov->base_url;
        const std::string k = prov->resolve_api_key();
        if (!k.empty()) {
          key_status = "configured (" + k.substr(0, std::min<size_t>(6, k.size())) + "***)";
        } else if (!prov->api_key_env.empty()) {
          key_status = "MISSING (env " + prov->api_key_env + " not set)";
        }
      }
      std::ostringstream oss;
      oss << "Session:  " << engine->session_id() << "\n"
          << "Provider: " << engine->settings().active_provider << " ("
          << engine->settings().effective_model() << ")\n"
          << "Base URL: " << base_url << "\n"
          << "API Key:  " << key_status << "\n"
          << "Mode:     " << core::to_string(engine->permissions().mode) << "\n"
          << "Sandbox:  " << (engine->settings().sandbox_enabled ? "ON - " : "OFF - ")
          << sandbox::SandboxRunner::describe_capabilities() << "\n"
          << "Goal:     " << engine->goal().format_status();
      PushMessage("system", "Status", oss.str());
      return;
    }
    if (head == "/goal") {
      if (rest.empty() || rest == "status") {
        PushMessage("system", "Goal", engine->goal().format_status());
      } else if (rest == "pause") {
        engine->goal().pause();
        PushMessage("system", "Goal", "Paused. " + engine->goal().format_status());
      } else if (rest == "resume" || rest == "continue") {
        engine->goal().resume();
        PushMessage("system", "Goal", "Resumed. " + engine->goal().format_status());
      } else if (rest == "clear") {
        engine->goal().clear();
        PushMessage("system", "Goal", "Cleared active goal.");
      } else if (rest == "complete") {
        engine->goal().mark_complete("Marked complete by user");
        PushMessage("system", "Goal", "Marked complete.");
      } else {
        engine->goal().set_objective(rest);
        PushMessage("system", "Goal Started", rest);
        RefreshStatus();
        StartPromptWorker("Work toward the active goal: " + rest);
        return;
      }
      RefreshStatus();
      return;
    }
    if (head == "/plan") {
      if (rest == "exit") {
        auto res = core::PlanModeController::exit(engine->permissions());
        PushMessage("system", "Plan Mode",
                    res.approved ? ("Exited Plan Mode -> " + core::to_string(res.restored_mode))
                                 : "Stayed in Plan Mode.");
      } else if (rest == "status") {
        PushMessage("system", "Plan Mode",
                    "Mode: " + core::to_string(engine->permissions().mode) +
                        "\nPlan file: " + engine->permissions().plan_file_path.string());
      } else {
        auto p = core::PlanModeController::enter(engine->permissions(),
                                                 engine->settings().plans_directory,
                                                 engine->session_id());
        PushMessage("system", "Plan Mode", "Entered Plan Mode. Plan file: " + p.string());
      }
      RefreshStatus();
      return;
    }
    if (head == "/mode") {
      if (!rest.empty()) {
        engine->set_permission_mode(core::permission_mode_from_string(rest));
        PushMessage("system", "Permission Mode",
                    "Switched to " + core::to_string(engine->permissions().mode));
        RefreshStatus();
      } else {
        PushMessage("system", "Permission Mode",
                    "Current: " + core::to_string(engine->permissions().mode));
      }
      return;
    }
    if (head == "/provider") {
      if (rest.empty()) {
        std::ostringstream oss;
        oss << "Active: " << engine->settings().active_provider << "\nAvailable: ";
        for (const auto& [k, cfg] : engine->settings().providers) {
          oss << k << " (" << cfg.default_model << ")  ";
        }
        PushMessage("system", "Providers", oss.str());
      } else if (engine->set_provider(rest)) {
        PushMessage("system", "Provider",
                    "Switched to " + rest + " (model: " + engine->settings().effective_model() +
                        ")");
        RefreshStatus();
      } else {
        PushMessage("error", "Provider Error", "Unknown provider: " + rest);
      }
      return;
    }
    if (head == "/model") {
      if (!rest.empty()) {
        engine->set_model(rest);
        PushMessage("system", "Model", "Switched model to " + rest);
        RefreshStatus();
      } else {
        PushMessage("system", "Model", "Current model: " + engine->settings().effective_model());
      }
      return;
    }
    if (head == "/sandbox") {
      if (rest == "on") engine->set_sandbox_enabled(true);
      else if (rest == "off") engine->set_sandbox_enabled(false);
      PushMessage("system", "Sandbox",
                  std::string(engine->settings().sandbox_enabled ? "ON — " : "OFF — ") +
                      sandbox::SandboxRunner::describe_capabilities());
      RefreshStatus();
      return;
    }
    PushMessage("error", "Unknown Command", head + " (type /help or press Tab for completions)");
  }

  void StartPromptWorker(std::string text) {
    if (is_running || text.empty()) return;
    is_running = true;
    had_stream_error = false;
    streaming_text.clear();
    spinner_text = "Thinking...";
    PushMessage("user", "You", text);

    std::stop_source ss;
    {
      std::lock_guard lock(worker_mutex);
      active_stop = ss;
    }

    std::thread([this, text = std::move(text), st = ss.get_token()]() {
      auto res = engine->submit_prompt(
          text,
          [this](const core::AgentEvent& ev) {
            PostTask([this, ev]() {
              switch (ev.type) {
                case core::AgentEventType::TextDelta:
                  spinner_text = "Responding...";
                  streaming_text += ev.text;
                  pending_scroll_to_bottom = true;
                  break;
                case core::AgentEventType::ThinkingDelta:
                  spinner_text = "Reasoning...";
                  break;
                case core::AgentEventType::ToolStart:
                  spinner_text = "Running " + ev.tool_name + "...";
                  if (!streaming_text.empty()) {
                    PushMessage("assistant", "NeoAgent", streaming_text);
                    streaming_text.clear();
                  }
                  PushMessage("tool", ev.tool_name, ev.tool_input.dump());
                  break;
                case core::AgentEventType::ToolEnd: {
                  std::string summary = ev.text;
                  if (summary.size() > 500) summary = summary.substr(0, 500) + "...";
                  PushMessage(ev.is_error ? "error" : "tool",
                              ev.tool_name + (ev.is_error ? " (failed)" : " (done)"),
                              summary, ev.diff_preview.substr(0, 500));
                  break;
                }
                case core::AgentEventType::ModeChanged:
                case core::AgentEventType::GoalUpdated:
                case core::AgentEventType::UsageUpdated:
                  RefreshStatus();
                  break;
                case core::AgentEventType::Error:
                  had_stream_error = true;
                  PushMessage("error", "Error", ev.text);
                  break;
                default:
                  break;
              }
            });
          },
          st);

      PostTask([this, res]() {
        if (!streaming_text.empty()) {
          PushMessage("assistant", "NeoAgent", streaming_text);
          streaming_text.clear();
        }
        // Avoid duplicate error message if already emitted via AgentEventType::Error
        if (!res.error.empty() && !had_stream_error) {
          PushMessage("error", "Error", res.error);
        }
        is_running = false;
        spinner_text = "Ready";
        RefreshStatus();
      });
    }).detach();
  }

  void SubmitInput() {
    if (is_running) return;
    std::string text = prompt_input;
    while (!text.empty() && (text.front() == ' ' || text.front() == '\n')) text.erase(text.begin());
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n')) text.pop_back();
    if (text.empty()) return;

    if (input_history.empty() || input_history.back() != text) {
      input_history.push_back(text);
    }
    history_index = -1;
    prompt_input.clear();
    suggestions.clear();
    has_suggestions = false;
    last_completed_input.clear();

    if (text.front() == '/') {
      HandleSlashCommand(text);
      return;
    }
    StartPromptWorker(std::move(text));
  }

  void StopWorker() {
    std::lock_guard lock(worker_mutex);
    active_stop.request_stop();
    spinner_text = "Cancelling...";
  }

  void ResolvePermission(std::string choice) {
    if (!has_pending_permission) return;
    core::PermissionResponse resp;
    if (choice == "allow") {
      resp.approved = true;
      resp.next_mode = core::PermissionMode::AcceptEdits;
    } else if (choice == "always") {
      resp.approved = true;
      resp.remember_for_session = true;
      resp.next_mode = core::PermissionMode::BypassPermissions;
    } else {
      resp.approved = false;
      resp.feedback = "Denied in TUI";
    }
    has_pending_permission = false;
    if (pending_perm_promise) {
      pending_perm_promise->set_value(resp);
      pending_perm_promise.reset();
    }
  }

  bool OnEvent(Event event) override {
    if (event == Event::CtrlC()) {
      const auto now = std::chrono::steady_clock::now();
      const auto elapsed_ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(now - last_ctrl_c_).count();
      if (ctrl_c_armed_ && elapsed_ms <= 2000) {
        if (is_running) StopWorker();
        if (screen_ptr) screen_ptr->Exit();
        return true;
      }
      ctrl_c_armed_ = true;
      last_ctrl_c_ = now;
      if (is_running) {
        StopWorker();
      }
      PushMessage("system", "Exit Hint", "Press Ctrl+C again within 2s to exit NeoAgent.");
      return true;
    }

    if (has_pending_permission) {
      if (event == Event::y() || event == Event::Y()) {
        ResolvePermission("allow");
        return true;
      }
      if (event == Event::a() || event == Event::A()) {
        ResolvePermission("always");
        return true;
      }
      if (event == Event::n() || event == Event::N() || event == Event::Escape()) {
        ResolvePermission("deny");
        return true;
      }
      return Component<NeoAgentTuiComponent>::OnEvent(std::move(event));
    }

    if (has_resume_picker) {
      if (event == Event::Escape()) {
        CloseResumePicker();
        return true;
      }
      if (event == Event::ArrowDown() || event == Event::j()) {
        SetSelectedResume(selected_resume_idx + 1);
        return true;
      }
      if (event == Event::ArrowUp() || event == Event::k()) {
        SetSelectedResume(selected_resume_idx == 0 ? resume_sessions.size() - 1
                                                   : selected_resume_idx - 1);
        return true;
      }
      if (event == Event::Return()) {
        PickResumeSession(selected_resume_idx);
        return true;
      }
      return true;  // Consume other keys while picker is modal so focus cannot escape
    }

    // Esc: dismiss autocomplete, or cancel running generation
    if (event == Event::Escape()) {
      if (is_running) {
        StopWorker();
        return true;
      }
      if (has_suggestions) {
        has_suggestions = false;
        suggestions.clear();
        return true;
      }
      return false;
    }

    // Autocomplete navigation: Up / Down / Tab
    if (has_suggestions && !suggestions.empty()) {
      if (event == Event::ArrowDown()) {
        SetSelectedSuggestion(selected_suggestion + 1);
        return true;
      }
      if (event == Event::ArrowUp()) {
        SetSelectedSuggestion(selected_suggestion == 0 ? suggestions.size() - 1
                                                       : selected_suggestion - 1);
        return true;
      }
      if (event == Event::Tab()) {
        PickSuggestion(selected_suggestion);
        return true;
      }
      if (event == Event::Return()) {
        const auto& sel = suggestions[selected_suggestion];
        // If user typed a prefix like "/pr" -> accept completion; if it needs no more args, run it!
        if (prompt_input != sel.insert_text &&
            prompt_input != sel.display) {
          prompt_input = sel.insert_text;
          last_completed_input.clear();
          if (sel.needs_more_args) {
            UpdateSuggestions();
            return true;
          }
        }
        SubmitInput();
        return true;
      }
    }

    // Prompt history navigation when autocomplete is closed
    if (!has_suggestions && !input_history.empty()) {
      if (event == Event::ArrowUp()) {
        if (history_index < 0) history_index = static_cast<int>(input_history.size()) - 1;
        else if (history_index > 0) --history_index;
        prompt_input = input_history[static_cast<size_t>(history_index)];
        return true;
      }
      if (event == Event::ArrowDown() && history_index >= 0) {
        if (history_index + 1 < static_cast<int>(input_history.size())) {
          ++history_index;
          prompt_input = input_history[static_cast<size_t>(history_index)];
        } else {
          history_index = -1;
          prompt_input.clear();
        }
        return true;
      }
    }

    if (event == Event::Return() && !prompt_input.empty()) {
      SubmitInput();
      return true;
    }

    return Component<NeoAgentTuiComponent>::OnEvent(std::move(event));
  }

  explicit NeoAgentTuiComponent(std::shared_ptr<core::QueryEngine> eng,
                                bool open_resume_picker = false)
      : engine(std::move(eng)) {
    engine->set_permission_callback([this](const core::PermissionRequest& req) {
      auto prom = std::make_shared<std::promise<core::PermissionResponse>>();
      auto fut = prom->get_future();
      PostTask([this, req, prom]() {
        pending_perm_promise = prom;
        permission_title = req.is_plan_exit ? "Approve Plan & Exit Plan Mode"
                                            : ("Allow " + req.tool_name + "?");
        permission_detail = truncate_modal_detail(
            req.is_plan_exit ? req.plan_content : (req.summary + "\n" + req.input.dump(2)));
        has_pending_permission = true;
      });
      return fut.get();
    });

    if (!engine->messages().empty()) {
      HydrateFromEngine();
      PushMessage("system", "Resumed Session",
                  "Continuing session " + engine->session_id().substr(0, 8) + " (" +
                      std::to_string(engine->messages().size()) + " messages).");
    } else {
      RefreshStatus();
    }
    if (open_resume_picker) {
      OpenResumePicker();
    }

    Bind(cat_art);
    Bind(app_title);
    Bind(cwd_display);
    Bind(model_display);
    Bind(mode_indicator);
    Bind(mode_class);
    Bind(sandbox_display);
    Bind(usage_display);
    Bind(cache_display);
    Bind(goal_banner);
    Bind(has_goal);
    Bind(show_welcome);
    Bind(messages);
    Bind(streaming_text);
    Bind(spinner_text);
    Bind(is_running);
    Bind(md_stylesheet);
    Bind(prompt_input);
    Bind(suggestions);
    Bind(has_suggestions);
    Bind(has_pending_permission);
    Bind(permission_title);
    Bind(permission_detail);
    Bind(has_resume_picker);
    Bind(resume_sessions);
    Bind(show_composer);
    Bind(PickSuggestion);
    Bind(PickResumeSession);
    Bind(CloseResumePicker);
    Bind(StopWorker);
    Bind(ResolvePermission);
  }

  std::string_view view = R"html(
    <div class="root">
      <div class="transcript">
        <if condition="{show_welcome}">
          <div class="welcome-card">
            <div class="welcome-left">
              <pre class="cat-art">{cat_art}</pre>
              <div class="welcome-info">
                <div class="logo">{app_title}</div>
                <div class="welcome-meta">{model_display}</div>
                <div class="welcome-cwd">{cwd_display}</div>
              </div>
            </div>
            <div class="welcome-right">
              <div class="tip-title">Tips for getting started</div>
              <div class="tip">• Type <strong>/</strong> for live command autocomplete (Tab / ↑↓)</div>
              <div class="tip">• <strong>/plan</strong> for read-only planning · <strong>/goal</strong> for autonomous loops</div>
              <div class="tip">• <strong>/provider</strong> to switch Anthropic / DeepSeek / OpenAI / Ollama</div>
            </div>
          </div>
        </if>

        <if condition="{has_goal}">
          <div class="goal-banner">◎  {goal_banner}</div>
        </if>

        <div class="messages">
          <for each="{messages}" as="msg">
            <if condition="{msg.is_user}">
              <div class="msg-user">
                <span class="user-chevron">❯</span>
                <span class="user-text">{msg.body}</span>
              </div>
            </if>
            <elif condition="{msg.is_assistant}">
              <div class="msg-assistant">
                <span class="asst-dot">●</span>
                <div class="asst-body">
                  <markdown content="{msg.body}" stylesheet="{md_stylesheet}" />
                </div>
              </div>
            </elif>
            <elif condition="{msg.is_tool}">
              <div class="msg-tool">
                <div class="tool-head">
                  <span class="tool-icon">●</span>
                  <span class="tool-title">{msg.title}</span>
                </div>
                <div class="tool-body">
                  <span class="tool-branch">└</span>
                  <span class="tool-text">{msg.body}</span>
                </div>
                <if condition="{msg.has_extra}">
                  <pre class="tool-diff">{msg.extra}</pre>
                </if>
              </div>
            </elif>
            <elif condition="{msg.is_error}">
              <div class="msg-error">
                <div class="err-head">×  {msg.title}</div>
                <div class="err-body">{msg.body}</div>
              </div>
            </elif>
            <else>
              <div class="msg-system">
                <div class="sys-head">◆  {msg.title}</div>
                <div class="sys-body">{msg.body}</div>
              </div>
            </else>
          </for>

          <if condition="{is_running}">
            <div class="streaming-box">
              <div class="spinner">*  {spinner_text}</div>
              <markdown content="{streaming_text}" stylesheet="{md_stylesheet}" />
            </div>
          </if>
          <div id="transcript-end"></div>
        </div>
      </div>

      <if condition="{has_pending_permission}">
        <div class="perm-modal">
          <div class="perm-title">!  {permission_title}</div>
          <div class="perm-detail-box">
            <pre class="perm-detail">{permission_detail}</pre>
          </div>
          <div class="perm-actions">
            <button onclick="ResolvePermission(allow)">1. Allow once (y)</button>
            <button onclick="ResolvePermission(always)">2. Allow session (a)</button>
            <button onclick="ResolvePermission(deny)">3. Deny (n/Esc)</button>
          </div>
        </div>
      </if>

      <if condition="{has_resume_picker}">
        <div class="resume-modal">
          <div class="resume-header">
            <span class="resume-title">◆  Resume Session</span>
            <span class="resume-hint">↑↓ / j k select · Enter open · Esc cancel</span>
          </div>
          <div class="resume-list">
            <for each="{resume_sessions}" as="sess">
              <div class="{sess.row_class}" onclick="PickResumeSession({$index})">
                <span class="resume-ptr">{sess.pointer}</span>
                <span class="resume-id">{sess.short_id}</span>
                <span class="resume-time">{sess.updated_at}</span>
                <span class="resume-cnt">{sess.count}</span>
                <span class="resume-prev">{sess.preview}</span>
              </div>
            </for>
          </div>
        </div>
      </if>

      <if condition="{show_composer}">
        <div class="composer">
          <div class="prompt-line">
            <span class="prompt-chevron">❯</span>
            <input value="{prompt_input}" placeholder="Ask anything or type / for commands..." />
            <if condition="{is_running}">
              <button class="stop-pill" onclick="StopWorker">Esc to stop</button>
            </if>
          </div>

          <if condition="{has_suggestions}">
            <div class="suggestions">
              <for each="{suggestions}" as="sug">
                <div class="{sug.row_class}" onclick="PickSuggestion({$index})">
                  <span class="sug-ptr">{sug.pointer}</span>
                  <span class="sug-cmd">{sug.display}</span>
                  <span class="sug-desc">{sug.description}</span>
                </div>
              </for>
            </div>
          </if>

          <div class="footer-bar">
            <div class="footer-left">
              <span class="{mode_class}">{mode_indicator}</span>
              <span class="footer-hint"> · Tab complete · /help</span>
            </div>
            <div class="footer-right">
              <span class="footer-model">{model_display}</span>
              <span class="footer-sep"> · </span>
              <span class="footer-sb">{sandbox_display}</span>
              <span class="footer-sep"> · </span>
              <span class="footer-tok">{usage_display}</span>
              <span class="footer-sep"> · </span>
              <span class="footer-cache">{cache_display}</span>
            </div>
          </div>
        </div>
      </if>
    </div>

    <style>
      self {
        --coral: rgb(56, 189, 248);
        --border: rgb(42, 72, 92);
        --muted: rgb(139, 148, 158);
        --fg: rgb(230, 237, 243);
        --bg: rgb(13, 17, 23);
        --surface: rgb(18, 25, 34);

        width: 100%;
        height: 100%;
        color: var(--fg);
        background-color: var(--bg);
      }
      .root {
        display: flex;
        flex-direction: column;
        width: 100%;
        height: 100%;
      }
      .transcript {
        flex-grow: 1;
        overflow-y: auto;
        padding: 1 2;
      }
      .welcome-card {
        display: flex;
        justify-content: space-between;
        border: round;
        border-color: var(--coral);
        background-color: var(--surface);
        padding: 1 2;
        margin-bottom: 1;
        gap: 3;
      }
      .welcome-left {
        display: flex;
        gap: 2;
        align-items: center;
      }
      .cat-art {
        color: var(--coral);
        font-weight: bold;
      }
      .logo {
        color: var(--coral);
        font-weight: bold;
      }
      .welcome-meta {
        color: var(--fg);
      }
      .welcome-cwd {
        color: var(--muted);
      }
      .welcome-right {
        border-left: solid;
        border-color: var(--border);
        padding-left: 2;
      }
      .tip-title {
        color: var(--coral);
        font-weight: bold;
      }
      .tip {
        color: var(--muted);
      }
      .goal-banner {
        border: round;
        border-color: rgb(88, 166, 255);
        background-color: rgb(22, 33, 49);
        color: rgb(121, 192, 255);
        padding: 0 1;
        margin-bottom: 1;
      }
      .messages {
        display: flex;
        flex-direction: column;
        gap: 1;
      }
      .msg-user {
        display: flex;
        gap: 1;
        background-color: var(--surface);
        padding: 0 1;
      }
      .user-chevron {
        color: var(--coral);
        font-weight: bold;
        width: 2;
      }
      .user-text {
        color: var(--fg);
        flex-grow: 1;
      }
      .msg-assistant {
        display: flex;
        gap: 1;
        padding: 0 1;
      }
      .asst-dot {
        color: var(--coral);
        width: 2;
      }
      .asst-body {
        flex-grow: 1;
      }
      .msg-tool {
        padding-left: 1;
        color: var(--muted);
      }
      .tool-head {
        display: flex;
        gap: 1;
      }
      .tool-icon {
        color: var(--coral);
        width: 2;
      }
      .tool-title {
        color: rgb(125, 211, 252);
        font-weight: bold;
      }
      .tool-body {
        display: flex;
        gap: 1;
        color: var(--muted);
        padding-left: 2;
      }
      .tool-branch {
        color: var(--border);
        width: 2;
      }
      .tool-text {
        flex-grow: 1;
      }
      .tool-diff {
        color: rgb(63, 185, 80);
        padding-left: 4;
      }
      .msg-system {
        border-left: solid;
        border-color: var(--border);
        padding-left: 1;
      }
      .sys-head {
        color: rgb(163, 113, 247);
        font-weight: bold;
      }
      .sys-body {
        color: var(--muted);
      }
      .msg-error {
        border-left: solid;
        border-color: rgb(248, 81, 73);
        padding-left: 1;
      }
      .err-head {
        color: rgb(248, 81, 73);
        font-weight: bold;
      }
      .err-body {
        color: rgb(255, 161, 152);
      }
      .streaming-box {
        padding: 0 1;
      }
      .spinner {
        color: var(--coral);
        font-weight: bold;
      }
      .perm-modal {
        display: flex;
        flex-direction: column;
        flex-shrink: 0;
        max-height: 16;
        border: round;
        border-color: rgb(210, 153, 34);
        background-color: var(--surface);
        padding: 1 2;
        margin: 0 2 1 2;
      }
      .perm-title {
        color: rgb(210, 153, 34);
        font-weight: bold;
        flex-shrink: 0;
      }
      .perm-detail-box {
        max-height: 8;
        overflow-y: auto;
        margin-top: 1;
      }
      .perm-detail {
        color: var(--fg);
      }
      .perm-actions {
        display: flex;
        flex-shrink: 0;
        gap: 2;
        margin-top: 1;
      }
      .resume-modal {
        display: flex;
        flex-direction: column;
        flex-shrink: 0;
        border: round;
        border-color: var(--coral);
        background-color: var(--surface);
        padding: 1 2;
        margin: 0 2 1 2;
      }
      .resume-header {
        display: flex;
        justify-content: space-between;
        flex-shrink: 0;
        margin-bottom: 1;
      }
      .resume-title {
        color: var(--coral);
        font-weight: bold;
      }
      .resume-hint {
        color: var(--muted);
      }
      .resume-list {
        display: flex;
        flex-direction: column;
        max-height: 10;
        overflow-y: auto;
      }
      .resume-row {
        display: flex;
        gap: 2;
        padding: 0 1;
      }
      .resume-row.selected {
        background-color: rgb(28, 42, 56);
        color: var(--coral);
      }
      .resume-ptr { color: var(--coral); width: 2; }
      .resume-id { color: var(--coral); font-weight: bold; width: 10; }
      .resume-time { color: var(--muted); width: 17; }
      .resume-cnt { color: var(--muted); width: 9; }
      .resume-prev { color: var(--fg); flex-grow: 1; }
      button {
        border: solid;
        border-color: var(--border);
        padding: 0 1;
      }
      button:focus, button:hover {
        border-color: var(--coral);
        color: var(--coral);
      }
      .composer {
        padding: 0 2 1 2;
      }
      .prompt-line {
        display: flex;
        align-items: center;
        gap: 1;
        border-top: solid;
        border-bottom: solid;
        border-color: var(--border);
        padding: 0 1;
      }
      .prompt-chevron {
        color: var(--coral);
        font-weight: bold;
      }
      input {
        flex-grow: 1;
        background-color: var(--bg);
        color: var(--fg);
      }
      .stop-pill {
        border: none;
        color: rgb(248, 81, 73);
      }
      .suggestions {
        background-color: var(--surface);
        border: round;
        border-color: var(--border);
        padding: 0 1;
        margin-top: 0;
      }
      .sug-row {
        display: flex;
        gap: 2;
        padding: 0 1;
      }
      .sug-row.selected {
        background-color: rgb(33, 38, 45);
        color: var(--coral);
      }
      .sug-ptr {
        color: var(--coral);
        width: 2;
      }
      .sug-cmd {
        color: var(--fg);
        font-weight: bold;
        width: 22;
      }
      .sug-row.selected .sug-cmd {
        color: var(--coral);
      }
      .sug-desc {
        color: var(--muted);
        flex-grow: 1;
      }
      .footer-bar {
        display: flex;
        justify-content: space-between;
        padding: 0 1;
        margin-top: 0;
      }
      .mode-default { color: var(--muted); }
      .mode-accept { color: rgb(163, 113, 247); font-weight: bold; }
      .mode-plan { color: rgb(78, 201, 176); font-weight: bold; }
      .mode-bypass { color: rgb(248, 81, 73); font-weight: bold; }
      .footer-hint { color: var(--muted); }
      .footer-model { color: var(--fg); }
      .footer-sb { color: rgb(63, 185, 80); }
      .footer-tok { color: var(--muted); }
      .footer-cache { color: rgb(125, 211, 252); }
      .footer-sep { color: var(--border); }
    </style>
  )html";
};

int run_tui(std::shared_ptr<core::QueryEngine> engine, bool open_resume_picker) {
  // Prevent RTXUI diagnostics (e.g. literal `{...}` in LLM markdown responses)
  // from printing to stderr and corrupting the terminal frame.
  rtxui::SetDiagnosticHandler([](const rtxui::Diagnostic&) {});
  auto app = Ref<NeoAgentTuiComponent>::New(std::move(engine), open_resume_picker);
  Screen screen(app);
  app->screen_ptr = &screen;
  screen.SetInline(false);
  screen.Loop();
  rtxui::SetDiagnosticHandler(nullptr);
  return 0;
}

}  // namespace neoagent::tui

#include "neoagent/core/query_engine.hpp"

#include "neoagent/core/plan_mode.hpp"
#include "neoagent/sandbox/sandbox.hpp"

#include <chrono>
#include <fstream>
#include <future>
#include <map>
#include <sstream>

namespace neoagent::core {

namespace {
constexpr size_t kMaxToolOutputBytes = 64 * 1024;

std::string truncate_output(std::string s) {
  s = sanitize_utf8(s);
  if (s.size() <= kMaxToolOutputBytes) return s;
  size_t head_end = kMaxToolOutputBytes / 2;
  // Back up to avoid splitting a multi-byte UTF-8 sequence
  while (head_end > 0 && (static_cast<unsigned char>(s[head_end]) & 0xC0) == 0x80) {
    --head_end;
  }
  size_t tail_start = s.size() - (kMaxToolOutputBytes / 2);
  while (tail_start < s.size() && (static_cast<unsigned char>(s[tail_start]) & 0xC0) == 0x80) {
    ++tail_start;
  }
  return s.substr(0, head_end) + "\n\n... [truncated " +
         std::to_string(s.size() - kMaxToolOutputBytes) + " bytes] ...\n\n" +
         s.substr(tail_start);
}
}  // namespace

int64_t QueryEngine::now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

QueryEngine::QueryEngine(std::filesystem::path working_dir,
                         config::Settings settings,
                         std::shared_ptr<net::HttpClient> http,
                         std::unique_ptr<providers::ModelProvider> custom_provider)
    : working_dir_(std::move(working_dir)),
      settings_(std::move(settings)),
      http_(http ? std::move(http) : std::make_shared<net::HttpClient>()),
      provider_(std::move(custom_provider)),
      provider_injected_(provider_ != nullptr),
      session_id_(SessionStorage::generate_session_id()),
      storage_(working_dir_) {
  permissions_.mode = permission_mode_from_string(settings_.permission_mode);
  permissions_.allow_rules = settings_.allow_rules;
  permissions_.deny_rules = settings_.deny_rules;
  tools_.register_builtins();
}

void QueryEngine::ensure_provider() {
  if (provider_) return;
  auto cfg = settings_.get_provider(settings_.active_provider);
  if (!cfg) {
    cfg = settings_.get_provider("openai");
  }
  if (cfg) {
    provider_ = providers::create_provider(*cfg, http_);
  }
}

bool QueryEngine::set_provider(const std::string& provider_id) {
  auto cfg = settings_.get_provider(provider_id);
  if (!cfg) return false;
  settings_.active_provider = provider_id;
  if (!provider_injected_) {
    provider_ = providers::create_provider(*cfg, http_);
  }
  return true;
}

void QueryEngine::set_model(const std::string& model) { settings_.active_model = model; }

void QueryEngine::set_permission_mode(PermissionMode mode) {
  if (mode == PermissionMode::Plan) {
    PlanModeController::enter(permissions_, settings_.plans_directory, session_id_);
  } else {
    permissions_.mode = mode;
  }
}

void QueryEngine::set_permission_callback(PermissionCallback cb) {
  permissions_.on_ask = std::move(cb);
}

void QueryEngine::set_ask_user_callback(std::function<std::string(const std::string&)> cb) {
  on_ask_user_ = std::move(cb);
}

void QueryEngine::set_sandbox_enabled(bool enabled) { settings_.sandbox_enabled = enabled; }

bool QueryEngine::resume_session(const std::string& session_id) {
  auto resolved = storage_.resolve_session_id(session_id);
  const std::string target_id = resolved.value_or(session_id);
  auto loaded = storage_.load_session(target_id);
  if (!loaded) return false;
  session_id_ = loaded->session_id;
  messages_ = std::move(loaded->messages);
  if (loaded->goal) {
    goal_.restore(*loaded->goal);
  }
  return true;
}

void QueryEngine::clear_conversation() {
  messages_.clear();
  todos_.clear();
  total_usage_ = TokenUsage{};
  session_id_ = SessionStorage::generate_session_id();
}

std::string QueryEngine::build_system_prompt() const {
  std::ostringstream oss;
  if (!settings_.system_prompt.empty()) {
    oss << settings_.system_prompt << "\n";
  } else {
    oss << "You are NeoAgent, a high-performance AI coding agent.\n"
        << "Working directory: " << working_dir_.string() << "\n"
#ifdef _WIN32
        << "Platform: Windows\n"
#else
        << "Platform: Linux\n"
#endif
        << "Sandbox: "
        << (settings_.sandbox_enabled ? sandbox::SandboxRunner::describe_capabilities() : "disabled")
        << "\n"
        << "Permission mode: " << to_string(permissions_.mode) << "\n\n"
        << "Use the available tools (FileRead, FileWrite, FileEdit, Glob, Grep, Shell, WebSearch, "
           "WebFetch, TodoWrite, EnterPlanMode, ExitPlanMode, Goal, AskUserQuestion) to inspect "
           "the codebase, implement changes accurately, and verify your work.\n";
  }

  // Load project instruction files from working directory (CLAUDE.md, AGENTS.md, CLAUDE.local.md)
  constexpr size_t kMaxInstructionBytes = 32 * 1024;
  for (const char* filename : {"CLAUDE.md", "AGENTS.md", "CLAUDE.local.md"}) {
    const auto fpath = working_dir_ / filename;
    std::ifstream ifs(fpath, std::ios::binary);
    if (!ifs) continue;
    std::ostringstream buf;
    buf << ifs.rdbuf();
    std::string content = buf.str();
    if (content.empty()) continue;
    if (content.size() > kMaxInstructionBytes) {
      content.resize(kMaxInstructionBytes);
      content += "\n... [truncated]";
    }
    oss << "\n# Project Instructions (" << filename << ")\n" << content << "\n";
  }

  if (!settings_.append_system_prompt.empty()) {
    oss << "\n" << settings_.append_system_prompt << "\n";
  }

  if (permissions_.mode == PermissionMode::Plan) {
    oss << "\n[PLAN MODE ACTIVE]\n"
        << "You are in read-only planning mode. Do NOT modify project source files or run "
           "mutating shell commands. Explore the codebase, write your implementation plan to "
        << permissions_.plan_file_path.string()
        << ", and call ExitPlanMode when ready for user approval.\n";
  }

  if (goal_.state().is_active()) {
    oss << "\n[GOAL MODE ACTIVE]\n"
        << "Objective: " << goal_.state().objective << "\n"
        << "Work autonomously until the objective is verified complete, then call Goal(action='update', status='complete').\n";
  }
  return oss.str();
}

void QueryEngine::compact_if_needed(const AgentEventCallback& on_event) {
  if (total_usage_.total() < settings_.compact_token_threshold || messages_.size() <= 8) {
    return;
  }
  // Keep the first user message and the most recent 6 messages, summarize older history
  std::ostringstream summary;
  summary << "[Compacted earlier conversation: " << (messages_.size() - 6)
          << " messages condensed to stay within context window]";
  Message boundary;
  boundary.role = Role::User;
  boundary.is_meta = true;
  boundary.timestamp_ms = now_ms();
  boundary.blocks.push_back(ContentBlock::make_text(summary.str()));

  std::vector<Message> compacted;
  compacted.push_back(std::move(boundary));
  for (size_t i = messages_.size() - 6; i < messages_.size(); ++i) {
    compacted.push_back(std::move(messages_[i]));
  }
  messages_ = std::move(compacted);
  if (on_event) {
    AgentEvent ev;
    ev.type = AgentEventType::Info;
    ev.text = "Context compacted to stay within token budget.";
    on_event(ev);
  }
}

QueryResult QueryEngine::submit_prompt(const std::string& prompt,
                                       const AgentEventCallback& on_event,
                                       std::stop_token stop_token) {
  QueryResult result;
  ensure_provider();
  if (!provider_) {
    result.reason = TerminalReason::Error;
    result.error = "No model provider configured";
    return result;
  }

  Message user_msg;
  user_msg.role = Role::User;
  user_msg.timestamp_ms = now_ms();
  user_msg.blocks.push_back(ContentBlock::make_text(prompt));
  messages_.push_back(user_msg);
  storage_.append_message(session_id_, user_msg);

  const int max_turns = settings_.max_turns > 0 ? settings_.max_turns : 50;

  while (result.turns < max_turns) {
    if (stop_token.stop_requested()) {
      result.reason = TerminalReason::Aborted;
      return result;
    }

    compact_if_needed(on_event);
    result.turns++;

    providers::ModelRequest req;
    req.model = settings_.effective_model();
    req.system_prompt = build_system_prompt();
    req.messages = messages_;
    req.tools = tools_.definitions();
    req.max_tokens = settings_.max_tokens;

    std::string assistant_text;
    std::string assistant_thinking;
    struct PendingToolCall {
      std::string id;
      std::string name;
      std::string raw_json;
    };
    std::vector<PendingToolCall> tool_calls;
    std::map<std::string, size_t> tool_index;
    TokenUsage turn_usage;
    std::string stream_error;

    const bool stream_ok = provider_->stream(
        req,
        [&](const StreamEvent& se) {
          switch (se.type) {
            case StreamEventType::TextDelta:
              assistant_text += se.text;
              if (on_event) {
                AgentEvent ev;
                ev.type = AgentEventType::TextDelta;
                ev.text = se.text;
                on_event(ev);
              }
              break;
            case StreamEventType::ThinkingDelta:
              assistant_thinking += se.text;
              if (on_event) {
                AgentEvent ev;
                ev.type = AgentEventType::ThinkingDelta;
                ev.text = se.text;
                on_event(ev);
              }
              break;
            case StreamEventType::ToolUseStart:
              tool_index[se.tool_use_id] = tool_calls.size();
              tool_calls.push_back({se.tool_use_id, se.tool_name, ""});
              break;
            case StreamEventType::ToolUseInputDelta:
              if (auto it = tool_index.find(se.tool_use_id); it != tool_index.end()) {
                tool_calls[it->second].raw_json += se.text;
              }
              break;
            case StreamEventType::ToolUseEnd:
              break;
            case StreamEventType::Usage:
              turn_usage.add(se.usage);
              break;
            case StreamEventType::Error:
              stream_error = se.text;
              if (on_event) {
                AgentEvent ev;
                ev.type = AgentEventType::Error;
                ev.text = se.text;
                ev.is_error = true;
                on_event(ev);
              }
              break;
            case StreamEventType::MessageStop:
              break;
          }
        },
        stop_token);

    total_usage_.add(turn_usage);
    result.usage.add(turn_usage);
    if (on_event && turn_usage.total() > 0) {
      AgentEvent ue;
      ue.type = AgentEventType::UsageUpdated;
      ue.usage = total_usage_;
      on_event(ue);
    }

    if (stop_token.stop_requested()) {
      result.reason = TerminalReason::Aborted;
      return result;
    }

    if (!stream_ok && !stream_error.empty()) {
      result.reason = TerminalReason::Error;
      result.error = stream_error;
      return result;
    }

    // Assemble assistant message
    Message asst;
    asst.role = Role::Assistant;
    asst.timestamp_ms = now_ms();
    if (!assistant_thinking.empty()) {
      asst.blocks.push_back(ContentBlock::make_thinking(assistant_thinking));
    }
    if (!assistant_text.empty()) {
      asst.blocks.push_back(ContentBlock::make_text(assistant_text));
      result.final_text = assistant_text;
    }

    std::vector<ContentBlock> parsed_calls;
    for (const auto& tc : tool_calls) {
      nlohmann::json input_json = nlohmann::json::object();
      if (!tc.raw_json.empty()) {
        try {
          input_json = nlohmann::json::parse(tc.raw_json);
        } catch (...) {
          input_json = {{"_raw", tc.raw_json}};
        }
      }
      auto blk = ContentBlock::make_tool_use(tc.id, tc.name, std::move(input_json));
      parsed_calls.push_back(blk);
      asst.blocks.push_back(std::move(blk));
    }

    messages_.push_back(asst);
    storage_.append_message(session_id_, asst);

    if (parsed_calls.empty()) {
      // Turn finished without tool calls — check Goal auto-continuation
      if (goal_.state().is_active()) {
        goal_.record_turn(turn_usage.total());
        storage_.append_goal_snapshot(session_id_, goal_.state());
        if (on_event) {
          AgentEvent gev;
          gev.type = AgentEventType::GoalUpdated;
          gev.text = goal_.format_status();
          on_event(gev);
        }
        if (goal_.should_auto_continue(permissions_.mode == PermissionMode::Plan,
                                       stop_token.stop_requested())) {
          Message steer;
          steer.role = Role::User;
          steer.is_meta = true;
          steer.timestamp_ms = now_ms();
          steer.blocks.push_back(ContentBlock::make_text(goal_.build_steering_prompt()));
          messages_.push_back(steer);
          storage_.append_message(session_id_, steer);
          continue;
        }
      }

      if (on_event) {
        AgentEvent done;
        done.type = AgentEventType::TurnComplete;
        done.text = result.final_text;
        done.usage = result.usage;
        on_event(done);
      }
      result.reason = TerminalReason::Completed;
      return result;
    }

    // Execute tool calls: batch consecutive concurrency-safe read-only tools in parallel
    Message tool_results_msg;
    tool_results_msg.role = Role::User;
    tool_results_msg.timestamp_ms = now_ms();

    auto run_single_tool = [&](const ContentBlock& call) -> ContentBlock {
      const PermissionMode mode_before = permissions_.mode;
      const GoalStatus goal_before = goal_.state().status;

      if (on_event) {
        AgentEvent sev;
        sev.type = AgentEventType::ToolStart;
        sev.tool_use_id = call.tool_use_id;
        sev.tool_name = call.tool_name;
        sev.tool_input = call.tool_input;
        on_event(sev);
      }

      tools::Tool* tool = tools_.find(call.tool_name);
      tools::ToolResult tr;
      if (!tool) {
        tr.is_error = true;
        tr.output = "Unknown tool: " + call.tool_name;
      } else {
        const std::string target_path = tool->extract_target_path(call.tool_input);
        auto auth = permissions_.authorize(tool->name(), tool->is_read_only(), call.tool_input,
                                           target_path);
        if (!auth.approved) {
          tr.is_error = true;
          tr.output = auth.feedback.empty() ? "Tool execution denied by user." : auth.feedback;
        } else {
          tools::ToolExecutionContext tctx;
          tctx.working_dir = working_dir_;
          tctx.session_id = session_id_;
          tctx.settings = &settings_;
          tctx.permissions = &permissions_;
          tctx.goal = &goal_;
          tctx.http = http_;
          tctx.todos = &todos_;
          tctx.on_ask_user = on_ask_user_;
          tctx.on_progress = [&](const std::string& p) {
            if (on_event) {
              AgentEvent pev;
              pev.type = AgentEventType::ToolProgress;
              pev.tool_use_id = call.tool_use_id;
              pev.tool_name = call.tool_name;
              pev.text = p;
              on_event(pev);
            }
          };
          tr = tool->execute(call.tool_input, tctx, stop_token);
        }
      }

      tr.output = truncate_output(std::move(tr.output));

      if (on_event) {
        AgentEvent eev;
        eev.type = AgentEventType::ToolEnd;
        eev.tool_use_id = call.tool_use_id;
        eev.tool_name = call.tool_name;
        eev.text = tr.output;
        eev.diff_preview = tr.diff_preview;
        eev.is_error = tr.is_error;
        on_event(eev);

        if (permissions_.mode != mode_before) {
          AgentEvent mev;
          mev.type = AgentEventType::ModeChanged;
          mev.text = to_string(permissions_.mode);
          on_event(mev);
        }
        if (goal_.state().status != goal_before) {
          storage_.append_goal_snapshot(session_id_, goal_.state());
          AgentEvent gev;
          gev.type = AgentEventType::GoalUpdated;
          gev.text = goal_.format_status();
          on_event(gev);
        }
      }

      return ContentBlock::make_tool_result(call.tool_use_id, std::move(tr.output), tr.is_error);
    };

    size_t idx = 0;
    while (idx < parsed_calls.size()) {
      tools::Tool* t = tools_.find(parsed_calls[idx].tool_name);
      if (t && t->is_concurrency_safe()) {
        // Collect consecutive concurrency-safe tools
        size_t batch_end = idx + 1;
        while (batch_end < parsed_calls.size()) {
          tools::Tool* next_t = tools_.find(parsed_calls[batch_end].tool_name);
          if (!next_t || !next_t->is_concurrency_safe()) break;
          batch_end++;
        }
        if (batch_end - idx == 1) {
          tool_results_msg.blocks.push_back(run_single_tool(parsed_calls[idx]));
        } else {
          std::vector<std::future<ContentBlock>> futs;
          for (size_t k = idx; k < batch_end; ++k) {
            futs.push_back(std::async(std::launch::async, run_single_tool, parsed_calls[k]));
          }
          for (auto& f : futs) {
            tool_results_msg.blocks.push_back(f.get());
          }
        }
        idx = batch_end;
      } else {
        tool_results_msg.blocks.push_back(run_single_tool(parsed_calls[idx]));
        idx++;
      }
    }

    messages_.push_back(tool_results_msg);
    storage_.append_message(session_id_, tool_results_msg);
  }

  result.reason = TerminalReason::MaxTurns;
  return result;
}

}  // namespace neoagent::core

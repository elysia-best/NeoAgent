#include "neoagent/acp/acp_server.hpp"

#include "internal_use_only/config.hpp"

#include <sstream>

namespace neoagent::acp {

AcpServer::AcpServer(std::filesystem::path default_cwd,
                     config::Settings base_settings,
                     std::istream& in,
                     std::ostream& out,
                     ProviderFactory provider_factory)
    : default_cwd_(std::move(default_cwd)),
      base_settings_(std::move(base_settings)),
      in_(in),
      out_(out),
      provider_factory_(std::move(provider_factory)) {}

void AcpServer::send_json(const nlohmann::json& j) {
  std::lock_guard lock(write_mutex_);
  out_ << j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) << "\n";
  out_.flush();
}

void AcpServer::send_result(const nlohmann::json& id, const nlohmann::json& result) {
  send_json({{"jsonrpc", "2.0"}, {"id", id}, {"result", result}});
}

void AcpServer::send_error(const nlohmann::json& id, int code, const std::string& message) {
  send_json({{"jsonrpc", "2.0"},
             {"id", id},
             {"error", {{"code", code}, {"message", message}}}});
}

void AcpServer::send_notification(const std::string& method, const nlohmann::json& params) {
  send_json({{"jsonrpc", "2.0"}, {"method", method}, {"params", params}});
}

int AcpServer::run() {
  std::string line;
  while (std::getline(in_, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    try {
      auto j = nlohmann::json::parse(line);
      handle_message(j);
    } catch (const std::exception& e) {
      send_error(nullptr, -32700, std::string("Parse error: ") + e.what());
    }
  }
  return 0;
}

void AcpServer::handle_message(const nlohmann::json& msg) {
  if (!msg.is_object() || !msg.contains("method")) {
    return;
  }
  const std::string method = msg.value("method", "");
  const nlohmann::json params = msg.value("params", nlohmann::json::object());
  const bool has_id = msg.contains("id");
  const nlohmann::json id = has_id ? msg["id"] : nlohmann::json(nullptr);

  try {
    nlohmann::json result;
    if (method == "initialize") {
      result = handle_initialize(params);
    } else if (method == "session/new") {
      result = handle_session_new(params);
    } else if (method == "session/load") {
      result = handle_session_load(params);
    } else if (method == "session/list") {
      result = handle_session_list(params);
    } else if (method == "session/set_mode") {
      result = handle_session_set_mode(params);
    } else if (method == "session/set_model") {
      result = handle_session_set_model(params);
    } else if (method == "session/prompt") {
      result = handle_session_prompt(params);
    } else if (method == "session/cancel") {
      handle_session_cancel(params);
      if (has_id) send_result(id, nlohmann::json::object());
      return;
    } else {
      if (has_id) send_error(id, -32601, "Method not found: " + method);
      return;
    }
    if (has_id) send_result(id, result);
  } catch (const std::exception& e) {
    if (has_id) send_error(id, -32603, e.what());
  }
}

nlohmann::json AcpServer::handle_initialize(const nlohmann::json& params) {
  const int client_proto = params.value("protocolVersion", 1);
  return {
      {"protocolVersion", std::min(client_proto, 1)},
      {"agentInfo",
       {{"name", std::string(config::kProjectName)},
        {"version", std::string(config::kProjectVersion)}}},
      {"agentCapabilities",
       {{"loadSession", true},
        {"promptCapabilities", {{"embeddedContext", true}, {"image", false}, {"audio", false}}}}},
  };
}

nlohmann::json AcpServer::handle_session_new(const nlohmann::json& params) {
  std::filesystem::path cwd = default_cwd_;
  if (params.contains("cwd") && params["cwd"].is_string() && !params["cwd"].get<std::string>().empty()) {
    cwd = params["cwd"].get<std::string>();
  }

  config::Settings s = base_settings_;
  std::unique_ptr<providers::ModelProvider> custom_prov;
  if (provider_factory_) {
    custom_prov = provider_factory_(s);
  }

  auto engine = std::make_unique<core::QueryEngine>(cwd, s, nullptr, std::move(custom_prov));
  const std::string sid = engine->session_id();
  engine->set_permission_callback([this, sid](const core::PermissionRequest& req) {
    return request_client_permission(sid, req);
  });

  nlohmann::json resp = {
      {"sessionId", sid},
      {"modes",
       {{"currentModeId", core::to_string(engine->permissions().mode)},
        {"availableModes",
         nlohmann::json::array({{{"id", "default"}, {"name", "Default"}},
                                {{"id", "acceptEdits"}, {"name", "Accept Edits"}},
                                {{"id", "plan"}, {"name", "Plan Mode"}},
                                {{"id", "bypassPermissions"}, {"name", "Bypass Permissions"}}})}}},
      {"models",
       {{"currentModelId", engine->settings().effective_model()}}},
  };
  sessions_[sid] = std::move(engine);
  return resp;
}

nlohmann::json AcpServer::handle_session_load(const nlohmann::json& params) {
  const std::string sid = params.value("sessionId", "");
  if (sid.empty()) throw std::runtime_error("Missing sessionId");

  std::filesystem::path cwd = default_cwd_;
  if (params.contains("cwd") && params["cwd"].is_string() && !params["cwd"].get<std::string>().empty()) {
    cwd = params["cwd"].get<std::string>();
  }

  config::Settings s = base_settings_;
  std::unique_ptr<providers::ModelProvider> custom_prov;
  if (provider_factory_) custom_prov = provider_factory_(s);

  auto engine = std::make_unique<core::QueryEngine>(cwd, s, nullptr, std::move(custom_prov));
  if (!engine->resume_session(sid)) {
    throw std::runtime_error("Session not found: " + sid);
  }
  engine->set_permission_callback([this, sid](const core::PermissionRequest& req) {
    return request_client_permission(sid, req);
  });
  sessions_[sid] = std::move(engine);
  return {{"sessionId", sid}};
}

nlohmann::json AcpServer::handle_session_list(const nlohmann::json& params) {
  std::filesystem::path cwd = default_cwd_;
  if (params.contains("cwd") && params["cwd"].is_string() && !params["cwd"].get<std::string>().empty()) {
    cwd = params["cwd"].get<std::string>();
  }
  core::SessionStorage storage(cwd);
  nlohmann::json arr = nlohmann::json::array();
  for (const auto& id : storage.list_sessions()) {
    arr.push_back({{"sessionId", id}, {"cwd", cwd.string()}});
  }
  return {{"sessions", arr}};
}

nlohmann::json AcpServer::handle_session_set_mode(const nlohmann::json& params) {
  const std::string sid = params.value("sessionId", "");
  const std::string mode_id = params.value("modeId", "default");
  auto it = sessions_.find(sid);
  if (it == sessions_.end()) throw std::runtime_error("Unknown sessionId: " + sid);
  it->second->set_permission_mode(core::permission_mode_from_string(mode_id));
  send_notification("session/update",
                    {{"sessionId", sid},
                     {"update",
                      {{"sessionUpdate", "current_mode_update"},
                       {"currentModeId", core::to_string(it->second->permissions().mode)}}}});
  return nlohmann::json::object();
}

nlohmann::json AcpServer::handle_session_set_model(const nlohmann::json& params) {
  const std::string sid = params.value("sessionId", "");
  const std::string model_id = params.value("modelId", "");
  auto it = sessions_.find(sid);
  if (it == sessions_.end()) throw std::runtime_error("Unknown sessionId: " + sid);
  const auto colon = model_id.find(':');
  if (colon != std::string::npos) {
    it->second->set_provider(model_id.substr(0, colon));
    it->second->set_model(model_id.substr(colon + 1));
  } else {
    it->second->set_model(model_id);
  }
  return nlohmann::json::object();
}

nlohmann::json AcpServer::handle_session_prompt(const nlohmann::json& params) {
  const std::string sid = params.value("sessionId", "");
  auto it = sessions_.find(sid);
  if (it == sessions_.end()) throw std::runtime_error("Unknown sessionId: " + sid);

  std::string prompt_text;
  if (params.contains("prompt") && params["prompt"].is_array()) {
    for (const auto& blk : params["prompt"]) {
      if (blk.is_object() && blk.value("type", "") == "text") {
        if (!prompt_text.empty()) prompt_text.push_back('\n');
        prompt_text += blk.value("text", "");
      }
    }
  } else if (params.contains("prompt") && params["prompt"].is_string()) {
    prompt_text = params["prompt"].get<std::string>();
  }

  std::stop_source ss;
  active_cancels_[sid] = ss;

  auto res = it->second->submit_prompt(
      prompt_text,
      [&](const core::AgentEvent& ev) {
        switch (ev.type) {
          case core::AgentEventType::TextDelta:
            send_notification(
                "session/update",
                {{"sessionId", sid},
                 {"update",
                  {{"sessionUpdate", "agent_message_chunk"},
                   {"content", {{"type", "text"}, {"text", ev.text}}}}}});
            break;
          case core::AgentEventType::ThinkingDelta:
            send_notification(
                "session/update",
                {{"sessionId", sid},
                 {"update",
                  {{"sessionUpdate", "agent_thought_chunk"},
                   {"content", {{"type", "text"}, {"text", ev.text}}}}}});
            break;
          case core::AgentEventType::ToolStart:
            send_notification(
                "session/update",
                {{"sessionId", sid},
                 {"update",
                  {{"sessionUpdate", "tool_call"},
                   {"toolCallId", ev.tool_use_id},
                   {"title", ev.tool_name},
                   {"status", "in_progress"},
                   {"rawInput", ev.tool_input}}}});
            break;
          case core::AgentEventType::ToolEnd:
            send_notification(
                "session/update",
                {{"sessionId", sid},
                 {"update",
                  {{"sessionUpdate", "tool_call_update"},
                   {"toolCallId", ev.tool_use_id},
                   {"status", ev.is_error ? "failed" : "completed"},
                   {"content",
                    nlohmann::json::array(
                        {{{"type", "content"},
                          {"content", {{"type", "text"}, {"text", ev.text}}}}})}}}});
            break;
          case core::AgentEventType::ModeChanged:
            send_notification("session/update",
                              {{"sessionId", sid},
                               {"update",
                                {{"sessionUpdate", "current_mode_update"},
                                 {"currentModeId", ev.text}}}});
            break;
          default:
            break;
        }
      },
      ss.get_token());

  active_cancels_.erase(sid);

  std::string stop_reason = "end_turn";
  if (res.reason == core::TerminalReason::Aborted) stop_reason = "cancelled";
  else if (res.reason == core::TerminalReason::MaxTurns) stop_reason = "max_turn_requests";
  return {{"stopReason", stop_reason}};
}

void AcpServer::handle_session_cancel(const nlohmann::json& params) {
  const std::string sid = params.value("sessionId", "");
  if (auto it = active_cancels_.find(sid); it != active_cancels_.end()) {
    it->second.request_stop();
  }
}

core::PermissionResponse AcpServer::request_client_permission(const std::string& session_id,
                                                              const core::PermissionRequest& req) {
  const int64_t req_id = next_rpc_id_.fetch_add(1);
  nlohmann::json options = nlohmann::json::array({
      {{"optionId", "allow_once"}, {"name", "Allow once"}, {"kind", "allow_once"}},
      {{"optionId", "allow_always"}, {"name", "Allow for session"}, {"kind", "allow_always"}},
      {{"optionId", "reject_once"}, {"name", "Reject"}, {"kind", "reject_once"}},
  });

  send_json({{"jsonrpc", "2.0"},
             {"id", req_id},
             {"method", "session/request_permission"},
             {"params",
              {{"sessionId", session_id},
               {"toolCall",
                {{"title", req.summary},
                 {"rawInput", req.input}}},
               {"options", options}}}});

  // Read lines until we receive the matching response id
  std::string line;
  while (std::getline(in_, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    try {
      auto j = nlohmann::json::parse(line);
      if (j.contains("id") && j["id"] == req_id && j.contains("result")) {
        const auto& outcome = j["result"].value("outcome", nlohmann::json::object());
        const std::string opt_id = outcome.value("optionId", "reject_once");
        core::PermissionResponse resp;
        if (opt_id == "allow_once") {
          resp.approved = true;
        } else if (opt_id == "allow_always") {
          resp.approved = true;
          resp.remember_for_session = true;
        } else {
          resp.approved = false;
          resp.feedback = "Rejected by ACP client";
        }
        return resp;
      }
    } catch (...) {
    }
  }
  return {.approved = false, .feedback = "ACP client disconnected during permission prompt"};
}

}  // namespace neoagent::acp

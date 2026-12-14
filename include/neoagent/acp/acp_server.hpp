#pragma once

#include "neoagent/config/settings.hpp"
#include "neoagent/core/query_engine.hpp"
#include "neoagent/providers/provider.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <filesystem>
#include <functional>
#include <istream>
#include <map>
#include <memory>
#include <mutex>
#include <ostream>
#include <stop_token>
#include <string>

namespace neoagent::acp {

using ProviderFactory =
    std::function<std::unique_ptr<providers::ModelProvider>(const config::Settings&)>;

class AcpServer {
 public:
  AcpServer(std::filesystem::path default_cwd,
            config::Settings base_settings,
            std::istream& in,
            std::ostream& out,
            ProviderFactory provider_factory = nullptr);

  // Runs the ndjson JSON-RPC 2.0 loop until EOF on input stream.
  int run();

  // Processes a single JSON-RPC message (exposed for unit tests).
  void handle_message(const nlohmann::json& msg);

 private:
  void send_json(const nlohmann::json& j);
  void send_result(const nlohmann::json& id, const nlohmann::json& result);
  void send_error(const nlohmann::json& id, int code, const std::string& message);
  void send_notification(const std::string& method, const nlohmann::json& params);

  nlohmann::json handle_initialize(const nlohmann::json& params);
  nlohmann::json handle_session_new(const nlohmann::json& params);
  nlohmann::json handle_session_load(const nlohmann::json& params);
  nlohmann::json handle_session_list(const nlohmann::json& params);
  nlohmann::json handle_session_set_mode(const nlohmann::json& params);
  nlohmann::json handle_session_set_model(const nlohmann::json& params);
  nlohmann::json handle_session_prompt(const nlohmann::json& params);
  void handle_session_cancel(const nlohmann::json& params);

  core::PermissionResponse request_client_permission(const std::string& session_id,
                                                     const core::PermissionRequest& req);

  std::filesystem::path default_cwd_;
  config::Settings base_settings_;
  std::istream& in_;
  std::ostream& out_;
  ProviderFactory provider_factory_;

  std::mutex write_mutex_;
  std::atomic<int64_t> next_rpc_id_{1000};
  std::map<std::string, std::unique_ptr<core::QueryEngine>> sessions_;
  std::map<std::string, std::stop_source> active_cancels_;
};

}  // namespace neoagent::acp

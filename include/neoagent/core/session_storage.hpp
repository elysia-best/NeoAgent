#pragma once

#include "neoagent/core/goal.hpp"
#include "neoagent/core/message.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace neoagent::core {

struct LoadedSession {
  std::string session_id;
  std::vector<Message> messages;
  std::optional<GoalState> goal;
};

struct SessionSummary {
  std::string session_id;
  std::string preview;        // First non-meta user prompt snippet
  std::string updated_at;     // Formatted timestamp
  std::string goal_objective; // Active or last goal objective if present
  size_t message_count = 0;
  bool selected = false;      // UI selection state

  bool operator==(const SessionSummary& other) const = default;
};

class SessionStorage {
 public:
  explicit SessionStorage(std::filesystem::path working_dir);

  std::filesystem::path session_path(const std::string& session_id) const;
  bool append_message(const std::string& session_id, const Message& msg) const;
  bool append_goal_snapshot(const std::string& session_id, const GoalState& goal) const;

  std::optional<LoadedSession> load_session(const std::string& session_id) const;
  std::vector<std::string> list_sessions() const;
  std::vector<SessionSummary> list_session_summaries(size_t limit = 20) const;
  std::optional<std::string> latest_session_id() const;
  std::optional<std::string> resolve_session_id(const std::string& id_or_prefix) const;

  static std::string generate_session_id();
  static std::string sanitize_path(const std::filesystem::path& p);

 private:
  std::filesystem::path project_dir_;
};

}  // namespace neoagent::core

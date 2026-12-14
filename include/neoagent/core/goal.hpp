#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>

namespace neoagent::core {

enum class GoalStatus {
  Inactive,
  Active,
  Paused,
  Complete,
  Blocked,
  MaxTurns,
  BudgetLimited
};

std::string to_string(GoalStatus status);
GoalStatus goal_status_from_string(const std::string& s);

struct GoalState {
  static constexpr int kDefaultMaxTurns = 150;
  static constexpr int kBlockedConsecutiveThreshold = 3;

  std::string objective;
  GoalStatus status = GoalStatus::Inactive;
  int turns_executed = 0;
  int max_turns = kDefaultMaxTurns;
  int64_t token_budget = 0;  // 0 = unlimited
  int64_t tokens_used = 0;
  int blocked_attempts = 0;
  std::string last_reason;

  [[nodiscard]] bool is_active() const noexcept { return status == GoalStatus::Active; }

  nlohmann::json to_json() const;
  static GoalState from_json(const nlohmann::json& j);
};

class GoalManager {
 public:
  void set_objective(std::string objective, int max_turns = GoalState::kDefaultMaxTurns,
                     int64_t token_budget = 0);
  void pause();
  void resume();
  void clear();
  void mark_complete(std::string reason = {});
  // Returns true if consecutive blocked threshold (3) was reached and goal transitioned to Blocked.
  bool record_blocked(std::string reason);
  void reset_blocked_counter();

  // Records a turn and token usage; updates status if limits hit.
  void record_turn(int64_t turn_tokens);

  [[nodiscard]] bool should_auto_continue(bool in_plan_mode, bool was_aborted) const noexcept;
  [[nodiscard]] std::string build_steering_prompt() const;
  [[nodiscard]] std::string format_status() const;

  const GoalState& state() const noexcept { return state_; }
  void restore(GoalState s) { state_ = std::move(s); }

 private:
  GoalState state_;
};

}  // namespace neoagent::core

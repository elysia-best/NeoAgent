#include "neoagent/core/goal.hpp"

#include <sstream>

namespace neoagent::core {

std::string to_string(GoalStatus status) {
  switch (status) {
    case GoalStatus::Inactive: return "inactive";
    case GoalStatus::Active: return "active";
    case GoalStatus::Paused: return "paused";
    case GoalStatus::Complete: return "complete";
    case GoalStatus::Blocked: return "blocked";
    case GoalStatus::MaxTurns: return "max_turns";
    case GoalStatus::BudgetLimited: return "budget_limited";
  }
  return "inactive";
}

GoalStatus goal_status_from_string(const std::string& s) {
  if (s == "active") return GoalStatus::Active;
  if (s == "paused") return GoalStatus::Paused;
  if (s == "complete") return GoalStatus::Complete;
  if (s == "blocked") return GoalStatus::Blocked;
  if (s == "max_turns") return GoalStatus::MaxTurns;
  if (s == "budget_limited") return GoalStatus::BudgetLimited;
  return GoalStatus::Inactive;
}

nlohmann::json GoalState::to_json() const {
  return {{"objective", objective},
          {"status", to_string(status)},
          {"turns_executed", turns_executed},
          {"max_turns", max_turns},
          {"token_budget", token_budget},
          {"tokens_used", tokens_used},
          {"blocked_attempts", blocked_attempts},
          {"last_reason", last_reason}};
}

GoalState GoalState::from_json(const nlohmann::json& j) {
  GoalState s;
  s.objective = j.value("objective", "");
  s.status = goal_status_from_string(j.value("status", "inactive"));
  s.turns_executed = j.value("turns_executed", 0);
  s.max_turns = j.value("max_turns", kDefaultMaxTurns);
  s.token_budget = j.value("token_budget", int64_t{0});
  s.tokens_used = j.value("tokens_used", int64_t{0});
  s.blocked_attempts = j.value("blocked_attempts", 0);
  s.last_reason = j.value("last_reason", "");
  return s;
}

void GoalManager::set_objective(std::string objective, int max_turns, int64_t token_budget) {
  state_.objective = std::move(objective);
  state_.status = GoalStatus::Active;
  state_.turns_executed = 0;
  state_.max_turns = max_turns > 0 ? max_turns : GoalState::kDefaultMaxTurns;
  state_.token_budget = token_budget;
  state_.tokens_used = 0;
  state_.blocked_attempts = 0;
  state_.last_reason.clear();
}

void GoalManager::pause() {
  if (state_.status == GoalStatus::Active) {
    state_.status = GoalStatus::Paused;
  }
}

void GoalManager::resume() {
  if (!state_.objective.empty() &&
      (state_.status == GoalStatus::Paused || state_.status == GoalStatus::Blocked)) {
    state_.status = GoalStatus::Active;
    state_.blocked_attempts = 0;
  }
}

void GoalManager::clear() { state_ = GoalState{}; }

void GoalManager::mark_complete(std::string reason) {
  state_.status = GoalStatus::Complete;
  state_.last_reason = std::move(reason);
  state_.blocked_attempts = 0;
}

bool GoalManager::record_blocked(std::string reason) {
  state_.blocked_attempts++;
  state_.last_reason = std::move(reason);
  if (state_.blocked_attempts >= GoalState::kBlockedConsecutiveThreshold) {
    state_.status = GoalStatus::Blocked;
    return true;
  }
  return false;
}

void GoalManager::reset_blocked_counter() { state_.blocked_attempts = 0; }

void GoalManager::record_turn(int64_t turn_tokens) {
  if (state_.status != GoalStatus::Active) return;
  state_.turns_executed++;
  state_.tokens_used += turn_tokens;
  if (state_.token_budget > 0 && state_.tokens_used >= state_.token_budget) {
    state_.status = GoalStatus::BudgetLimited;
    state_.last_reason = "Token budget reached";
  } else if (state_.turns_executed >= state_.max_turns) {
    state_.status = GoalStatus::MaxTurns;
    state_.last_reason = "Maximum goal turns reached";
  }
}

bool GoalManager::should_auto_continue(bool in_plan_mode, bool was_aborted) const noexcept {
  if (was_aborted || in_plan_mode) return false;
  if (state_.status != GoalStatus::Active) return false;
  if (state_.objective.empty()) return false;
  if (state_.turns_executed >= state_.max_turns) return false;
  if (state_.token_budget > 0 && state_.tokens_used >= state_.token_budget) return false;
  return true;
}

std::string GoalManager::build_steering_prompt() const {
  std::ostringstream oss;
  oss << "<goal-steering>\n"
      << "Active Goal Objective: " << state_.objective << "\n"
      << "Progress: turn " << state_.turns_executed << "/" << state_.max_turns;
  if (state_.token_budget > 0) {
    oss << ", tokens " << state_.tokens_used << "/" << state_.token_budget;
  }
  oss << "\n\n"
      << "Continue working autonomously toward the objective.\n"
      << "- Completion Audit: Verify every requirement of the objective with concrete evidence "
         "(tests/builds/file checks). Only when fully verified, call the Goal tool with "
         "action='update', status='complete'.\n"
      << "- Blocked Audit: If you encounter an unresolvable blocker (missing credentials, external "
         "access, etc.), call the Goal tool with action='update', status='blocked' and explain why "
         "(3 consecutive blocked reports will pause the goal and escalate to the user).\n"
      << "</goal-steering>";
  return oss.str();
}

std::string GoalManager::format_status() const {
  if (state_.status == GoalStatus::Inactive || state_.objective.empty()) {
    return "No active goal. Use `/goal <objective>` to start a goal-oriented session.";
  }
  std::ostringstream oss;
  oss << "Goal [" << to_string(state_.status) << "]: " << state_.objective
      << " (turns: " << state_.turns_executed << "/" << state_.max_turns
      << ", tokens: " << state_.tokens_used;
  if (state_.token_budget > 0) {
    oss << "/" << state_.token_budget;
  }
  oss << ")";
  if (!state_.last_reason.empty()) {
    oss << " - " << state_.last_reason;
  }
  return oss.str();
}

}  // namespace neoagent::core

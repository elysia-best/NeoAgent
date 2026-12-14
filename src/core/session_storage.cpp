#include "neoagent/core/session_storage.hpp"

#include "neoagent/config/settings.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <random>
#include <sstream>

namespace neoagent::core {

namespace {

std::string format_timestamp_ms(int64_t ms) {
  if (ms <= 0) return "unknown";
  const std::time_t tt = static_cast<std::time_t>(ms / 1000);
  std::tm tm_buf{};
#ifdef _WIN32
  localtime_s(&tm_buf, &tt);
#else
  localtime_r(&tt, &tm_buf);
#endif
  std::ostringstream oss;
  oss << std::put_time(&tm_buf, "%Y-%m-%d %H:%M");
  return oss.str();
}

std::string single_line_preview(std::string s, size_t max_len = 64) {
  for (char& c : s) {
    if (c == '\r' || c == '\n' || c == '\t') c = ' ';
  }
  while (!s.empty() && s.front() == ' ') s.erase(s.begin());
  if (s.size() > max_len) {
    s.resize(max_len);
    s += "...";
  }
  return s;
}

}  // namespace

std::string SessionStorage::sanitize_path(const std::filesystem::path& p) {
  std::string s = p.string();
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
        c == '_') {
      out.push_back(c);
    } else {
      out.push_back('_');
    }
  }
  if (out.size() > 80) {
    out = out.substr(out.size() - 80);
  }
  return out.empty() ? "default" : out;
}

std::string SessionStorage::generate_session_id() {
  std::random_device rd;
  std::mt19937_64 gen(rd());
  std::uniform_int_distribution<uint64_t> dist;
  std::ostringstream oss;
  oss << std::hex << std::setfill('0') << std::setw(16) << dist(gen) << std::setw(8)
      << (dist(gen) & 0xffffffffULL);
  return oss.str();
}

SessionStorage::SessionStorage(std::filesystem::path working_dir) {
  project_dir_ = config::get_neoagent_dir() / "projects" / sanitize_path(working_dir);
  std::error_code ec;
  std::filesystem::create_directories(project_dir_, ec);
}

std::filesystem::path SessionStorage::session_path(const std::string& session_id) const {
  return project_dir_ / (session_id + ".jsonl");
}

bool SessionStorage::append_message(const std::string& session_id, const Message& msg) const {
  std::ofstream ofs(session_path(session_id), std::ios::app);
  if (!ofs) return false;
  nlohmann::json line = {{"type", "message"}, {"message", msg.to_json()}};
  ofs << line.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) << "\n";
  return ofs.good();
}

bool SessionStorage::append_goal_snapshot(const std::string& session_id,
                                          const GoalState& goal) const {
  std::ofstream ofs(session_path(session_id), std::ios::app);
  if (!ofs) return false;
  nlohmann::json line = {{"type", "goal"}, {"goal", goal.to_json()}};
  ofs << line.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) << "\n";
  return ofs.good();
}

std::optional<LoadedSession> SessionStorage::load_session(const std::string& session_id) const {
  const auto path = session_path(session_id);
  std::ifstream ifs(path);
  if (!ifs) return std::nullopt;

  LoadedSession session;
  session.session_id = session_id;
  std::string line;
  while (std::getline(ifs, line)) {
    if (line.empty()) continue;
    try {
      auto j = nlohmann::json::parse(line);
      const std::string type = j.value("type", "");
      if (type == "message" && j.contains("message")) {
        session.messages.push_back(Message::from_json(j["message"]));
      } else if (type == "goal" && j.contains("goal")) {
        session.goal = GoalState::from_json(j["goal"]);
      }
    } catch (...) {
    }
  }
  return session;
}

std::vector<std::string> SessionStorage::list_sessions() const {
  std::vector<std::pair<std::filesystem::file_time_type, std::string>> entries;
  std::error_code ec;
  if (!std::filesystem::exists(project_dir_, ec)) return {};
  for (const auto& entry : std::filesystem::directory_iterator(project_dir_, ec)) {
    if (entry.is_regular_file() && entry.path().extension() == ".jsonl") {
      entries.emplace_back(entry.last_write_time(ec), entry.path().stem().string());
    }
  }
  std::sort(entries.begin(), entries.end(),
            [](const auto& a, const auto& b) { return a.first > b.first; });
  std::vector<std::string> ids;
  ids.reserve(entries.size());
  for (auto& [_, id] : entries) ids.push_back(std::move(id));
  return ids;
}

std::vector<SessionSummary> SessionStorage::list_session_summaries(size_t limit) const {
  std::vector<SessionSummary> out;
  auto ids = list_sessions();
  for (const auto& id : ids) {
    if (out.size() >= limit) break;
    auto loaded = load_session(id);
    if (!loaded || loaded->messages.empty()) continue;

    SessionSummary sum;
    sum.session_id = id;
    sum.message_count = loaded->messages.size();
    int64_t last_ts = 0;
    for (const auto& m : loaded->messages) {
      if (m.timestamp_ms > last_ts) last_ts = m.timestamp_ms;
      if (sum.preview.empty() && m.role == Role::User && !m.is_meta) {
        const auto txt = m.plain_text();
        if (!txt.empty()) sum.preview = single_line_preview(txt);
      }
    }
    if (sum.preview.empty()) sum.preview = "(no prompt preview)";
    sum.updated_at = format_timestamp_ms(last_ts);
    if (loaded->goal && !loaded->goal->objective.empty()) {
      sum.goal_objective = single_line_preview(loaded->goal->objective, 40);
    }
    out.push_back(std::move(sum));
  }
  return out;
}

std::optional<std::string> SessionStorage::latest_session_id() const {
  auto summaries = list_session_summaries(1);
  if (!summaries.empty()) return summaries[0].session_id;
  auto ids = list_sessions();
  if (!ids.empty()) return ids[0];
  return std::nullopt;
}

std::optional<std::string> SessionStorage::resolve_session_id(
    const std::string& id_or_prefix) const {
  if (id_or_prefix.empty()) return std::nullopt;
  if (id_or_prefix == "latest" || id_or_prefix == "last") {
    return latest_session_id();
  }
  auto ids = list_sessions();
  for (const auto& id : ids) {
    if (id == id_or_prefix) return id;
  }
  for (const auto& id : ids) {
    if (id.starts_with(id_or_prefix)) return id;
  }
  return std::nullopt;
}

}  // namespace neoagent::core

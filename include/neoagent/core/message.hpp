#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace neoagent::core {

// Validates UTF-8 and replaces any invalid byte sequences with U+FFFD so
// nlohmann::json::dump() can never throw type_error.316 on binary/GBK tool output.
inline std::string sanitize_utf8(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  size_t i = 0;
  const size_t n = input.size();
  while (i < n) {
    const unsigned char c = static_cast<unsigned char>(input[i]);
    if (c < 0x80) {
      out.push_back(static_cast<char>(c));
      ++i;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < n &&
               (static_cast<unsigned char>(input[i + 1]) & 0xC0) == 0x80 &&
               c >= 0xC2) {
      out.append(input.substr(i, 2));
      i += 2;
    } else if ((c & 0xF0) == 0xE0 && i + 2 < n &&
               (static_cast<unsigned char>(input[i + 1]) & 0xC0) == 0x80 &&
               (static_cast<unsigned char>(input[i + 2]) & 0xC0) == 0x80) {
      out.append(input.substr(i, 3));
      i += 3;
    } else if ((c & 0xF8) == 0xF0 && i + 3 < n && c <= 0xF4 &&
               (static_cast<unsigned char>(input[i + 1]) & 0xC0) == 0x80 &&
               (static_cast<unsigned char>(input[i + 2]) & 0xC0) == 0x80 &&
               (static_cast<unsigned char>(input[i + 3]) & 0xC0) == 0x80) {
      out.append(input.substr(i, 4));
      i += 4;
    } else {
      out.append("\xEF\xBF\xBD");  // U+FFFD replacement character
      ++i;
    }
  }
  return out;
}

enum class Role { User, Assistant, System };

inline std::string to_string(Role r) {
  switch (r) {
    case Role::User: return "user";
    case Role::Assistant: return "assistant";
    case Role::System: return "system";
  }
  return "user";
}

inline Role role_from_string(const std::string& s) {
  if (s == "assistant") return Role::Assistant;
  if (s == "system") return Role::System;
  return Role::User;
}

enum class BlockType { Text, Thinking, ToolUse, ToolResult };

struct ContentBlock {
  BlockType type = BlockType::Text;
  std::string text;             // Text / Thinking / ToolResult content
  std::string tool_use_id;      // ToolUse & ToolResult
  std::string tool_name;        // ToolUse
  nlohmann::json tool_input;    // ToolUse input JSON
  bool is_error = false;        // ToolResult

  static ContentBlock make_text(std::string t) {
    ContentBlock b;
    b.type = BlockType::Text;
    b.text = std::move(t);
    return b;
  }

  static ContentBlock make_thinking(std::string t) {
    ContentBlock b;
    b.type = BlockType::Thinking;
    b.text = std::move(t);
    return b;
  }

  static ContentBlock make_tool_use(std::string id, std::string name, nlohmann::json input) {
    ContentBlock b;
    b.type = BlockType::ToolUse;
    b.tool_use_id = std::move(id);
    b.tool_name = std::move(name);
    b.tool_input = std::move(input);
    return b;
  }

  static ContentBlock make_tool_result(std::string id, std::string content, bool error = false) {
    ContentBlock b;
    b.type = BlockType::ToolResult;
    b.tool_use_id = std::move(id);
    b.text = std::move(content);
    b.is_error = error;
    return b;
  }

  nlohmann::json to_json() const {
    switch (type) {
      case BlockType::Text:
        return {{"type", "text"}, {"text", text}};
      case BlockType::Thinking:
        return {{"type", "thinking"}, {"thinking", text}};
      case BlockType::ToolUse:
        return {{"type", "tool_use"}, {"id", tool_use_id}, {"name", tool_name}, {"input", tool_input}};
      case BlockType::ToolResult:
        return {{"type", "tool_result"},
                {"tool_use_id", tool_use_id},
                {"content", text},
                {"is_error", is_error}};
    }
    return {{"type", "text"}, {"text", text}};
  }

  static ContentBlock from_json(const nlohmann::json& j) {
    const std::string t = j.value("type", "text");
    if (t == "thinking") {
      return make_thinking(j.value("thinking", ""));
    }
    if (t == "tool_use") {
      return make_tool_use(j.value("id", ""), j.value("name", ""),
                           j.value("input", nlohmann::json::object()));
    }
    if (t == "tool_result") {
      return make_tool_result(j.value("tool_use_id", ""), j.value("content", ""),
                              j.value("is_error", false));
    }
    return make_text(j.value("text", ""));
  }
};

struct Message {
  Role role = Role::User;
  std::vector<ContentBlock> blocks;
  std::string uuid;
  int64_t timestamp_ms = 0;
  bool is_meta = false;

  std::string plain_text() const {
    std::string out;
    for (const auto& b : blocks) {
      if (b.type == BlockType::Text) {
        if (!out.empty()) out.push_back('\n');
        out += b.text;
      }
    }
    return out;
  }

  nlohmann::json to_json() const {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& b : blocks) arr.push_back(b.to_json());
    return {{"role", to_string(role)},
            {"content", arr},
            {"uuid", uuid},
            {"timestamp_ms", timestamp_ms},
            {"is_meta", is_meta}};
  }

  static Message from_json(const nlohmann::json& j) {
    Message m;
    m.role = role_from_string(j.value("role", "user"));
    m.uuid = j.value("uuid", "");
    m.timestamp_ms = j.value("timestamp_ms", int64_t{0});
    m.is_meta = j.value("is_meta", false);
    if (j.contains("content") && j["content"].is_array()) {
      for (const auto& item : j["content"]) {
        m.blocks.push_back(ContentBlock::from_json(item));
      }
    } else if (j.contains("content") && j["content"].is_string()) {
      m.blocks.push_back(ContentBlock::make_text(j["content"].get<std::string>()));
    }
    return m;
  }
};

struct TokenUsage {
  int64_t input_tokens = 0;       // Total prompt tokens (including cached)
  int64_t output_tokens = 0;
  int64_t cache_read_tokens = 0;  // Prompt tokens served from cache
  int64_t cache_write_tokens = 0;

  int64_t total() const noexcept { return input_tokens + output_tokens; }

  double cache_hit_percent() const noexcept {
    if (input_tokens <= 0 || cache_read_tokens <= 0) return 0.0;
    const double pct = (static_cast<double>(cache_read_tokens) * 100.0) /
                       static_cast<double>(input_tokens);
    return pct > 100.0 ? 100.0 : pct;
  }

  void add(const TokenUsage& other) noexcept {
    input_tokens += other.input_tokens;
    output_tokens += other.output_tokens;
    cache_read_tokens += other.cache_read_tokens;
    cache_write_tokens += other.cache_write_tokens;
  }
};

enum class StreamEventType {
  TextDelta,
  ThinkingDelta,
  ToolUseStart,
  ToolUseInputDelta,
  ToolUseEnd,
  Usage,
  MessageStop,
  Error
};

struct StreamEvent {
  StreamEventType type = StreamEventType::TextDelta;
  std::string text;
  std::string tool_use_id;
  std::string tool_name;
  std::string stop_reason;
  TokenUsage usage;
};

}  // namespace neoagent::core

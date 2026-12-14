#include "neoagent/net/sse_parser.hpp"

namespace neoagent::net {

void SseParser::feed(std::string_view chunk, const Callback& on_event) {
  for (char c : chunk) {
    if (c == '\n') {
      if (!line_buffer_.empty() && line_buffer_.back() == '\r') {
        line_buffer_.pop_back();
      }
      process_line(line_buffer_, on_event);
      line_buffer_.clear();
    } else {
      line_buffer_.push_back(c);
    }
  }
}

void SseParser::flush(const Callback& on_event) {
  if (!line_buffer_.empty()) {
    if (line_buffer_.back() == '\r') {
      line_buffer_.pop_back();
    }
    process_line(line_buffer_, on_event);
    line_buffer_.clear();
  }
  dispatch(on_event);
}

void SseParser::reset() {
  line_buffer_.clear();
  current_event_.clear();
  current_data_.clear();
  current_id_.clear();
  has_data_ = false;
}

void SseParser::process_line(std::string_view line, const Callback& on_event) {
  if (line.empty()) {
    dispatch(on_event);
    return;
  }
  if (line.front() == ':') {
    return;  // SSE comment
  }
  std::string_view field = line;
  std::string_view value;
  const auto colon = line.find(':');
  if (colon != std::string_view::npos) {
    field = line.substr(0, colon);
    value = line.substr(colon + 1);
    if (!value.empty() && value.front() == ' ') {
      value.remove_prefix(1);
    }
  }

  if (field == "event") {
    current_event_ = std::string(value);
  } else if (field == "data") {
    if (has_data_) {
      current_data_.push_back('\n');
    }
    current_data_.append(value);
    has_data_ = true;
  } else if (field == "id") {
    current_id_ = std::string(value);
  }
}

void SseParser::dispatch(const Callback& on_event) {
  if (!has_data_ && current_event_.empty()) {
    return;
  }
  SseEvent ev;
  ev.event = std::move(current_event_);
  ev.data = std::move(current_data_);
  ev.id = std::move(current_id_);
  current_event_.clear();
  current_data_.clear();
  has_data_ = false;
  if (on_event) {
    on_event(ev);
  }
}

}  // namespace neoagent::net

#pragma once

#include <functional>
#include <string>
#include <string_view>

namespace neoagent::net {

struct SseEvent {
  std::string event;
  std::string data;
  std::string id;
};

class SseParser {
 public:
  using Callback = std::function<void(const SseEvent&)>;

  void feed(std::string_view chunk, const Callback& on_event);
  void flush(const Callback& on_event);
  void reset();

 private:
  void process_line(std::string_view line, const Callback& on_event);
  void dispatch(const Callback& on_event);

  std::string line_buffer_;
  std::string current_event_;
  std::string current_data_;
  std::string current_id_;
  bool has_data_ = false;
};

}  // namespace neoagent::net

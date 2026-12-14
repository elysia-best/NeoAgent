#pragma once

#include "neoagent/config/settings.hpp"
#include "neoagent/core/session_storage.hpp"

#include <string>
#include <vector>

namespace neoagent::tui {

struct CompletionItem {
  std::string display;
  std::string insert_text;
  std::string description;
  bool needs_more_args = false;
  bool selected = false;

  bool operator==(const CompletionItem& other) const = default;
};

class SlashCompleter {
 public:
  static std::vector<CompletionItem> complete(const std::string& input,
                                              const config::Settings& settings,
                                              size_t max_items = 7,
                                              const core::SessionStorage* storage = nullptr);
};

}  // namespace neoagent::tui

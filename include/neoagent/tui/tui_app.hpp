#pragma once

#include "neoagent/core/query_engine.hpp"

#include <memory>

namespace neoagent::tui {

int run_tui(std::shared_ptr<core::QueryEngine> engine, bool open_resume_picker = false);

}  // namespace neoagent::tui

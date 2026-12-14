#pragma once

#include "neoagent/core/permissions.hpp"

#include <filesystem>
#include <string>

namespace neoagent::core {

struct PlanExitResult {
  bool approved = false;
  std::string plan_content;
  PermissionMode restored_mode = PermissionMode::Default;
  std::string feedback;
};

class PlanModeController {
 public:
  static std::filesystem::path enter(PermissionContext& perm_ctx,
                                     const std::filesystem::path& plans_dir,
                                     const std::string& session_id);

  static PlanExitResult exit(PermissionContext& perm_ctx);
};

}  // namespace neoagent::core

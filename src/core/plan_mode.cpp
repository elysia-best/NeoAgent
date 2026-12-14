#include "neoagent/core/plan_mode.hpp"

#include <fstream>
#include <sstream>

namespace neoagent::core {

std::filesystem::path PlanModeController::enter(PermissionContext& perm_ctx,
                                                const std::filesystem::path& plans_dir,
                                                const std::string& session_id) {
  if (perm_ctx.mode != PermissionMode::Plan) {
    perm_ctx.pre_plan_mode = perm_ctx.mode;
  }
  perm_ctx.mode = PermissionMode::Plan;

  std::error_code ec;
  std::filesystem::create_directories(plans_dir, ec);
  if (perm_ctx.plan_file_path.empty()) {
    perm_ctx.plan_file_path = plans_dir / ("plan-" + session_id + ".md");
  }
  if (!std::filesystem::exists(perm_ctx.plan_file_path, ec)) {
    std::ofstream ofs(perm_ctx.plan_file_path);
    ofs << "# Implementation Plan\n\n";
  }
  return perm_ctx.plan_file_path;
}

PlanExitResult PlanModeController::exit(PermissionContext& perm_ctx) {
  PlanExitResult res;
  if (perm_ctx.mode != PermissionMode::Plan) {
    res.approved = true;
    res.restored_mode = perm_ctx.mode;
    return res;
  }

  if (!perm_ctx.plan_file_path.empty()) {
    std::ifstream ifs(perm_ctx.plan_file_path);
    if (ifs) {
      std::ostringstream oss;
      oss << ifs.rdbuf();
      res.plan_content = oss.str();
    }
  }

  PermissionResponse resp;
  if (perm_ctx.on_ask) {
    PermissionRequest req;
    req.tool_name = "ExitPlanMode";
    req.summary = "Approve implementation plan and exit Plan Mode";
    req.is_plan_exit = true;
    req.plan_content = res.plan_content;
    req.input = {{"planFile", perm_ctx.plan_file_path.string()}};
    resp = perm_ctx.on_ask(req);
  } else {
    resp.approved = true;
    resp.next_mode = perm_ctx.pre_plan_mode;
  }

  res.approved = resp.approved;
  res.feedback = resp.feedback;
  if (resp.approved) {
    const PermissionMode target =
        (resp.next_mode == PermissionMode::Plan) ? perm_ctx.pre_plan_mode : resp.next_mode;
    perm_ctx.mode = target;
    res.restored_mode = target;
  } else {
    res.restored_mode = PermissionMode::Plan;
  }
  return res;
}

}  // namespace neoagent::core

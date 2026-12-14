#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <stop_token>
#include <string>
#include <vector>

namespace neoagent::sandbox {

struct SandboxPolicy {
  bool enabled = true;
  std::string working_dir;
  std::vector<std::string> readable_paths;
  std::vector<std::string> writable_paths;
  bool allow_network = false;
  uint64_t max_memory_bytes = 1024ULL * 1024ULL * 1024ULL;  // 1 GiB
  uint32_t max_processes = 64;
  uint32_t timeout_ms = 60000;
  uint32_t cpu_rate_percent = 80;
  bool use_appcontainer = false;  // Windows optional strict AppContainer mode
};

struct SandboxResult {
  int exit_code = -1;
  std::string stdout_text;
  std::string stderr_text;
  bool timed_out = false;
  bool cancelled = false;
  bool sandbox_applied = false;
  std::string sandbox_note;
  std::string error;
};

using OutputCallback = std::function<void(std::string_view chunk, bool is_stderr)>;

class SandboxRunner {
 public:
  static SandboxResult run_shell(const std::string& command,
                                 const SandboxPolicy& policy,
                                 const std::map<std::string, std::string>& extra_env = {},
                                 const OutputCallback& on_output = nullptr,
                                 std::stop_token stop_token = {});

  static SandboxResult run_process(const std::string& executable,
                                   const std::vector<std::string>& args,
                                   const SandboxPolicy& policy,
                                   const std::map<std::string, std::string>& extra_env = {},
                                   const OutputCallback& on_output = nullptr,
                                   std::stop_token stop_token = {});

  static std::string describe_capabilities();
};

}  // namespace neoagent::sandbox

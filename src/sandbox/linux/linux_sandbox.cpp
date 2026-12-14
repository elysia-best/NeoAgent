#include "neoagent/sandbox/sandbox.hpp"

#include "bpf_helper.h"
#include "landlock.hpp"
#include "sanitizer.hpp"

#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <vector>

namespace neoagent::sandbox {

namespace {

bool apply_seccomp_filter(bool allow_network) {
  std::vector<struct sock_filter> filter;
  auto emit = [&](struct sock_filter instr) { filter.push_back(instr); };

  // Load syscall number
  emit(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)));

  // Block dangerous administrative / escape syscalls with EPERM
  const int blocked_syscalls[] = {
#ifdef __NR_ptrace
      __NR_ptrace,
#endif
#ifdef __NR_mount
      __NR_mount,
#endif
#ifdef __NR_umount2
      __NR_umount2,
#endif
#ifdef __NR_reboot
      __NR_reboot,
#endif
#ifdef __NR_kexec_load
      __NR_kexec_load,
#endif
#ifdef __NR_init_module
      __NR_init_module,
#endif
#ifdef __NR_finit_module
      __NR_finit_module,
#endif
#ifdef __NR_delete_module
      __NR_delete_module,
#endif
#ifdef __NR_swapon
      __NR_swapon,
#endif
#ifdef __NR_swapoff
      __NR_swapoff,
#endif
#ifdef __NR_settimeofday
      __NR_settimeofday,
#endif
#ifdef __NR_acct
      __NR_acct,
#endif
#ifdef __NR_bpf
      __NR_bpf,
#endif
#ifdef __NR_keyctl
      __NR_keyctl,
#endif
  };

  for (int nr : blocked_syscalls) {
    emit(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, static_cast<__u32>(nr), 0, 1));
    emit(ERRNO(EPERM));
  }

  // If network is disallowed, block AF_INET / AF_INET6 socket() calls
  if (!allow_network) {
#ifdef __NR_socket
    emit(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_socket, 0, 5));
    emit(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, LO_ARG(0)));
    emit(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AF_INET, 1, 0));
    emit(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AF_INET6, 0, 1));
    emit(ERRNO(EACCES));
    emit(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)));
#endif
  }

  emit(ALLOW);

  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
    return false;
  }

  struct sock_fprog prog{};
  prog.len = static_cast<unsigned short>(filter.size());
  prog.filter = filter.data();
  return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) == 0;
}

void apply_rlimits(const SandboxPolicy& policy) {
  if (policy.max_memory_bytes > 0) {
    struct rlimit rl{};
    rl.rlim_cur = static_cast<rlim_t>(policy.max_memory_bytes);
    rl.rlim_max = static_cast<rlim_t>(policy.max_memory_bytes);
    setrlimit(RLIMIT_AS, &rl);
  }
  if (policy.max_processes > 0) {
    struct rlimit rl{};
    rl.rlim_cur = static_cast<rlim_t>(policy.max_processes);
    rl.rlim_max = static_cast<rlim_t>(policy.max_processes);
    setrlimit(RLIMIT_NPROC, &rl);
  }
}

void set_nonblocking(int fd) {
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags >= 0) {
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  }
}

}  // namespace

SandboxResult SandboxRunner::run_shell(const std::string& command,
                                       const SandboxPolicy& policy,
                                       const std::map<std::string, std::string>& extra_env,
                                       const OutputCallback& on_output,
                                       std::stop_token stop_token) {
  return run_process("/bin/sh", {"-c", command}, policy, extra_env, on_output, stop_token);
}

SandboxResult SandboxRunner::run_process(const std::string& executable,
                                         const std::vector<std::string>& args,
                                         const SandboxPolicy& policy,
                                         const std::map<std::string, std::string>& extra_env,
                                         const OutputCallback& on_output,
                                         std::stop_token stop_token) {
  SandboxResult result;

  int stdout_pipe[2] = {-1, -1};
  int stderr_pipe[2] = {-1, -1};
  int status_pipe[2] = {-1, -1};
  if (pipe(stdout_pipe) != 0 || pipe(stderr_pipe) != 0 || pipe(status_pipe) != 0) {
    result.error = std::string("pipe failed: ") + std::strerror(errno);
    return result;
  }
  fcntl(status_pipe[1], F_SETFD, FD_CLOEXEC);

  const pid_t pid = fork();
  if (pid < 0) {
    result.error = std::string("fork failed: ") + std::strerror(errno);
    close(stdout_pipe[0]); close(stdout_pipe[1]);
    close(stderr_pipe[0]); close(stderr_pipe[1]);
    close(status_pipe[0]); close(status_pipe[1]);
    return result;
  }

  if (pid == 0) {
    // Child process
    dup2(stdout_pipe[1], STDOUT_FILENO);
    dup2(stderr_pipe[1], STDERR_FILENO);

    int devnull = open("/dev/null", O_RDONLY);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      if (devnull > 2) close(devnull);
    }

    const int keep_fds[] = {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO, status_pipe[1]};
    linux_impl::sanitizer::close_all_fds_except(keep_fds);
    linux_impl::sanitizer::sanitize_current_process();

    if (!policy.working_dir.empty()) {
      (void)chdir(policy.working_dir.c_str());
    }

    for (const auto& [k, v] : extra_env) {
      setenv(k.c_str(), v.c_str(), 1);
    }

    uint8_t sb_flags = 0;
    if (policy.enabled) {
      apply_rlimits(policy);

      std::vector<linux_impl::LandlockPathRule> rules;
      // Standard read-only system locations needed to execute binaries
      for (const char* sys_ro : {"/usr", "/bin", "/sbin", "/lib", "/lib64", "/etc", "/proc", "/dev"}) {
        rules.push_back({sys_ro, false, true});
      }
      rules.push_back({"/dev/null", true, false});
      rules.push_back({"/tmp", true, true});
      if (!policy.working_dir.empty()) {
        rules.push_back({policy.working_dir, true, true});
      }
      for (const auto& p : policy.readable_paths) {
        rules.push_back({p, false, true});
      }
      for (const auto& p : policy.writable_paths) {
        rules.push_back({p, true, true});
      }

      if (linux_impl::enforce_landlock(rules, !policy.allow_network)) {
        sb_flags |= 0x01;
      }
      if (apply_seccomp_filter(policy.allow_network)) {
        sb_flags |= 0x02;
      }
    }

    (void)write(status_pipe[1], &sb_flags, 1);

    std::vector<char*> argv;
    argv.reserve(args.size() + 2);
    argv.push_back(const_cast<char*>(executable.c_str()));
    for (const auto& a : args) {
      argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);

    execvp(executable.c_str(), argv.data());
    _exit(127);
  }

  // Parent process
  close(stdout_pipe[1]);
  close(stderr_pipe[1]);
  close(status_pipe[1]);

  uint8_t sb_flags = 0;
  if (read(status_pipe[0], &sb_flags, 1) == 1) {
    result.sandbox_applied = (sb_flags != 0);
    if (sb_flags == 0x03) result.sandbox_note = "landlock+seccomp";
    else if (sb_flags == 0x01) result.sandbox_note = "landlock";
    else if (sb_flags == 0x02) result.sandbox_note = "seccomp";
    else if (policy.enabled) result.sandbox_note = "rlimit-only";
  }
  close(status_pipe[0]);

  set_nonblocking(stdout_pipe[0]);
  set_nonblocking(stderr_pipe[0]);

  const auto start_time = std::chrono::steady_clock::now();
  bool out_open = true;
  bool err_open = true;
  std::array<char, 4096> buf{};

  while (out_open || err_open) {
    if (stop_token.stop_requested()) {
      result.cancelled = true;
      kill(-pid, SIGKILL);
      kill(pid, SIGKILL);
      break;
    }
    if (policy.timeout_ms > 0) {
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - start_time);
      if (elapsed.count() >= policy.timeout_ms) {
        result.timed_out = true;
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        break;
      }
    }

    struct pollfd fds[2]{};
    nfds_t nfds = 0;
    if (out_open) {
      fds[nfds].fd = stdout_pipe[0];
      fds[nfds].events = POLLIN;
      ++nfds;
    }
    if (err_open) {
      fds[nfds].fd = stderr_pipe[0];
      fds[nfds].events = POLLIN;
      ++nfds;
    }

    const int pr = poll(fds, nfds, 50);
    if (pr > 0) {
      for (nfds_t i = 0; i < nfds; ++i) {
        const bool is_err = (fds[i].fd == stderr_pipe[0]);
        if (fds[i].revents & (POLLIN | POLLHUP)) {
          const ssize_t n = read(fds[i].fd, buf.data(), buf.size());
          if (n > 0) {
            std::string_view sv(buf.data(), static_cast<size_t>(n));
            if (is_err) result.stderr_text.append(sv);
            else result.stdout_text.append(sv);
            if (on_output) on_output(sv, is_err);
          } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
            if (is_err) err_open = false;
            else out_open = false;
          }
        }
      }
    }
  }

  close(stdout_pipe[0]);
  close(stderr_pipe[0]);

  int status = 0;
  waitpid(pid, &status, 0);
  if (WIFEXITED(status)) {
    result.exit_code = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    result.exit_code = 128 + WTERMSIG(status);
  }
  return result;
}

std::string SandboxRunner::describe_capabilities() {
  const int abi = linux_impl::get_landlock_abi_version();
  if (abi >= 1) {
    return "Linux sandbox (sandboxed-api adapted): Landlock ABI v" + std::to_string(abi) +
           " + Seccomp-BPF + Sanitizer + RLimits";
  }
  return "Linux sandbox (sandboxed-api adapted): Seccomp-BPF + Sanitizer + RLimits (Landlock unavailable)";
}

}  // namespace neoagent::sandbox

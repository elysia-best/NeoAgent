#include "neoagent/sandbox/sandbox.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>

#include <array>
#include <chrono>
#include <string>
#include <vector>

namespace neoagent::sandbox {

namespace {

std::wstring utf8_to_wide(const std::string& s) {
  if (s.empty()) return {};
  const int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>(len), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
  return out;
}

std::string wide_to_utf8(const std::wstring& w) {
  if (w.empty()) return {};
  const int len =
      WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  if (len <= 0) return {};
  std::string out(static_cast<size_t>(len), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
  return out;
}

// If console output is not valid UTF-8 (e.g. GBK/CP936 from cmd.exe), convert from CP_ACP to UTF-8.
std::string ensure_utf8_console_output(const std::string& raw) {
  if (raw.empty()) return raw;
  const int utf8_check =
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
  if (utf8_check > 0) return raw;

  const int wlen = MultiByteToWideChar(CP_ACP, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
  if (wlen <= 0) return raw;
  std::wstring wide(static_cast<size_t>(wlen), L'\0');
  MultiByteToWideChar(CP_ACP, 0, raw.data(), static_cast<int>(raw.size()), wide.data(), wlen);
  return wide_to_utf8(wide);
}

std::wstring quote_arg(const std::wstring& arg) {
  if (arg.empty()) return L"\"\"";
  if (arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
  std::wstring out = L"\"";
  for (wchar_t c : arg) {
    if (c == L'"') out += L"\\\"";
    else out.push_back(c);
  }
  out += L"\"";
  return out;
}

HANDLE create_sandbox_job(const SandboxPolicy& policy) {
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (!job) return nullptr;

  JOBOBJECT_EXTENDED_LIMIT_INFORMATION ext{};
  ext.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (policy.max_memory_bytes > 0) {
    ext.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_JOB_MEMORY;
    ext.JobMemoryLimit = static_cast<SIZE_T>(policy.max_memory_bytes);
  }
  if (policy.max_processes > 0) {
    ext.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    ext.BasicLimitInformation.ActiveProcessLimit = policy.max_processes;
  }
  SetInformationJobObject(job, JobObjectExtendedLimitInformation, &ext, sizeof(ext));

  JOBOBJECT_BASIC_UI_RESTRICTIONS ui{};
  ui.UIRestrictionsClass = JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS |
                           JOB_OBJECT_UILIMIT_EXITWINDOWS | JOB_OBJECT_UILIMIT_GLOBALATOMS |
                           JOB_OBJECT_UILIMIT_READCLIPBOARD | JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS |
                           JOB_OBJECT_UILIMIT_WRITECLIPBOARD;
  SetInformationJobObject(job, JobObjectBasicUIRestrictions, &ui, sizeof(ui));

  if (policy.cpu_rate_percent > 0 && policy.cpu_rate_percent < 100) {
    JOBOBJECT_CPU_RATE_CONTROL_INFORMATION cpu{};
    cpu.ControlFlags = JOB_OBJECT_CPU_RATE_CONTROL_ENABLE | JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP;
    cpu.CpuRate = policy.cpu_rate_percent * 100;
    SetInformationJobObject(job, JobObjectCpuRateControlInformation, &cpu, sizeof(cpu));
  }

  return job;
}

bool grant_low_integrity_label(const std::wstring& dir_path) {
  if (dir_path.empty()) return false;
  PSECURITY_DESCRIPTOR sd = nullptr;
  // Mandatory Label: Object Inherit + Container Inherit, No-Write-Up, Low Integrity
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
          L"S:(ML;OICI;NW;;;LW)", SDDL_REVISION_1, &sd, nullptr)) {
    return false;
  }
  BOOL sacl_present = FALSE;
  BOOL sacl_defaulted = FALSE;
  PACL sacl = nullptr;
  bool ok = false;
  if (GetSecurityDescriptorSacl(sd, &sacl_present, &sacl, &sacl_defaulted) && sacl_present) {
    std::wstring mutable_path = dir_path;
    const DWORD rc = SetNamedSecurityInfoW(mutable_path.data(), SE_FILE_OBJECT,
                                           LABEL_SECURITY_INFORMATION, nullptr, nullptr, nullptr,
                                           sacl);
    ok = (rc == ERROR_SUCCESS);
  }
  LocalFree(sd);
  return ok;
}

HANDLE create_restricted_token(bool low_integrity) {
  HANDLE process_token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(),
                        TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_QUERY |
                            TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_PRIVILEGES,
                        &process_token)) {
    return nullptr;
  }

  HANDLE restricted = nullptr;
  const BOOL ok = CreateRestrictedToken(process_token, DISABLE_MAX_PRIVILEGE, 0, nullptr, 0,
                                        nullptr, 0, nullptr, &restricted);
  CloseHandle(process_token);
  if (!ok || !restricted) return nullptr;

  if (low_integrity) {
    PSID low_sid = nullptr;
    if (ConvertStringSidToSidW(L"S-1-16-4096", &low_sid)) {
      TOKEN_MANDATORY_LABEL tml{};
      tml.Label.Attributes = SE_GROUP_INTEGRITY;
      tml.Label.Sid = low_sid;
      SetTokenInformation(restricted, TokenIntegrityLevel, &tml,
                          sizeof(TOKEN_MANDATORY_LABEL) + GetLengthSid(low_sid));
      LocalFree(low_sid);
    }
  }
  return restricted;
}

void drain_pipe(HANDLE pipe, std::string& accum, bool is_stderr, const OutputCallback& on_output) {
  DWORD avail = 0;
  std::array<char, 4096> buf{};
  while (PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
    DWORD to_read = (avail < buf.size()) ? avail : static_cast<DWORD>(buf.size());
    DWORD got = 0;
    if (!ReadFile(pipe, buf.data(), to_read, &got, nullptr) || got == 0) break;
    std::string_view sv(buf.data(), got);
    accum.append(sv);
    if (on_output) on_output(sv, is_stderr);
  }
}

}  // namespace

SandboxResult SandboxRunner::run_shell(const std::string& command,
                                       const SandboxPolicy& policy,
                                       const std::map<std::string, std::string>& extra_env,
                                       const OutputCallback& on_output,
                                       std::stop_token stop_token) {
  return run_process("cmd.exe", {"/C", command}, policy, extra_env, on_output, stop_token);
}

SandboxResult SandboxRunner::run_process(const std::string& executable,
                                         const std::vector<std::string>& args,
                                         const SandboxPolicy& policy,
                                         const std::map<std::string, std::string>& /*extra_env*/,
                                         const OutputCallback& on_output,
                                         std::stop_token stop_token) {
  SandboxResult result;

  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE out_read = nullptr, out_write = nullptr;
  HANDLE err_read = nullptr, err_write = nullptr;
  if (!CreatePipe(&out_read, &out_write, &sa, 0) || !CreatePipe(&err_read, &err_write, &sa, 0)) {
    result.error = "CreatePipe failed";
    if (out_read) CloseHandle(out_read);
    if (out_write) CloseHandle(out_write);
    if (err_read) CloseHandle(err_read);
    if (err_write) CloseHandle(err_write);
    return result;
  }
  SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(err_read, HANDLE_FLAG_INHERIT, 0);

  std::wstring cmdline = quote_arg(utf8_to_wide(executable));
  for (const auto& a : args) {
    cmdline += L" ";
    // For cmd.exe /C <command>, pass command verbatim without re-escaping quotes
    if (executable == "cmd.exe" && args.size() == 2 && args[0] == "/C" && &a == &args[1]) {
      cmdline += utf8_to_wide(a);
    } else {
      cmdline += quote_arg(utf8_to_wide(a));
    }
  }
  std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
  cmd_buf.push_back(L'\0');

  std::wstring cwd_w = utf8_to_wide(policy.working_dir);
  const wchar_t* cwd_ptr = cwd_w.empty() ? nullptr : cwd_w.c_str();

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = out_write;
  si.hStdError = err_write;

  PROCESS_INFORMATION pi{};
  const DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW;
  BOOL created = FALSE;
  HANDLE restricted_token = nullptr;
  bool used_restricted_token = false;
  bool low_integrity_applied = false;

  if (policy.enabled) {
    // Allow Low-Integrity child processes to write ONLY inside working_dir (and explicit writable_paths)
    if (!cwd_w.empty()) {
      low_integrity_applied = grant_low_integrity_label(cwd_w);
    }
    for (const auto& wp : policy.writable_paths) {
      grant_low_integrity_label(utf8_to_wide(wp));
    }
    restricted_token = create_restricted_token(low_integrity_applied);
    if (restricted_token) {
      created = CreateProcessAsUserW(restricted_token, nullptr, cmd_buf.data(), nullptr, nullptr,
                                     TRUE, flags, nullptr, cwd_ptr, &si, &pi);
      if (created) {
        used_restricted_token = true;
      }
    }
  }

  if (!created) {
    created = CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, TRUE, flags, nullptr,
                             cwd_ptr, &si, &pi);
  }

  if (restricted_token) CloseHandle(restricted_token);
  CloseHandle(out_write);
  CloseHandle(err_write);

  if (!created) {
    result.error = "CreateProcess failed (error " + std::to_string(GetLastError()) + ")";
    CloseHandle(out_read);
    CloseHandle(err_read);
    return result;
  }

  HANDLE job = nullptr;
  if (policy.enabled) {
    job = create_sandbox_job(policy);
    if (job && AssignProcessToJobObject(job, pi.hProcess)) {
      result.sandbox_applied = true;
      if (used_restricted_token && low_integrity_applied) {
        result.sandbox_note = "win32-job+low-integrity-cwd";
      } else if (used_restricted_token) {
        result.sandbox_note = "win32-job+restricted-token";
      } else {
        result.sandbox_note = "win32-job";
      }
    }
  }

  ResumeThread(pi.hThread);

  const auto start_time = std::chrono::steady_clock::now();
  while (true) {
    drain_pipe(out_read, result.stdout_text, false, on_output);
    drain_pipe(err_read, result.stderr_text, true, on_output);

    if (stop_token.stop_requested()) {
      result.cancelled = true;
      if (job) TerminateJobObject(job, 1);
      else TerminateProcess(pi.hProcess, 1);
      break;
    }

    if (policy.timeout_ms > 0) {
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - start_time);
      if (elapsed.count() >= policy.timeout_ms) {
        result.timed_out = true;
        if (job) TerminateJobObject(job, 1);
        else TerminateProcess(pi.hProcess, 1);
        break;
      }
    }

    if (WaitForSingleObject(pi.hProcess, 25) == WAIT_OBJECT_0) {
      break;
    }
  }

  drain_pipe(out_read, result.stdout_text, false, on_output);
  drain_pipe(err_read, result.stderr_text, true, on_output);
  result.stdout_text = ensure_utf8_console_output(result.stdout_text);
  result.stderr_text = ensure_utf8_console_output(result.stderr_text);

  DWORD exit_code = 0;
  if (GetExitCodeProcess(pi.hProcess, &exit_code)) {
    result.exit_code = static_cast<int>(exit_code);
  }

  if (job) CloseHandle(job);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  CloseHandle(out_read);
  CloseHandle(err_read);
  return result;
}

std::string SandboxRunner::describe_capabilities() {
  return "Windows user-mode sandbox: Job Objects (memory/CPU/process/UI limits) + Restricted Low-Integrity Token";
}

}  // namespace neoagent::sandbox

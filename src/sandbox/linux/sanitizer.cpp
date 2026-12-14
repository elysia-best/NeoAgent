// Source: https://github.com/google/sandboxed-api
// Original file: sandboxed_api/sandbox2/sanitizer.cc
// License: Apache-2.0 (see THIRD_PARTY_LICENSES/sandboxed-api-LICENSE)
// Modifications: Adapted for NeoAgent C++23 standalone static build (replaced Abseil with C++23 std
// and added fallback when close_range syscall is unavailable on older kernels).
//
// Copyright 2019 Google LLC
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     https://www.apache.org/licenses/LICENSE-2.0

#include "sanitizer.hpp"

#include <dirent.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstring>
#include <vector>

#ifndef __NR_close_range
#define __NR_close_range 436
#endif

namespace neoagent::sandbox::linux_impl::sanitizer {

namespace {

bool try_close_range(unsigned int start, unsigned int end) {
  return syscall(__NR_close_range, start, end, 0) == 0;
}

void fallback_close_fds(const std::vector<int>& sorted_exceptions) {
  DIR* dir = opendir("/proc/self/fd");
  if (!dir) {
    const long max_fd = sysconf(_SC_OPEN_MAX);
    const int limit = (max_fd > 0 && max_fd < 65536) ? static_cast<int>(max_fd) : 4096;
    for (int fd = 0; fd < limit; ++fd) {
      if (!std::binary_search(sorted_exceptions.begin(), sorted_exceptions.end(), fd)) {
        close(fd);
      }
    }
    return;
  }
  const int dir_fd = dirfd(dir);
  struct dirent* ent = nullptr;
  while ((ent = readdir(dir)) != nullptr) {
    int fd = -1;
    const auto len = std::strlen(ent->d_name);
    auto [ptr, ec] = std::from_chars(ent->d_name, ent->d_name + len, fd);
    if (ec == std::errc{} && ptr == ent->d_name + len && fd >= 0 && fd != dir_fd) {
      if (!std::binary_search(sorted_exceptions.begin(), sorted_exceptions.end(), fd)) {
        close(fd);
      }
    }
  }
  closedir(dir);
}

}  // namespace

void close_all_fds_except(std::span<const int> fd_exceptions) {
  std::vector<int> sorted(fd_exceptions.begin(), fd_exceptions.end());
  std::sort(sorted.begin(), sorted.end());
  sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());

  if (sorted.empty()) {
    if (!try_close_range(0, ~0U)) {
      fallback_close_fds(sorted);
    }
    return;
  }

  unsigned int last_fd = 0;
  for (int fd : sorted) {
    if (fd < 0) continue;
    if (last_fd < static_cast<unsigned int>(fd)) {
      if (!try_close_range(last_fd, static_cast<unsigned int>(fd) - 1)) {
        fallback_close_fds(sorted);
        return;
      }
    }
    last_fd = static_cast<unsigned int>(fd) + 1;
  }
  if (!try_close_range(last_fd, ~0U)) {
    fallback_close_fds(sorted);
  }
}

bool sanitize_current_process() {
  setsid();
  return prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) == 0;
}

}  // namespace neoagent::sandbox::linux_impl::sanitizer

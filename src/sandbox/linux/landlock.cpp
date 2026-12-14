// Source: https://github.com/google/sandboxed-api
// Original file: sandboxed_api/sandbox2/landlock.cc
// License: Apache-2.0 (see THIRD_PARTY_LICENSES/sandboxed-api-LICENSE)
// Modifications: Adapted for NeoAgent C++23 standalone static build (replaced MountTree protobuf,
// sapi::fileops::FDCloser, and SAPI_RAW_LOG with standard POSIX/C++23 primitives; supports ABI v1+).
//
// Copyright 2026 Google LLC
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     https://www.apache.org/licenses/LICENSE-2.0

#include "landlock.hpp"

#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstring>

#ifndef LANDLOCK_CREATE_RULESET_VERSION
#define LANDLOCK_CREATE_RULESET_VERSION (1U << 0)
#endif

#ifndef LANDLOCK_RULE_PATH_BENEATH
#define LANDLOCK_RULE_PATH_BENEATH 1
#endif

#ifndef LANDLOCK_ACCESS_FS_EXECUTE
#define LANDLOCK_ACCESS_FS_EXECUTE (1ULL << 0)
#define LANDLOCK_ACCESS_FS_WRITE_FILE (1ULL << 1)
#define LANDLOCK_ACCESS_FS_READ_FILE (1ULL << 2)
#define LANDLOCK_ACCESS_FS_READ_DIR (1ULL << 3)
#define LANDLOCK_ACCESS_FS_REMOVE_DIR (1ULL << 4)
#define LANDLOCK_ACCESS_FS_REMOVE_FILE (1ULL << 5)
#define LANDLOCK_ACCESS_FS_MAKE_CHAR (1ULL << 6)
#define LANDLOCK_ACCESS_FS_MAKE_DIR (1ULL << 7)
#define LANDLOCK_ACCESS_FS_MAKE_REG (1ULL << 8)
#define LANDLOCK_ACCESS_FS_MAKE_SOCK (1ULL << 9)
#define LANDLOCK_ACCESS_FS_MAKE_FIFO (1ULL << 10)
#define LANDLOCK_ACCESS_FS_MAKE_BLOCK (1ULL << 11)
#define LANDLOCK_ACCESS_FS_MAKE_SYM (1ULL << 12)
#endif

#ifndef LANDLOCK_ACCESS_FS_REFER
#define LANDLOCK_ACCESS_FS_REFER (1ULL << 13)
#endif

#ifndef LANDLOCK_ACCESS_FS_TRUNCATE
#define LANDLOCK_ACCESS_FS_TRUNCATE (1ULL << 14)
#endif

#ifndef LANDLOCK_ACCESS_FS_IOCTL_DEV
#define LANDLOCK_ACCESS_FS_IOCTL_DEV (1ULL << 15)
#endif

#ifndef LANDLOCK_ACCESS_NET_BIND_TCP
#define LANDLOCK_ACCESS_NET_BIND_TCP (1ULL << 0)
#define LANDLOCK_ACCESS_NET_CONNECT_TCP (1ULL << 1)
#endif

#ifndef __NR_landlock_create_ruleset
#define __NR_landlock_create_ruleset 444
#endif
#ifndef __NR_landlock_add_rule
#define __NR_landlock_add_rule 445
#endif
#ifndef __NR_landlock_restrict_self
#define __NR_landlock_restrict_self 446
#endif

namespace neoagent::sandbox::linux_impl {

namespace {

struct LandlockRulesetAttrV4 {
  uint64_t handled_access_fs;
  uint64_t handled_access_net;
};

struct LandlockPathBeneathAttr {
  uint64_t allowed_access;
  int32_t parent_fd;
};

struct ScopedFd {
  int fd = -1;
  explicit ScopedFd(int f) : fd(f) {}
  ~ScopedFd() {
    if (fd >= 0) close(fd);
  }
  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;
};

}  // namespace

int get_landlock_abi_version() {
  return static_cast<int>(syscall(__NR_landlock_create_ruleset, nullptr, 0,
                                  LANDLOCK_CREATE_RULESET_VERSION));
}

bool is_landlock_supported() { return get_landlock_abi_version() >= 1; }

bool enforce_landlock(const std::vector<LandlockPathRule>& rules,
                      bool restrict_networking,
                      std::string* error_out) {
  const int abi = get_landlock_abi_version();
  if (abi < 1) {
    if (error_out) *error_out = "Landlock not supported by kernel";
    return false;
  }

  uint64_t handled_fs =
      LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_WRITE_FILE |
      LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR |
      LANDLOCK_ACCESS_FS_REMOVE_DIR | LANDLOCK_ACCESS_FS_REMOVE_FILE |
      LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_DIR |
      LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_MAKE_SOCK |
      LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_BLOCK |
      LANDLOCK_ACCESS_FS_MAKE_SYM;
  if (abi >= 2) handled_fs |= LANDLOCK_ACCESS_FS_REFER;
  if (abi >= 3) handled_fs |= LANDLOCK_ACCESS_FS_TRUNCATE;
  if (abi >= 5) handled_fs |= LANDLOCK_ACCESS_FS_IOCTL_DEV;

  LandlockRulesetAttrV4 attr{};
  attr.handled_access_fs = handled_fs;
  size_t attr_size = sizeof(uint64_t);
  if (abi >= 4 && restrict_networking) {
    attr.handled_access_net =
        LANDLOCK_ACCESS_NET_BIND_TCP | LANDLOCK_ACCESS_NET_CONNECT_TCP;
    attr_size = sizeof(LandlockRulesetAttrV4);
  }

  ScopedFd ruleset_fd(static_cast<int>(
      syscall(__NR_landlock_create_ruleset, &attr, attr_size, 0)));
  if (ruleset_fd.fd < 0) {
    if (error_out) {
      *error_out = std::string("landlock_create_ruleset failed: ") + std::strerror(errno);
    }
    return false;
  }

  for (const auto& rule : rules) {
    ScopedFd fd(open(rule.path.c_str(), O_PATH | O_CLOEXEC));
    if (fd.fd < 0) {
      continue;  // Ignore missing paths
    }
    struct stat st{};
    const bool is_dir = (fstat(fd.fd, &st) == 0 && S_ISDIR(st.st_mode));

    uint64_t allowed = LANDLOCK_ACCESS_FS_READ_FILE;
    if (rule.allow_execute) {
      allowed |= LANDLOCK_ACCESS_FS_EXECUTE;
    }
    if (rule.writable) {
      allowed |= LANDLOCK_ACCESS_FS_WRITE_FILE;
      if (abi >= 3) allowed |= LANDLOCK_ACCESS_FS_TRUNCATE;
      if (abi >= 5) allowed |= LANDLOCK_ACCESS_FS_IOCTL_DEV;
    }
    if (is_dir) {
      allowed |= LANDLOCK_ACCESS_FS_READ_DIR;
      if (rule.writable) {
        allowed |= LANDLOCK_ACCESS_FS_REMOVE_DIR | LANDLOCK_ACCESS_FS_REMOVE_FILE |
                   LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_DIR |
                   LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_MAKE_SOCK |
                   LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_BLOCK |
                   LANDLOCK_ACCESS_FS_MAKE_SYM;
        if (abi >= 2) allowed |= LANDLOCK_ACCESS_FS_REFER;
      }
    }
    allowed &= handled_fs;

    LandlockPathBeneathAttr pb{};
    pb.allowed_access = allowed;
    pb.parent_fd = fd.fd;
    syscall(__NR_landlock_add_rule, ruleset_fd.fd, LANDLOCK_RULE_PATH_BENEATH, &pb, 0);
  }

  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
    if (error_out) *error_out = "prctl(PR_SET_NO_NEW_PRIVS) failed";
    return false;
  }

  if (syscall(__NR_landlock_restrict_self, ruleset_fd.fd, 0) != 0) {
    if (error_out) {
      *error_out = std::string("landlock_restrict_self failed: ") + std::strerror(errno);
    }
    return false;
  }

  return true;
}

}  // namespace neoagent::sandbox::linux_impl

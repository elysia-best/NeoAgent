// Source: https://github.com/google/sandboxed-api
// Original file: sandboxed_api/sandbox2/landlock.h
// License: Apache-2.0 (see THIRD_PARTY_LICENSES/sandboxed-api-LICENSE)
// Modifications: Adapted for NeoAgent C++23 standalone static build (replaced MountTree protobuf with PathRule).
//
// Copyright 2026 Google LLC
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     https://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include <string>
#include <vector>

namespace neoagent::sandbox::linux_impl {

struct LandlockPathRule {
  std::string path;
  bool writable = false;
  bool allow_execute = true;
};

int get_landlock_abi_version();
bool is_landlock_supported();

// Applies Landlock filesystem (and optional network on ABI v4+) restrictions
// to the current process. Returns true if enforced.
bool enforce_landlock(const std::vector<LandlockPathRule>& rules,
                      bool restrict_networking,
                      std::string* error_out = nullptr);

}  // namespace neoagent::sandbox::linux_impl

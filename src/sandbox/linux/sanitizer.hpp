// Source: https://github.com/google/sandboxed-api
// Original file: sandboxed_api/sandbox2/sanitizer.h
// License: Apache-2.0 (see THIRD_PARTY_LICENSES/sandboxed-api-LICENSE)
// Modifications: Adapted for NeoAgent C++23 standalone static build (removed Abseil dependencies).
//
// Copyright 2019 Google LLC
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     https://www.apache.org/licenses/LICENSE-2.0

#pragma once

#include <span>

namespace neoagent::sandbox::linux_impl::sanitizer {

// Closes all open file descriptors except those listed in fd_exceptions.
void close_all_fds_except(std::span<const int> fd_exceptions);

// Creates a new session/process group and sets PR_SET_PDEATHSIG(SIGKILL).
bool sanitize_current_process();

}  // namespace neoagent::sandbox::linux_impl::sanitizer

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

namespace gits::levelzero {

// Returns the recorder's wrapper of the command `name`, which an export forwards its calls
// to. The first call of this or of GetRealLoaderFunction loads the recorder and the real
// Level Zero loader, and gives the recorder the functions of the loader to forward to.
// Never returns null: a failure is reported and ends the process.
void* GetRecorderWrapper(const char* name) noexcept;

// Returns the function `name` of the real Level Zero loader, or null, with a warning in
// the log, if the loader lacks it. A failure to load the recorder or the loader is
// reported and ends the process.
void* GetRealLoaderFunction(const char* name) noexcept;

// Whether the process is ending, when the recorder and the real loader may have been
// torn down already.
bool IsProcessEnding() noexcept;

// Puts `interceptorFunction` in place of the real loader's function in `member`, a member
// of a table of function pointers the loader filled. A member the loader left null tells
// the caller that the driver lacks the function, and stays null. Compiles only if the
// function has the type of the member.
template <typename Function>
void ReplaceTableMember(Function& member, Function interceptorFunction) noexcept {
  if (member != nullptr) {
    member = interceptorFunction;
  }
}

} // namespace gits::levelzero

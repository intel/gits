// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The commands the layer forwards: those members of the ICD dispatch table that the
// recorder intercepts (see codegen/generator_cl_layer.py).
//
// The OpenCL registry names the commands but declares the table, cl_icd_dispatch, as an
// opaque type. Its members and their order are given by CL/cl_icd.h alone, so they are
// taken from there by the compiler: FindIcdDispatchMembers asks, for every intercepted
// command, whether the table has a member of that name, and where. A member that does not
// have the type of its command fails the build.

#pragma once

#include "clTypes.h"

#include <array>
#include <cstddef>
#include <type_traits>
#include <utility>

namespace gits::opencl {

// A member of the ICD dispatch table that is an intercepted command.
struct IcdDispatchMember {
  const char* Name; // The name of the member and of the command.
  size_t Index;     // The position of the member, counted in function pointers.
};

struct IcdDispatchMembers {
  // Room for every intercepted command; the first `Count` elements are in use.
  std::array<IcdDispatchMember, ${len(commands)}> Members{};
  size_t Count = 0;
};

// Finds the intercepted commands that `Table` has a member for. `Table` is
// cl_icd_dispatch; it is a template parameter because a member can be looked for without
// failing the build only in a template.
template <typename Table>
consteval IcdDispatchMembers FindIcdDispatchMembers() {
  IcdDispatchMembers found;
% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
  if constexpr (requires(Table table) { table.${cmd.name}; }) {
    static_assert(std::is_same_v<decltype(std::declval<Table>().${cmd.name}),
                                 decltype(&::${cmd.name})>,
                  "cl_icd_dispatch::${cmd.name} does not have the type of the command");
    found.Members[found.Count++] = {"${cmd.name}", offsetof(Table, ${cmd.name}) / sizeof(void*)};
  }
% endfor
% if guard:
#endif
% endif
% endfor
  return found;
}

} // namespace gits::opencl

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// Flat dispatch table holding one real function pointer per command, core and extension
// alike. There is a single global instance, `g_DispatchTable`.
//
// Each member starts out pointing at its own generated resolve-thunk (see
// clDispatchAuto.cpp). The first call through a member asks the binary owning the table
// for the real function of the command (see realFunctions.h) and overwrites the member
// with the result, so every later call goes straight to the real function. The binary
// has the functions of the real OpenCL library, which is the ICD loader: it sends a call
// to the driver owning the objects passed in.
//
// The real library provides the core API and a few Khronos extensions only. Every other
// function exists only as the pointers returned from clGetExtensionFunctionAddress and
// clGetExtensionFunctionAddressForPlatform, and each driver returns its own function for
// a name. Such pointers enter through the CommandBinding of the command (see
// driverRouting.h), in one of two ways:
//
//  - Most commands take an OpenCL object, and their functions are kept per driver. The
//    member of a command the binary has no function for is overwritten with a generated
//    route, which calls the function obtained from the driver of that object. A call with
//    a null object, or with an object of a driver the function was not obtained from,
//    fails without reaching any driver. Where the object does not show in the arguments
//    of a command, a hand-written route (clDispatchCustom.cpp) takes the place of the
//    generated one.
//  - A command of the OpenCL library as a whole has one function, kept in the member.
//
// A command that is neither provided nor obtained fails the way the Khronos ICD loader
// fails a command the driver lacks: it reports ${unavailable_error}, and returns null if
// it returns an object.
//
// The table is an object library linked into each binary that calls the real OpenCL
// library. Each such binary has its own table and supplies dispatch::GetRealFunction
// (see realFunctions.h).

#pragma once

#include "clTypes.h"
#include "driverRouting.h"

#include <atomic>

namespace gits::opencl {

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
${cmd.return_value.type} CL_API_CALL ResolveAndCall_${cmd.name}(${param_declarations(cmd)});
% endfor
% if guard:
#endif
% endif
% endfor

struct OpenCLDispatchTable {
% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
  using ${cmd.name}Ptr = ${cmd.return_value.type} (CL_API_CALL*)(${param_types(cmd)});
  std::atomic<${cmd.name}Ptr> ${cmd.name}{&ResolveAndCall_${cmd.name}};
% endfor
% if guard:
#endif
% endif
% endfor
};

extern OpenCLDispatchTable g_DispatchTable;
% if custom_routes:

// Routes written by hand (clDispatchCustom.cpp), for the commands whose driver the
// generated route cannot find; codegen/command_routing.py gives the reason for each.
// `functions` holds the functions drivers returned for the command.
% for guard, group in group_by_platform_guard([c for c in commands if c.name in custom_routes]):
% if guard:
#if ${guard}
% endif
% for cmd in group:
${cmd.return_value.type} CustomRoute_${cmd.name}(${custom_route_parameters(cmd)});
% endfor
% if guard:
#endif
% endif
% endfor
% endif

// The binding of the command `name`, through which a function obtained for it from the
// real library becomes the one its dispatch table member calls. Null for a name that is
// not a command of the table.
const CommandBinding* FindCommandBinding(const char* name);

} // namespace gits::opencl

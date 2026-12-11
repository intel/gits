// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// Declarations of the types, constants and commands that the supplementary registries add
// to the Khronos OpenCL XML registry (see codegen/generator_types.py). The Khronos
// headers do not declare them. Included by clTypes.h after the Khronos headers, which
// declare everything these declarations build on.
//
% if supplementary:
// Generated from: ${', '.join(supplementary)}.
% else:
// No supplementary registry was given to the generator.
% endif

#pragma once

% for lines in type_declarations:
% for line in lines:
${line}
% endfor

% endfor
% for block in enum_blocks:
% if block.comment:
// ${block.comment}
% endif
% for value in block.values:
#define ${value.name} ${value.c_value}
% endfor

% endfor
#ifdef __cplusplus
extern "C" {
#endif

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
extern CL_API_ENTRY ${cmd.return_value.type} CL_API_CALL ${cmd.name}(${param_declarations(cmd)});
% endfor
% if guard:
#endif
% endif
% endfor

#ifdef __cplusplus
}
#endif

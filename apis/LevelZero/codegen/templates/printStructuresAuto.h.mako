// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// How the values of the enumerations and the captured structures look in a trace (see
// printArguments.h): an enumerant by its name, a structure member by member, and a chain as
// its structures, each told by its stype.

#pragma once

#include "fastOStream.h"
#include "structuresAuto.h"

namespace gits::levelzero {

% for table in value_enums:
void PrintValue(FastOStream& stream, ${table.name} value);
% endfor

% for structure in structures:
% if structure.plain:
void PrintValue(FastOStream& stream, const ${structure.name}& value);
% endif
% endfor

% for structure in structures:
void PrintArgument(FastOStream& stream, const Structure<${structure.name}>& arg);
% endfor

% for enumeration in structure_types:
void PrintChainNode(FastOStream& stream, const ChainNode<${enumeration.name}>& node);
% endfor

} // namespace gits::levelzero

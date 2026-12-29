// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// ResolveStructure for every Level Zero structure that is captured: it fills a structure as
// the driver takes it from the structure a stream holds (see replayArguments.h).

#pragma once

#include "argumentResolver.h"
#include "structuresAuto.h"

namespace gits::levelzero {

% for structure in structures:
void ResolveStructure(ArgumentResolver& resolver,
                      const Structure<${structure.name}>& arg,
                      ${structure.name}& structure);
% endfor

% for enumeration in structure_types:
template <>
void* ResolveChain(ArgumentResolver& resolver, const ChainNode<${enumeration.name}>& node);
% endfor

} // namespace gits::levelzero

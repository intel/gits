// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

#include "replayArguments.h"

#include <stdexcept>

namespace gits::levelzero {

% for structure in structures:
% if structure.plain:
void ResolveStructure(ArgumentResolver& /*resolver*/,
                      const Structure<${structure.name}>& arg,
                      ${structure.name}& structure) {
  structure = arg.m_Value;
}
% else:
void ResolveStructure(ArgumentResolver& resolver,
                      const Structure<${structure.name}>& arg,
                      ${structure.name}& structure) {
% for check in structure.input_checks:
  ${check}
% endfor
% for member in structure.members:
% if member in structure.command_ids:
  ResolveCommandId(resolver, structure.${member}, arg.m_${member});
% else:
  ResolveMember(resolver, structure.${member}, arg.m_${member});
% endif
% endfor
}
% endif

% endfor
% for enumeration in structure_types:
template <>
void* ResolveChain(ArgumentResolver& resolver, const ChainNode<${enumeration.name}>& node) {
  switch (node.GetType()) {
% for value, name in enumeration.captured:
  case ${value}: {
    auto* structure = resolver.Allocate<${name}>(1);
    const auto& chained = static_cast<const ChainNodeOf<${name}>&>(node);
    ResolveStructure(resolver, chained.Value, *structure);
    return structure;
  }
% endfor
  default:
    break;
  }
  throw std::logic_error("A chain holds a structure of ${enumeration.name} that GITS does not "
                         "capture.");
}

% endfor
} // namespace gits::levelzero

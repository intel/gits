// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

#include "printStructuresAuto.h"

#include "printArguments.h"

namespace gits::levelzero {

% for table in value_enums:
void PrintValue(FastOStream& stream, ${table.name} value) {
  PrintEnum(stream, value, ${table.constant});
}

% endfor
% for structure in structures:
% if structure.union:
void PrintValue(FastOStream& stream, const ${structure.name}& value) {
  PrintUnion(stream, value);
}

% elif structure.plain:
void PrintValue(FastOStream& stream, const ${structure.name}& value) {
% for member, statement in structure.members:
  stream << "${'{' if loop.first else ', '}${member}=";
  ${statement}
% endfor
  stream << "${'}' if structure.members else '{}'}";
}

% endif
% endfor
% for structure in structures:
% if structure.plain:
void PrintArgument(FastOStream& stream, const Structure<${structure.name}>& arg) {
  PrintValue(stream, arg.m_Value);
}
% else:
void PrintArgument(FastOStream& stream, const Structure<${structure.name}>& arg) {
% for member, statement in structure.members:
  stream << "${'{' if loop.first else ', '}${member}=";
  ${statement}
% endfor
  stream << "${'}' if structure.members else '{}'}";
}
% endif

% endfor
% for enumeration in structure_types:
void PrintChainNode(FastOStream& stream, const ChainNode<${enumeration.name}>& node) {
  switch (node.GetType()) {
% for value, name in enumeration.captured:
  case ${value}:
    PrintArgument(stream, static_cast<const ChainNodeOf<${name}>&>(node).Value);
    return;
% endfor
  default:
    stream << "{stype=";
    PrintValue(stream, node.GetType());
    stream << "}";
    return;
  }
}

% endfor
} // namespace gits::levelzero

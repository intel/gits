// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The Level Zero structures that are captured: how each is copied, its layout in a stream
// (see argumentCoders.h), and the structures of the chains by their types.

#include "structuresAuto.h"

#include "argumentCoders.h"

#include <cstring>

namespace gits::levelzero {

% for structure in structures:
% if not structure.plain:
<%
    read = [member for member in structure.members if not member.written_only]
    written = [member for member in structure.members if member.written_only]
%>\
Structure<${structure.name}>::Structure(const ${structure.name}& v, [[maybe_unused]] CaptureScope scope)\
% for index, member in enumerate(read):
${'\n    : ' if index == 0 else ',\n      '}${member.name}(${member.arguments})\
% endfor
 {
% if written:
  if (scope == CaptureScope::All) {
% for member in written:
    ${member.name} = ${member.type}(${member.arguments});
% endfor
  }
% endif
}

% endif
% endfor
% for structure in structures:
% if structure.plain:
uint64_t GetSize(const Structure<${structure.name}>& arg) {
  return sizeof(arg.m_Value);
}

void Encode(char* dest, uint64_t& offset, const Structure<${structure.name}>& arg) {
  std::memcpy(dest + offset, &arg.m_Value, sizeof(arg.m_Value));
  offset += sizeof(arg.m_Value);
}

void Decode(DecodeCursor& src, Structure<${structure.name}>& arg) {
  std::memcpy(&arg.m_Value, src.Take(sizeof(arg.m_Value)), sizeof(arg.m_Value));
}
% else:
uint64_t GetSize(const Structure<${structure.name}>& arg) {
  return \
% for index, member in enumerate(structure.members):
${'' if index == 0 else ' +\n         '}GetSize(arg.${member.name})\
% endfor
;
}

void Encode(char* dest, uint64_t& offset, const Structure<${structure.name}>& arg) {
% for member in structure.members:
  Encode(dest, offset, arg.${member.name});
% endfor
}

void Decode(DecodeCursor& src, Structure<${structure.name}>& arg) {
% for member in structure.members:
  Decode(src, arg.${member.name});
% endfor
}
% endif

% endfor
% for structure in structures:
% if structure.handle_members:
void VisitHandles(HandleVisitor& visitor, Structure<${structure.name}>& arg) {
% for member in structure.handle_members:
  VisitHandles(visitor, arg.${member});
% endfor
}

% endif
% endfor
% for enumeration in structure_types:
template <>
std::unique_ptr<ChainNode<${enumeration.name}>> CaptureChainNode(const void* structure,
                                                                 CaptureScope scope) {
  const ${enumeration.name} type = *static_cast<const ${enumeration.name}*>(structure);
  switch (type) {
% for value, name in enumeration.captured:
  case ${value}:
    return std::make_unique<ChainNodeOf<${name}>>(*static_cast<const ${name}*>(structure), scope);
% endfor
% for value, name in enumeration.refused:
  case ${value}:
    RefuseChainedStructure("${name}");
% endfor
  default:
    break;
  }
  RefuseUnknownStructureType("${enumeration.name}", static_cast<uint32_t>(type));
}

template <>
std::unique_ptr<ChainNode<${enumeration.name}>> CreateChainNode(${enumeration.name} type) {
  switch (type) {
% for value, name in enumeration.captured:
  case ${value}:
    return std::make_unique<ChainNodeOf<${name}>>();
% endfor
  default:
    return nullptr;
  }
}

% endfor
} // namespace gits::levelzero

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The classes of the Level Zero structures that are captured (see
// codegen/generator_layer_interface.py): Structure<T> for every such structure T, with the
// coders that lay it out in a stream, and ChainNodeOf<T>, which holds one in a chain.
//
// A structure of numbers only holds a copy of itself in m_Value. Any other one has an
// argument object for each member, named after the member. The constructor copies the
// members the command reads, and with CaptureScope::All also those it only writes.

#pragma once

#include "arguments.h"

#include <cstdint>
#include <memory>

namespace gits::levelzero {

% for enumeration in structure_types:
template <>
std::unique_ptr<ChainNode<${enumeration.name}>> CaptureChainNode(const void* structure,
                                                                 CaptureScope scope);
template <>
std::unique_ptr<ChainNode<${enumeration.name}>> CreateChainNode(${enumeration.name} type);
% endfor

% for structure in structures:
template <>
struct Structure<${structure.name}> {
% if structure.plain:
  ${structure.name} m_Value{};

  Structure() {}
  Structure(const ${structure.name}& v, CaptureScope /*scope*/) : m_Value(v) {}
% else:
% for member in structure.members:
  ${member.type} ${member.name};
% endfor

  Structure() {}
  Structure(const ${structure.name}& v, CaptureScope scope);
% endif
};

% endfor
% for structure in structures:
uint64_t GetSize(const Structure<${structure.name}>& arg);
void Encode(char* dest, uint64_t& offset, const Structure<${structure.name}>& arg);
void Decode(DecodeCursor& src, Structure<${structure.name}>& arg);
% endfor

// The structures that may hold objects (see HandleVisitor).
% for structure in structures:
% if structure.handle_members:
void VisitHandles(HandleVisitor& visitor, Structure<${structure.name}>& arg);
% endif
% endfor

// A structure of a chain, of the type T.
template <typename T>
class ChainNodeOf : public ChainNode<decltype(T::stype)> {
public:
  using StypeT = decltype(T::stype);

  ChainNodeOf() {}
  ChainNodeOf(const T& v, CaptureScope scope) : Value(v, scope) {}

  StypeT GetType() const override {
    return Value.m_stype.Value;
  }

  std::unique_ptr<ChainNode<StypeT>> Clone() const override {
    return std::make_unique<ChainNodeOf>(*this);
  }

  uint64_t GetSize() const override {
    return levelzero::GetSize(Value);
  }

  void Encode(char* dest, uint64_t& offset) const override {
    levelzero::Encode(dest, offset, Value);
  }

  void Decode(DecodeCursor& src) override {
    levelzero::Decode(src, Value);
  }

  // Every structure of a chain has a pNext, through which it may hold objects.
  void VisitHandles(HandleVisitor& visitor) override {
    levelzero::VisitHandles(visitor, Value);
  }

  Structure<T> Value;
};

} // namespace gits::levelzero

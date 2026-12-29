// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "spirvModule.h"

#include <cstring>
#include <stdexcept>
#include <vector>

namespace gits::levelzero {

namespace {

constexpr uint32_t MAGIC = 0x07230203;
constexpr size_t HEADER_WORDS = 5;

constexpr uint32_t OP_TYPE_BOOL = 20;
constexpr uint32_t OP_TYPE_INT = 21;
constexpr uint32_t OP_TYPE_FLOAT = 22;
constexpr uint32_t OP_SPEC_CONSTANT_TRUE = 48;
constexpr uint32_t OP_SPEC_CONSTANT_FALSE = 49;
constexpr uint32_t OP_SPEC_CONSTANT = 50;
constexpr uint32_t OP_DECORATE = 71;
constexpr uint32_t DECORATION_SPEC_ID = 1;

[[noreturn]] void Refuse(const char* why) {
  throw std::runtime_error(std::string("Level Zero: a module is created with specialization "
                                       "constants, but its SPIR-V ") +
                           why + ".");
}

} // namespace

std::map<uint32_t, size_t> SpecializationConstantSizes(const uint8_t* module, size_t size) {
  if (module == nullptr || size % sizeof(uint32_t) != 0 || size < HEADER_WORDS * sizeof(uint32_t)) {
    Refuse("is not a sequence of words with a header");
  }
  std::vector<uint32_t> words(size / sizeof(uint32_t));
  std::memcpy(words.data(), module, size);
  if (words[0] != MAGIC) {
    Refuse("does not start with the magic number in the byte order of the host");
  }

  std::map<uint32_t, uint32_t> specIds;
  std::map<uint32_t, size_t> typeSizes;
  std::map<uint32_t, uint32_t> constantTypes;
  for (size_t i = HEADER_WORDS; i < words.size();) {
    const uint32_t count = words[i] >> 16;
    const uint32_t opcode = words[i] & 0xFFFF;
    if (count == 0 || i + count > words.size()) {
      Refuse("has an instruction that does not fit in the module");
    }
    const uint32_t* operands = &words[i + 1];
    switch (opcode) {
    case OP_DECORATE:
      if (count >= 4 && operands[1] == DECORATION_SPEC_ID) {
        specIds[operands[0]] = operands[2];
      }
      break;
    case OP_TYPE_BOOL:
      if (count >= 2) {
        typeSizes[operands[0]] = 1;
      }
      break;
    case OP_TYPE_INT:
    case OP_TYPE_FLOAT:
      if (count >= 3) {
        typeSizes[operands[0]] = operands[1] / 8;
      }
      break;
    case OP_SPEC_CONSTANT_TRUE:
    case OP_SPEC_CONSTANT_FALSE:
    case OP_SPEC_CONSTANT:
      if (count >= 3) {
        constantTypes[operands[1]] = operands[0];
      }
      break;
    default:
      break;
    }
    i += count;
  }

  std::map<uint32_t, size_t> sizes;
  for (const auto& [constant, specId] : specIds) {
    const auto type = constantTypes.find(constant);
    if (type == constantTypes.end()) {
      continue;
    }
    const auto typeSize = typeSizes.find(type->second);
    if (typeSize == typeSizes.end() || typeSize->second == 0) {
      Refuse("gives a specialization constant a type that is not a boolean or a number");
    }
    sizes[specId] = typeSize->second;
  }
  return sizes;
}

} // namespace gits::levelzero

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>

// How the arguments of a command are laid out in a stream. For every argument class
// GetSize gives the number of bytes Encode writes, and Decode reads what Encode wrote.
//
// An argument that stands for a pointer starts with a byte that says whether the pointer
// was null; nothing follows it then. A count is 64 bits wide, and so is every number whose
// width depends on the process: the generator gives the argument of a size_t the type
// uint64_t (codegen/command_support.py).
//
// A structure is laid out member by member (structuresAuto.cpp), and one of numbers only as
// its bytes. A chain is laid out as its first structure, which starts with its stype, so
// that a decoder knows which structure follows.
//
// All arguments, including chained structures, share the bounds of one command.

namespace gits::levelzero {

class DecodeCursor {
public:
  DecodeCursor(const char* data, uint64_t size) : m_Data(data), m_Remaining(size) {
    if (!data || size > std::numeric_limits<size_t>::max()) {
      throw std::runtime_error("Level Zero stream: invalid command payload.");
    }
  }

  uint64_t Remaining() const {
    return m_Remaining;
  }

  void Require(uint64_t size) const {
    if (size > m_Remaining) {
      throw std::runtime_error("Level Zero stream: truncated command payload.");
    }
  }

  const char* Take(uint64_t size) {
    Require(size);
    const char* data = m_Data;
    m_Data += size;
    m_Remaining -= size;
    return data;
  }

private:
  const char* m_Data;
  uint64_t m_Remaining;
};

// Numbers and enumerants, as their bytes. Anything else has coders of its own, so that no
// argument object is copied by mistake.
template <typename T, typename = std::enable_if_t<std::is_arithmetic_v<T> || std::is_enum_v<T>>>
uint64_t GetSize(const T& arg) {
  return sizeof(arg);
}

template <typename T, typename = std::enable_if_t<std::is_arithmetic_v<T> || std::is_enum_v<T>>>
void Encode(char* dest, uint64_t& offset, const T& arg) {
  std::memcpy(dest + offset, &arg, sizeof(T));
  offset += sizeof(T);
}

template <typename T, typename = std::enable_if_t<std::is_arithmetic_v<T> || std::is_enum_v<T>>>
void Decode(DecodeCursor& src, T& arg) {
  std::memcpy(&arg, src.Take(sizeof(T)), sizeof(T));
}

// Check the minimum encoded size before allocating storage for the elements.
inline size_t DecodeCount(DecodeCursor& src, uint64_t elementSize) {
  uint64_t count{};
  Decode(src, count);
  if (elementSize == 0 || count > std::numeric_limits<size_t>::max() / elementSize) {
    throw std::runtime_error("Level Zero stream: an argument has " + std::to_string(count) +
                             " elements, more than fit into memory.");
  }
  src.Require(count * elementSize);
  return static_cast<size_t>(count);
}

// A count, then that many elements as their bytes.
template <typename T>
uint64_t GetSizeCounted(const std::vector<T>& elements) {
  return sizeof(uint64_t) + static_cast<uint64_t>(elements.size()) * sizeof(T);
}

template <typename T>
void EncodeCounted(char* dest, uint64_t& offset, const std::vector<T>& elements) {
  Encode(dest, offset, static_cast<uint64_t>(elements.size()));
  if (!elements.empty()) {
    std::memcpy(dest + offset, elements.data(), elements.size() * sizeof(T));
    offset += elements.size() * sizeof(T);
  }
}

template <typename T>
void DecodeCounted(DecodeCursor& src, std::vector<T>& elements) {
  elements.resize(DecodeCount(src, sizeof(T)));
  if (!elements.empty()) {
    const size_t bytes = elements.size() * sizeof(T);
    std::memcpy(elements.data(), src.Take(bytes), bytes);
  }
}

// A count, then each element as its own coder lays it out.
template <typename T>
uint64_t GetSizeOfEachCounted(const std::vector<T>& elements) {
  uint64_t size = sizeof(uint64_t);
  for (const T& element : elements) {
    size += GetSize(element);
  }
  return size;
}

template <typename T>
void EncodeEachCounted(char* dest, uint64_t& offset, const std::vector<T>& elements) {
  Encode(dest, offset, static_cast<uint64_t>(elements.size()));
  for (const T& element : elements) {
    Encode(dest, offset, element);
  }
}

template <typename T>
void DecodeEachCounted(DecodeCursor& src, std::vector<T>& elements) {
  // A default element has no optional values and thus the shortest encoding.
  elements.resize(DecodeCount(src, GetSize(T{})));
  for (T& element : elements) {
    Decode(src, element);
  }
}

// The byte that says whether a pointer had a value.
inline void EncodeHasValue(char* dest, uint64_t& offset, bool hasValue) {
  Encode(dest, offset, static_cast<uint8_t>(hasValue ? 1 : 0));
}

inline bool DecodeHasValue(DecodeCursor& src) {
  uint8_t hasValue{};
  Decode(src, hasValue);
  return hasValue != 0;
}

// Argument: the value.

template <typename T>
uint64_t GetSize(const Argument<T>& arg) {
  return sizeof(arg.Value);
}

template <typename T>
void Encode(char* dest, uint64_t& offset, const Argument<T>& arg) {
  Encode(dest, offset, arg.Value);
}

template <typename T>
void Decode(DecodeCursor& src, Argument<T>& arg) {
  Decode(src, arg.Value);
}

// HandleArgument: the key.

template <typename T>
uint64_t GetSize(const HandleArgument<T>& arg) {
  return sizeof(arg.Key);
}

template <typename T>
void Encode(char* dest, uint64_t& offset, const HandleArgument<T>& arg) {
  Encode(dest, offset, arg.Key);
}

template <typename T>
void Decode(DecodeCursor& src, HandleArgument<T>& arg) {
  arg.Value = T{};
  Decode(src, arg.Key);
}

// ArrayArgument: the count, then the elements.

template <typename T>
uint64_t GetSize(const ArrayArgument<T>& arg) {
  return sizeof(uint8_t) + (arg.HasValue ? GetSizeCounted(arg.Data) : 0);
}

template <typename T>
void Encode(char* dest, uint64_t& offset, const ArrayArgument<T>& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (arg.HasValue) {
    EncodeCounted(dest, offset, arg.Data);
  }
}

template <typename T>
void Decode(DecodeCursor& src, ArrayArgument<T>& arg) {
  arg.Data.clear();
  arg.HasValue = DecodeHasValue(src);
  if (arg.HasValue) {
    DecodeCounted(src, arg.Data);
  }
}

// HandleArrayArgument: the count, then the keys.

template <typename T>
uint64_t GetSize(const HandleArrayArgument<T>& arg) {
  return sizeof(uint8_t) + (arg.HasValue ? GetSizeCounted(arg.Key) : 0);
}

template <typename T>
void Encode(char* dest, uint64_t& offset, const HandleArrayArgument<T>& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (arg.HasValue) {
    EncodeCounted(dest, offset, arg.Key);
  }
}

template <typename T>
void Decode(DecodeCursor& src, HandleArrayArgument<T>& arg) {
  arg.Key.clear();
  arg.Value.clear();
  arg.HasValue = DecodeHasValue(src);
  if (arg.HasValue) {
    DecodeCounted(src, arg.Key);
    arg.Value.assign(arg.Key.size(), T{});
  }
}

// StructArrayArgument: the count, then each structure (see structuresAuto.cpp).

template <typename T>
uint64_t GetSize(const StructArrayArgument<T>& arg) {
  return sizeof(uint8_t) + (arg.HasValue ? GetSizeOfEachCounted(arg.Value) : 0);
}

template <typename T>
void Encode(char* dest, uint64_t& offset, const StructArrayArgument<T>& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (arg.HasValue) {
    EncodeEachCounted(dest, offset, arg.Value);
  }
}

template <typename T>
void Decode(DecodeCursor& src, StructArrayArgument<T>& arg) {
  arg.Value.clear();
  arg.HasValue = DecodeHasValue(src);
  if (arg.HasValue) {
    DecodeEachCounted(src, arg.Value);
  }
}

// StringArrayArgument: the count, then each text as an ArrayArgument.

inline uint64_t GetSize(const StringArrayArgument& arg) {
  return sizeof(uint8_t) + (arg.HasValue ? GetSizeOfEachCounted(arg.Value) : 0);
}

inline void Encode(char* dest, uint64_t& offset, const StringArrayArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (arg.HasValue) {
    EncodeEachCounted(dest, offset, arg.Value);
  }
}

inline void Decode(DecodeCursor& src, StringArrayArgument& arg) {
  arg.Value.clear();
  arg.HasValue = DecodeHasValue(src);
  if (arg.HasValue) {
    DecodeEachCounted(src, arg.Value);
  }
}

// MemoryArgument: the address.

inline uint64_t GetSize(const MemoryArgument& arg) {
  return sizeof(arg.Value);
}

inline void Encode(char* dest, uint64_t& offset, const MemoryArgument& arg) {
  Encode(dest, offset, arg.Value);
}

inline void Decode(DecodeCursor& src, MemoryArgument& arg) {
  Decode(src, arg.Value);
}

// OutputPointerArgument: whether the caller supplied storage, then the returned pointer.

inline uint64_t GetSize(const OutputPointerArgument& arg) {
  return sizeof(uint8_t) + (arg.HasValue ? sizeof(arg.Value) : 0);
}

inline void Encode(char* dest, uint64_t& offset, const OutputPointerArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (arg.HasValue) {
    Encode(dest, offset, arg.Value);
  }
}

inline void Decode(DecodeCursor& src, OutputPointerArgument& arg) {
  arg.Value = 0;
  arg.HasValue = DecodeHasValue(src);
  if (arg.HasValue) {
    Decode(src, arg.Value);
  }
}

// MemoryArrayArgument: the count, then the addresses.

inline uint64_t GetSize(const MemoryArrayArgument& arg) {
  return sizeof(uint8_t) + (arg.HasValue ? GetSizeCounted(arg.Value) : 0);
}

inline void Encode(char* dest, uint64_t& offset, const MemoryArrayArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (arg.HasValue) {
    EncodeCounted(dest, offset, arg.Value);
  }
}

inline void Decode(DecodeCursor& src, MemoryArrayArgument& arg) {
  arg.Value.clear();
  arg.HasValue = DecodeHasValue(src);
  if (arg.HasValue) {
    DecodeCounted(src, arg.Value);
  }
}

// ChainArgument: the first structure, whose stype tells its type, with the rest of the
// chain in its pNext.

template <typename StypeT>
uint64_t GetSize(const ChainArgument<StypeT>& arg) {
  return sizeof(uint8_t) + (arg.Next ? arg.Next->GetSize() : 0);
}

template <typename StypeT>
void Encode(char* dest, uint64_t& offset, const ChainArgument<StypeT>& arg) {
  EncodeHasValue(dest, offset, arg.Next != nullptr);
  if (arg.Next) {
    arg.Next->Encode(dest, offset);
  }
}

template <typename StypeT>
void Decode(DecodeCursor& src, ChainArgument<StypeT>& arg) {
  arg.Next.reset();
  if (!DecodeHasValue(src)) {
    return;
  }
  StypeT type{};
  auto peek = src;
  Decode(peek, type);
  arg.Next = CreateChainNode<StypeT>(type);
  if (!arg.Next) {
    throw std::runtime_error("Level Zero stream: a chain holds a structure of the type " +
                             std::to_string(static_cast<uint32_t>(type)) +
                             ", which this version of GITS does not know.");
  }
  arg.Next->Decode(src);
}

// KernelArgumentValue: the bytes, then the object, then its key for an object.

inline uint64_t GetSize(const KernelArgumentValue& arg) {
  return GetSize(arg.Bytes) + sizeof(uint8_t) +
         (arg.Object != KernelArgumentObject::None ? sizeof(GITSKey) : 0);
}

inline void Encode(char* dest, uint64_t& offset, const KernelArgumentValue& arg) {
  Encode(dest, offset, arg.Bytes);
  Encode(dest, offset, static_cast<uint8_t>(arg.Object));
  if (arg.Object != KernelArgumentObject::None) {
    Encode(dest, offset, arg.Key);
  }
}

inline void Decode(DecodeCursor& src, KernelArgumentValue& arg) {
  Decode(src, arg.Bytes);
  uint8_t object{};
  Decode(src, object);
  if (object > static_cast<uint8_t>(KernelArgumentObject::Sampler)) {
    throw std::runtime_error("Level Zero stream: a kernel argument is an object of the kind " +
                             std::to_string(object) +
                             ", which this version of GITS does not know.");
  }
  arg.Object = static_cast<KernelArgumentObject>(object);
  arg.Key = 0;
  if (arg.Object != KernelArgumentObject::None) {
    Decode(src, arg.Key);
  }
}

// ExternalHandleArgument: whether there is a handle, then, for a handle, the key of the command
// that exported it.

inline uint64_t GetSize(const ExternalHandleArgument& arg) {
  return sizeof(uint8_t) + (arg.HasValue ? sizeof(GITSKey) : 0);
}

inline void Encode(char* dest, uint64_t& offset, const ExternalHandleArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (arg.HasValue) {
    Encode(dest, offset, arg.ExportKey);
  }
}

inline void Decode(DecodeCursor& src, ExternalHandleArgument& arg) {
  arg = ExternalHandleArgument();
  arg.HasValue = DecodeHasValue(src);
  if (arg.HasValue) {
    Decode(src, arg.ExportKey);
  }
}

// ExternalNameArgument: whether there is a name.

inline uint64_t GetSize(const ExternalNameArgument& /*arg*/) {
  return sizeof(uint8_t);
}

inline void Encode(char* dest, uint64_t& offset, const ExternalNameArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
}

inline void Decode(DecodeCursor& src, ExternalNameArgument& arg) {
  arg.HasValue = DecodeHasValue(src);
}

// ExportedHandleArgument: whether there is a handle.

inline uint64_t GetSize(const ExportedHandleArgument& /*arg*/) {
  return sizeof(uint8_t);
}

inline void Encode(char* dest, uint64_t& offset, const ExportedHandleArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
}

inline void Decode(DecodeCursor& src, ExportedHandleArgument& arg) {
  arg.HasValue = DecodeHasValue(src);
}

// ModuleConstantsArgument: the count, then the identifier and the value of each constant.

inline uint64_t GetSize(const ModuleConstantsArgument& arg) {
  uint64_t size = sizeof(uint8_t);
  if (arg.HasValue) {
    size += sizeof(uint64_t) + arg.Ids.size() * sizeof(uint32_t);
    for (const ArrayArgument<uint8_t>& value : arg.Values) {
      size += GetSize(value);
    }
  }
  return size;
}

inline void Encode(char* dest, uint64_t& offset, const ModuleConstantsArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (!arg.HasValue) {
    return;
  }
  Encode(dest, offset, static_cast<uint64_t>(arg.Ids.size()));
  for (size_t i = 0; i < arg.Ids.size(); ++i) {
    Encode(dest, offset, arg.Ids[i]);
    Encode(dest, offset, arg.Values[i]);
  }
}

inline void Decode(DecodeCursor& src, ModuleConstantsArgument& arg) {
  arg.Ids.clear();
  arg.Values.clear();
  arg.HasValue = DecodeHasValue(src);
  if (!arg.HasValue) {
    return;
  }
  arg.Ids.resize(DecodeCount(src, sizeof(uint32_t) + sizeof(uint8_t)));
  arg.Values.resize(arg.Ids.size());
  for (size_t i = 0; i < arg.Ids.size(); ++i) {
    Decode(src, arg.Ids[i]);
    Decode(src, arg.Values[i]);
  }
}

// ModuleInputsArgument and ModuleProgramConstantsArgument: the count, then each module.

inline uint64_t GetSize(const ModuleInputsArgument& arg) {
  return sizeof(uint8_t) + (arg.HasValue ? GetSizeOfEachCounted(arg.Modules) : 0);
}

inline void Encode(char* dest, uint64_t& offset, const ModuleInputsArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (arg.HasValue) {
    EncodeEachCounted(dest, offset, arg.Modules);
  }
}

inline void Decode(DecodeCursor& src, ModuleInputsArgument& arg) {
  arg.Modules.clear();
  arg.HasValue = DecodeHasValue(src);
  if (arg.HasValue) {
    DecodeEachCounted(src, arg.Modules);
  }
}

inline uint64_t GetSize(const ModuleProgramConstantsArgument& arg) {
  return sizeof(uint8_t) + (arg.HasValue ? GetSizeOfEachCounted(arg.Modules) : 0);
}

inline void Encode(char* dest, uint64_t& offset, const ModuleProgramConstantsArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (arg.HasValue) {
    EncodeEachCounted(dest, offset, arg.Modules);
  }
}

inline void Decode(DecodeCursor& src, ModuleProgramConstantsArgument& arg) {
  arg.Modules.clear();
  arg.HasValue = DecodeHasValue(src);
  if (arg.HasValue) {
    DecodeEachCounted(src, arg.Modules);
  }
}

} // namespace gits::levelzero

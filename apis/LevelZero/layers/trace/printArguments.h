// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "customArguments.h"
#include "fastOStream.h"
#include "printEnumsAuto.h"
#include "printStructuresAuto.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

// How the arguments of a command look in a trace. An argument is printed from what a
// stream holds of it, so that the trace of a recorded call and the trace of the command
// read back from the stream are the same: an object is printed as its key, never as its
// handle. The generated printers (printStructuresAuto.h) print the values of the
// enumerations by their names and the structures member by member.

namespace gits::levelzero {

// The most elements of an array and the most bytes of a text a trace prints.
inline constexpr size_t MAX_PRINTED_ARRAY_ELEMENTS = 64;
inline constexpr size_t MAX_PRINTED_TEXT_BYTES = 256;

inline void PrintPointer(FastOStream& stream, uint64_t value) {
  stream << "0x";
  PrintHex(stream, value);
}

// An object is printed as in the traces of the other APIs: "O" and its key. A null handle
// has the key 0.
inline void PrintKey(FastOStream& stream, GITSKey key) {
  stream << "O" << key;
}

inline void PrintHexByte(FastOStream& stream, uint8_t byte) {
  constexpr char digits[] = "0123456789ABCDEF";
  stream << digits[byte >> 4] << digits[byte & 15];
}

// Prints `count` elements with `printElement`, which takes an index, as a list that is cut
// after MAX_PRINTED_ARRAY_ELEMENTS.
template <typename PrintElement>
void PrintList(FastOStream& stream, size_t count, PrintElement printElement) {
  stream << '[';
  const size_t printed = std::min(count, MAX_PRINTED_ARRAY_ELEMENTS);
  for (size_t index = 0; index < printed; ++index) {
    if (index) {
      stream << ", ";
    }
    printElement(index);
  }
  if (printed < count) {
    stream << "...(+" << count - printed << ")";
  }
  stream << ']';
}

// Prints `text` in quotes, cut after MAX_PRINTED_TEXT_BYTES, with the characters that are
// not printable escaped.
inline void PrintText(FastOStream& stream, std::string_view text) {
  const size_t length = std::min(text.size(), MAX_PRINTED_TEXT_BYTES);
  stream << '"';
  for (size_t index = 0; index < length; ++index) {
    const unsigned char byte = static_cast<unsigned char>(text[index]);
    if (byte == '"' || byte == '\\') {
      stream << '\\' << static_cast<char>(byte);
    } else if (byte == '\n') {
      stream << "\\n";
    } else if (byte == '\r') {
      stream << "\\r";
    } else if (byte == '\t') {
      stream << "\\t";
    } else if (byte >= 32 && byte < 127) {
      stream << static_cast<char>(byte);
    } else {
      stream << "\\x";
      PrintHexByte(stream, byte);
    }
  }
  stream << '"';
  if (length < text.size()) {
    stream << "...(+" << text.size() - length << " bytes)";
  }
}

// Text held in an array of `size` characters ends at the first null character, if any.
inline void PrintText(FastOStream& stream, const char* text, size_t size) {
  PrintText(stream, std::string_view(text, strnlen(text, size)));
}

template <typename T>
void PrintNumber(FastOStream& stream, T value) {
  if constexpr (std::is_enum_v<T>) {
    PrintNumber(stream, static_cast<std::underlying_type_t<T>>(value));
  } else if constexpr (sizeof(T) == 1) {
    stream << static_cast<int>(value);
  } else {
    stream << value;
  }
}

// Prints `value` as its name among `names` and returns true, or returns false if it has none.
template <typename T>
bool PrintName(FastOStream& stream, T value, std::span<const EnumName> names) {
  const auto found = std::find_if(names.begin(), names.end(), [&](const EnumName& name) {
    return name.Value == static_cast<int64_t>(value);
  });
  if (found == names.end()) {
    return false;
  }
  stream << found->Name;
  return true;
}

// Prints `value` as its name among `names`, or as a number if it has none.
template <typename T>
void PrintEnum(FastOStream& stream, T value, std::span<const EnumName> names) {
  if (!PrintName(stream, value, names)) {
    PrintNumber(stream, value);
  }
}

// Prints a set of flags as its name among `names` if it has one, or as the names of its bits
// joined with '|', followed by the bits that have no name in hexadecimal. A value without a
// bit that has a name is printed as a number.
template <typename T>
void PrintFlagBits(FastOStream& stream, T value, std::span<const EnumName> names) {
  const uint64_t bits = static_cast<uint64_t>(value);
  const auto exact = std::find_if(names.begin(), names.end(), [&](const EnumName& name) {
    return static_cast<uint64_t>(name.Value) == bits;
  });
  if (exact != names.end()) {
    stream << exact->Name;
    return;
  }
  uint64_t rest = bits;
  for (const EnumName& name : names) {
    const uint64_t flag = static_cast<uint64_t>(name.Value);
    if (std::has_single_bit(flag) && (rest & flag) != 0) {
      if (rest != bits) {
        stream << '|';
      }
      stream << name.Name;
      rest &= ~flag;
    }
  }
  if (rest == bits) {
    PrintNumber(stream, value);
  } else if (rest != 0) {
    stream << "|0x";
    PrintHex(stream, rest);
  }
}

// A number, or the value of an enumeration that has no generated printer.
template <typename T>
  requires std::is_arithmetic_v<T> || std::is_enum_v<T>
void PrintValue(FastOStream& stream, T value) {
  PrintNumber(stream, value);
}

// Bytes are printed as their number only: they are the contents of memory, of any size.
inline void PrintByteCount(FastOStream& stream, size_t count) {
  stream << "data[count=" << count << "]";
}

// Prints `size` bytes as a number in hexadecimal, as many as a number has, or else as their
// count.
inline void PrintSmallBytes(FastOStream& stream, const uint8_t* bytes, size_t size) {
  if (size == 0 || size > sizeof(uint64_t)) {
    PrintByteCount(stream, size);
    return;
  }
  uint64_t value = 0;
  std::memcpy(&value, bytes, size);
  PrintPointer(stream, value);
}

// A union is printed as its bytes, in the order of memory: which member it holds is not
// known.
template <typename T>
void PrintUnion(FastOStream& stream, const T& value) {
  const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
  stream << "{bytes=";
  for (size_t index = 0; index < sizeof(T); ++index) {
    PrintHexByte(stream, bytes[index]);
  }
  stream << "}";
}

// A member array of a structure held as its bytes.
template <typename T, size_t N>
void PrintFixedArray(FastOStream& stream, const T (&values)[N]) {
  if constexpr (std::is_same_v<T, char>) {
    PrintText(stream, values, N);
  } else {
    PrintList(stream, N, [&](size_t index) { PrintValue(stream, values[index]); });
  }
}

template <typename T>
void PrintArgument(FastOStream& stream, const Argument<T>& argument) {
  PrintValue(stream, argument.Value);
}

template <typename T>
void PrintArgument(FastOStream& stream, const HandleArgument<T>& argument) {
  PrintKey(stream, argument.Key);
}

// Text is printed as text, up to its null character.
template <typename T>
void PrintArgument(FastOStream& stream, const ArrayArgument<T>& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  if constexpr (std::is_same_v<T, char>) {
    PrintText(stream, argument.Data.data(), argument.Data.size());
  } else {
    PrintList(stream, argument.Data.size(),
              [&](size_t index) { PrintValue(stream, argument.Data[index]); });
  }
}

// The contents of memory a pointer points to.
inline void PrintBytes(FastOStream& stream, const ArrayArgument<uint8_t>& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintByteCount(stream, argument.Data.size());
}

template <typename T>
void PrintFlags(FastOStream& stream, const Argument<T>& argument, std::span<const EnumName> names) {
  PrintFlagBits(stream, argument.Value, names);
}

template <typename T>
void PrintFlags(FastOStream& stream,
                const ArrayArgument<T>& argument,
                std::span<const EnumName> names) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintList(stream, argument.Data.size(),
            [&](size_t index) { PrintFlagBits(stream, argument.Data[index], names); });
}

template <typename T>
void PrintArgument(FastOStream& stream, const HandleArrayArgument<T>& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintList(stream, argument.Key.size(),
            [&](size_t index) { PrintKey(stream, argument.Key[index]); });
}

template <typename T>
void PrintArgument(FastOStream& stream, const StructArrayArgument<T>& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintList(stream, argument.Value.size(),
            [&](size_t index) { PrintArgument(stream, argument.Value[index]); });
}

inline void PrintArgument(FastOStream& stream, const StringArrayArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintList(stream, argument.Value.size(),
            [&](size_t index) { PrintArgument(stream, argument.Value[index]); });
}

inline void PrintArgument(FastOStream& stream, const MemoryArgument& argument) {
  PrintPointer(stream, argument.Value);
}

inline void PrintArgument(FastOStream& stream, const MemoryArrayArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintList(stream, argument.Value.size(),
            [&](size_t index) { PrintPointer(stream, argument.Value[index]); });
}

// A chain is printed as its first structure, whose pNext prints the rest.
template <typename StypeT>
void PrintArgument(FastOStream& stream, const ChainArgument<StypeT>& argument) {
  if (!argument.Next) {
    stream << "nullptr";
    return;
  }
  PrintChainNode(stream, *argument.Next);
}

// An image or a sampler is printed as its key, other values as a number.
inline void PrintArgument(FastOStream& stream, const KernelArgumentValue& argument) {
  if (argument.Object != KernelArgumentObject::None) {
    PrintKey(stream, argument.Key);
    return;
  }
  if (!argument.Bytes.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintSmallBytes(stream, argument.Bytes.Data.data(), argument.Bytes.Data.size());
}

// A Windows handle another API exported is printed as the key of the command that exported it.
inline void PrintArgument(FastOStream& stream, const ExternalHandleArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  stream << "handle[export=" << argument.ExportKey << "]";
}

inline void PrintArgument(FastOStream& stream, const ExternalNameArgument& argument) {
  stream << (argument.HasValue ? "name" : "nullptr");
}

inline void PrintArgument(FastOStream& stream, const ExportedHandleArgument& argument) {
  stream << (argument.HasValue ? "handle" : "nullptr");
}

inline void PrintArgument(FastOStream& stream, const ModuleConstantsArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintList(stream, argument.Ids.size(), [&](size_t index) {
    stream << "{id=" << argument.Ids[index] << ", value=";
    const auto& value = argument.Values[index];
    PrintSmallBytes(stream, value.Data.data(), value.Data.size());
    stream << "}";
  });
}

inline void PrintArgument(FastOStream& stream, const ModuleInputsArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintList(stream, argument.Modules.size(),
            [&](size_t index) { PrintArgument(stream, argument.Modules[index]); });
}

inline void PrintArgument(FastOStream& stream, const ModuleProgramConstantsArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintList(stream, argument.Modules.size(),
            [&](size_t index) { PrintArgument(stream, argument.Modules[index]); });
}

inline void PrintArgument(FastOStream& stream, const KernelTimestampsResultsArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  stream << "{stype=";
  PrintArgument(stream, argument.Type);
  stream << ", pNext=";
  PrintArgument(stream, argument.Next);
  stream << ", pKernelTimestampsBuffer=";
  PrintArgument(stream, argument.KernelTimestamps);
  stream << ", pSynchronizedTimestampsBuffer=";
  PrintArgument(stream, argument.SynchronizedTimestamps);
  stream << "}";
}

} // namespace gits::levelzero

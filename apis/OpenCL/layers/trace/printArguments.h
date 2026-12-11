// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "fastOStream.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

// How the arguments of a command look in a trace. An argument is printed from what a
// stream holds of it, so that the trace of a recorded call and the trace of the command
// read back from the stream are the same: an object is printed as its key, never as its
// handle.

namespace gits::opencl {

// The most elements of an array and the most bytes of a text a trace prints.
inline constexpr size_t MAX_PRINTED_ARRAY_ELEMENTS = 64;
inline constexpr size_t MAX_PRINTED_TEXT_BYTES = 256;

inline void PrintPointer(FastOStream& stream, uintptr_t value) {
  stream << "0x";
  PrintHex(stream, value);
}

// An object is printed as in the traces of Vulkan and DirectX: "O" and its key. A null
// handle has the key 0.
inline void PrintKey(FastOStream& stream, GITSKey key) {
  stream << "O" << key;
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
  constexpr char digits[] = "0123456789ABCDEF";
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
      stream << "\\x" << digits[byte >> 4] << digits[byte & 15];
    }
  }
  stream << '"';
  if (length < text.size()) {
    stream << "...(+" << text.size() - length << " bytes)";
  }
}

template <typename T>
void PrintNumber(FastOStream& stream, T value) {
  if constexpr (sizeof(T) == 1) {
    stream << static_cast<int>(value);
  } else {
    stream << value;
  }
}

template <typename T>
void PrintNumbers(FastOStream& stream, const std::vector<T>& numbers) {
  PrintList(stream, numbers.size(), [&](size_t index) { PrintNumber(stream, numbers[index]); });
}

// A value of a type of the registry with its name (codegen/generator_trace.py).
struct EnumName {
  int64_t Value;
  const char* Name;
};

// Prints `value` as its name among `names`, or as a number if it has none.
template <typename T>
void PrintEnum(FastOStream& stream, T value, std::span<const EnumName> names) {
  const auto found = std::find_if(names.begin(), names.end(), [&](const EnumName& name) {
    return name.Value == static_cast<int64_t>(value);
  });
  if (found != names.end()) {
    stream << found->Name;
  } else {
    PrintNumber(stream, value);
  }
}

// Prints a set of flags as its name among `names` if it has one, or as the names of its bits
// joined with '|', followed by the bits that have no name in hexadecimal. A value without a
// bit that has a name is printed as a number.
template <typename T>
void PrintFlags(FastOStream& stream, T value, std::span<const EnumName> names) {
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

inline void PrintKeys(FastOStream& stream, const std::vector<GITSKey>& keys) {
  PrintList(stream, keys.size(), [&](size_t index) { PrintKey(stream, keys[index]); });
}

// Bytes are printed as their number only: they are the contents of memory, of any size.
inline void PrintByteCount(FastOStream& stream, size_t count) {
  stream << "data[count=" << count << "]";
}

// An object of OpenGL is printed as its key in the trace of the OpenGL backend, after "GL:".
inline void PrintGlKey(FastOStream& stream, GITSKey key) {
  stream << "GL:";
  PrintKey(stream, key);
}

// The names and values of the properties of a context, with `platformKey` in the place of
// the value of CL_CONTEXT_PLATFORM and `glContextKey` in that of CL_GL_CONTEXT_KHR.
inline void PrintContextProperties(FastOStream& stream,
                                   const std::vector<cl_context_properties>& properties,
                                   GITSKey platformKey,
                                   GITSKey glContextKey) {
  PrintList(stream, properties.size(), [&](size_t index) {
    if (IsContextPlatformValue(properties.data(), index)) {
      PrintKey(stream, platformKey);
    } else if (IsContextGlContextValue(properties.data(), index)) {
      PrintGlKey(stream, glContextKey);
    } else {
      PrintPointer(stream, static_cast<uintptr_t>(properties[index]));
    }
  });
}

template <typename T>
void PrintArgument(FastOStream& stream, const Argument<T>& argument) {
  PrintNumber(stream, argument.Value);
}

template <typename T>
void PrintArgument(FastOStream& stream, const HandleArgument<T>& argument) {
  PrintKey(stream, argument.Key);
}

inline void PrintImageFormat(FastOStream& stream, const cl_image_format& format) {
  stream << "{order=" << format.image_channel_order << ", type=" << format.image_channel_data_type
         << "}";
}

// Text is printed as text, without the null character that ends it.
template <typename T>
void PrintArgument(FastOStream& stream, const ArrayArgument<T>& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  if constexpr (std::is_same_v<T, uint8_t>) {
    PrintByteCount(stream, argument.Data.size());
  } else if constexpr (std::is_same_v<T, char>) {
    std::string_view text(argument.Data.data(), argument.Data.size());
    if (!text.empty() && text.back() == '\0') {
      text.remove_suffix(1);
    }
    PrintText(stream, text);
  } else if constexpr (std::is_same_v<T, cl_image_format>) {
    PrintList(stream, argument.Data.size(),
              [&](size_t index) { PrintImageFormat(stream, argument.Data[index]); });
  } else {
    PrintNumbers(stream, argument.Data);
  }
}

template <typename T>
void PrintArgument(FastOStream& stream, const HandleArrayArgument<T>& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintKeys(stream, argument.Key);
}

template <typename T>
void PrintArgument(FastOStream& stream, const ArrayOfArrays<T>& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintList(stream, argument.Value.size(),
            [&](size_t index) { PrintArgument(stream, argument.Value[index]); });
}

// A binary that came from a program of the stream is followed by that program and the place
// of the binary among those of its devices.
inline void PrintArgument(FastOStream& stream, const ProgramBinariesArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintList(stream, argument.Value.size(), [&](size_t index) {
    PrintArgument(stream, argument.Value[index]);
    if (index < argument.SourcePrograms.size() && argument.SourcePrograms[index] != 0) {
      stream << " from ";
      PrintKey(stream, argument.SourcePrograms[index]);
      stream << "[" << argument.SourceIndices[index] << "]";
    }
  });
}

inline void PrintArgument(FastOStream& stream, const ContextPropertiesArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintContextProperties(stream, argument.Value, argument.PlatformKey, argument.GlContextKey);
}

template <typename T>
void PrintArgument(FastOStream& stream, const GlObjectArgument<T>& argument) {
  PrintGlKey(stream, argument.Key);
}

template <typename Kind>
void PrintArgument(FastOStream& stream, const PartitionPropertiesArgument<Kind>& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintNumbers(stream, argument.Value);
}

// A Windows handle another API exported is printed as the key of the command that exported it.
inline void PrintExportKey(FastOStream& stream, GITSKey key) {
  stream << "handle[export=" << key << "]";
}

template <typename Kind>
void PrintArgument(FastOStream& stream, const PropertiesArgument<Kind>& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  const std::vector<size_t> devices = argument.DevicePlaces();
  const std::vector<size_t> handles = argument.HandlePlaces();
  const std::vector<size_t> unsupported = argument.Places(PropertyValue::UnsupportedHandle);
  size_t device = 0;
  size_t handle = 0;
  size_t other = 0;
  PrintList(stream, argument.Value.size(), [&](size_t index) {
    if (device < devices.size() && devices[device] == index) {
      PrintKey(stream, device < argument.DeviceKeys.size() ? argument.DeviceKeys[device] : 0);
      ++device;
    } else if (handle < handles.size() && handles[handle] == index) {
      PrintExportKey(stream, handle < argument.ExportKeys.size() ? argument.ExportKeys[handle] : 0);
      ++handle;
    } else if (other < unsupported.size() && unsupported[other] == index) {
      PrintNumber(stream, 0);
      ++other;
    } else {
      PrintNumber(stream, argument.Value[index]);
    }
  });
}

inline void PrintArgument(FastOStream& stream, const ExportedHandleArgument& argument) {
  stream << (argument.HasValue ? "handle" : "nullptr");
}

inline void PrintArgument(FastOStream& stream, const MappedPointerArgument& argument) {
  PrintPointer(stream, argument.Value);
  if (argument.HasData) {
    stream << " ";
    PrintByteCount(stream, argument.Data.size());
  }
}

inline void PrintArgument(FastOStream& stream, const SvmPointerArgument& argument) {
  PrintPointer(stream, argument.Value);
}

inline void PrintArgument(FastOStream& stream, const SvmPointerArrayArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintList(stream, argument.Value.size(),
            [&](size_t index) { PrintPointer(stream, argument.Value[index]); });
}

// An address in the memory of the host that the command reads is followed by the number of
// bytes the stream holds of it.
inline void PrintArgument(FastOStream& stream, const SvmOrHostPointerArgument& argument) {
  PrintPointer(stream, argument.Value);
  if (argument.InHostMemory && argument.Value != 0) {
    stream << " host";
    if (!argument.Data.empty()) {
      stream << " ";
      PrintByteCount(stream, argument.Data.size());
    }
  }
}

inline void PrintArgument(FastOStream& stream, const KernelExecInfoArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
  } else if (argument.Pointers.HasValue) {
    PrintArgument(stream, argument.Pointers);
  } else {
    PrintByteCount(stream, argument.Data.size());
  }
}

// The options are followed by the number of files of each directory they name with -I, or
// by "-" for a directory whose files the stream does not hold.
inline void PrintArgument(FastOStream& stream, const BuildOptionsArgument& argument) {
  PrintArgument(stream, static_cast<const ArrayArgument<char>&>(argument));
  if (argument.Directories.empty()) {
    return;
  }
  stream << " include files";
  PrintList(stream, argument.Directories.size(), [&](size_t index) {
    const IncludeDirectoryFiles& directory = argument.Directories[index];
    if (directory.HasValue) {
      stream << directory.Files.size();
    } else {
      stream << "-";
    }
  });
}

inline void PrintArgument(FastOStream& stream, const ImageFormatArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintImageFormat(stream, argument.Value);
}

inline void PrintArgument(FastOStream& stream, const ImageDescArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  const cl_image_desc& desc = argument.Value;
  stream << "{type=" << desc.image_type << ", width=" << desc.image_width
         << ", height=" << desc.image_height << ", depth=" << desc.image_depth
         << ", array_size=" << desc.image_array_size << ", row_pitch=" << desc.image_row_pitch
         << ", slice_pitch=" << desc.image_slice_pitch << ", mip_levels=" << desc.num_mip_levels
         << ", samples=" << desc.num_samples << ", mem_object=";
  PrintKey(stream, argument.MemObjectKey);
  stream << "}";
}

inline void PrintArgument(FastOStream& stream, const BufferRegionArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  stream << "{origin=" << argument.Value.origin << ", size=" << argument.Value.size << "}";
}

inline void PrintArgument(FastOStream& stream, const InfoQueryArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  switch (argument.ContentType) {
  case InfoQueryArgument::Content::Data:
    PrintByteCount(stream, argument.Data.size());
    break;
  case InfoQueryArgument::Content::Handles:
    PrintKeys(stream, argument.Keys);
    break;
  case InfoQueryArgument::Content::ContextProperties:
    PrintContextProperties(stream, argument.GetElements<cl_context_properties>(), argument.KeyAt(0),
                           argument.KeyAt(1));
    break;
  case InfoQueryArgument::Content::Pointers:
    stream << "pointers[count=" << argument.Data.size() / sizeof(void*) << "]";
    break;
  case InfoQueryArgument::Content::Sizes:
    PrintNumbers(stream, argument.GetElements<size_t>());
    break;
  case InfoQueryArgument::Content::IntPtrs:
    PrintNumbers(stream, argument.GetElements<intptr_t>());
    break;
  }
}

inline void PrintArgument(FastOStream& stream, const KernelArgValueArgument& argument) {
  if (!argument.HasValue) {
    stream << "nullptr";
  } else if (argument.ContentType == KernelArgValueArgument::Content::Data) {
    PrintByteCount(stream, argument.Data.size());
  } else {
    PrintKey(stream, argument.Key);
  }
}

} // namespace gits::opencl

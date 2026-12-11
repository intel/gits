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
#include "printEnumsAuto.h"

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

// Prints `value` by `names`, as a set of flags if `flags`.
template <typename T>
void PrintNamed(FastOStream& stream, T value, std::span<const EnumName> names, bool flags) {
  if (flags) {
    PrintFlags(stream, value, names);
  } else {
    PrintEnum(stream, value, names);
  }
}

// What an element of a property list is. A list names a property, then gives its value, or
// the elements of its value and the end of that list, and ends with the name 0.
struct PropertyPlace {
  enum class Role : uint8_t {
    Name,
    Value,
    ListEnd,
    Other,
  };
  Role Kind{Role::Other};
  // How the value of the property is printed (Value, ListEnd), if the list names it.
  const PropertyNames* Names{};
};

template <typename T>
std::vector<PropertyPlace> PropertyPlaces(const std::vector<T>& values,
                                          const PropertyListNames& names) {
  std::vector<PropertyPlace> places(values.size());
  size_t index = 0;
  while (index < values.size() && values[index] != 0) {
    const int64_t property = static_cast<int64_t>(values[index]);
    places[index++].Kind = PropertyPlace::Role::Name;
    const auto found =
        std::find_if(names.Values.begin(), names.Values.end(),
                     [&](const PropertyNames& value) { return value.Property == property; });
    const PropertyNames* value = found != names.Values.end() ? &*found : nullptr;
    if (value != nullptr && value->IsList) {
      while (index < values.size() && static_cast<int64_t>(values[index]) != value->ListEnd) {
        places[index++] = {PropertyPlace::Role::Value, value};
      }
      if (index < values.size()) {
        places[index++] = {PropertyPlace::Role::ListEnd, value};
      }
    } else if (index < values.size()) {
      places[index++] = {PropertyPlace::Role::Value, value};
    }
  }
  return places;
}

// Prints a property list by `names`. `printValue` prints the element at an index if the stream
// holds it in a form of its own, such as the key of an object, and returns whether it did; an
// element without a name is printed by `printNumber`.
template <typename T, typename PrintValue, typename PrintNumberFn>
void PrintPropertyList(FastOStream& stream,
                       const std::vector<T>& values,
                       const PropertyListNames& names,
                       PrintValue printValue,
                       PrintNumberFn printNumber) {
  const std::vector<PropertyPlace> places = PropertyPlaces(values, names);
  PrintList(stream, values.size(), [&](size_t index) {
    if (printValue(index)) {
      return;
    }
    const PropertyPlace& place = places[index];
    if (place.Kind == PropertyPlace::Role::Name &&
        PrintName(stream, values[index], names.Properties)) {
      return;
    }
    if (place.Kind == PropertyPlace::Role::ListEnd) {
      stream << place.Names->ListEndName;
      return;
    }
    if (place.Kind == PropertyPlace::Role::Value && place.Names != nullptr &&
        !place.Names->Values.empty()) {
      PrintNamed(stream, values[index], place.Names->Values, place.Names->Flags);
      return;
    }
    printNumber(index);
  });
}

template <typename T>
void PrintPropertyList(FastOStream& stream,
                       const std::vector<T>& values,
                       const PropertyListNames& names) {
  PrintPropertyList(
      stream, values, names, [](size_t) { return false; },
      [&](size_t index) { PrintNumber(stream, values[index]); });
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
                                   GITSKey glContextKey,
                                   const PropertyListNames& names = CL_CONTEXT_PROPERTIES_LIST) {
  PrintPropertyList(
      stream, properties, names,
      [&](size_t index) {
        if (IsContextPlatformValue(properties.data(), index)) {
          PrintKey(stream, platformKey);
        } else if (IsContextGlContextValue(properties.data(), index)) {
          PrintGlKey(stream, glContextKey);
        } else {
          return false;
        }
        return true;
      },
      [&](size_t index) { PrintPointer(stream, static_cast<uintptr_t>(properties[index])); });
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
  stream << "{order=";
  PrintEnum(stream, format.image_channel_order, CL_CHANNEL_ORDER_NAMES);
  stream << ", type=";
  PrintEnum(stream, format.image_channel_data_type, CL_CHANNEL_TYPE_NAMES);
  stream << "}";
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
void PrintProperties(FastOStream& stream,
                     const PartitionPropertiesArgument<Kind>& argument,
                     const PropertyListNames& names) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintPropertyList(stream, argument.Value, names);
}

template <typename Kind>
void PrintArgument(FastOStream& stream, const PartitionPropertiesArgument<Kind>& argument) {
  PrintProperties(stream, argument, PropertyListNames{});
}

// A property list the stream holds as it is.
template <typename T>
void PrintProperties(FastOStream& stream,
                     const ArrayArgument<T>& argument,
                     const PropertyListNames& names) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintPropertyList(stream, argument.Data, names);
}

inline void PrintProperties(FastOStream& stream,
                            const ContextPropertiesArgument& argument,
                            const PropertyListNames& names) {
  if (!argument.HasValue) {
    stream << "nullptr";
    return;
  }
  PrintContextProperties(stream, argument.Value, argument.PlatformKey, argument.GlContextKey,
                         names);
}

// A Windows handle another API exported is printed as the key of the command that exported it.
inline void PrintExportKey(FastOStream& stream, GITSKey key) {
  stream << "handle[export=" << key << "]";
}

template <typename Kind>
void PrintProperties(FastOStream& stream,
                     const PropertiesArgument<Kind>& argument,
                     const PropertyListNames& names) {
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
  PrintPropertyList(
      stream, argument.Value, names,
      [&](size_t index) {
        if (device < devices.size() && devices[device] == index) {
          PrintKey(stream, device < argument.DeviceKeys.size() ? argument.DeviceKeys[device] : 0);
          ++device;
        } else if (handle < handles.size() && handles[handle] == index) {
          PrintExportKey(stream,
                         handle < argument.ExportKeys.size() ? argument.ExportKeys[handle] : 0);
          ++handle;
        } else if (other < unsupported.size() && unsupported[other] == index) {
          PrintNumber(stream, 0);
          ++other;
        } else {
          return false;
        }
        return true;
      },
      [&](size_t index) { PrintNumber(stream, argument.Value[index]); });
}

template <typename Kind>
void PrintArgument(FastOStream& stream, const PropertiesArgument<Kind>& argument) {
  PrintProperties(stream, argument, PropertyListNames{});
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
  stream << "{type=";
  PrintEnum(stream, desc.image_type, CL_MEM_OBJECT_TYPE_NAMES);
  stream << ", width=" << desc.image_width << ", height=" << desc.image_height
         << ", depth=" << desc.image_depth << ", array_size=" << desc.image_array_size
         << ", row_pitch=" << desc.image_row_pitch << ", slice_pitch=" << desc.image_slice_pitch
         << ", mip_levels=" << desc.num_mip_levels << ", samples=" << desc.num_samples
         << ", mem_object=";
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

// The elements of `size` bytes of `data`, as numbers.
inline std::vector<int64_t> InfoElements(const std::vector<uint8_t>& data,
                                         uint8_t size,
                                         bool isSigned) {
  std::vector<int64_t> elements(data.size() / size);
  for (size_t index = 0; index < elements.size(); ++index) {
    const uint8_t* bytes = data.data() + index * size;
    if (size == 1) {
      elements[index] = isSigned ? int64_t{static_cast<int8_t>(bytes[0])} : int64_t{bytes[0]};
    } else if (size == 2) {
      uint16_t value{};
      std::memcpy(&value, bytes, sizeof(value));
      elements[index] = isSigned ? int64_t{static_cast<int16_t>(value)} : int64_t{value};
    } else if (size == 4) {
      uint32_t value{};
      std::memcpy(&value, bytes, sizeof(value));
      elements[index] = isSigned ? int64_t{static_cast<int32_t>(value)} : int64_t{value};
    } else {
      std::memcpy(&elements[index], bytes, sizeof(int64_t));
    }
  }
  return elements;
}

// Prints `elements` by the names of `result`: one element as it is, more as a list.
inline void PrintNamedElements(FastOStream& stream,
                               const std::vector<int64_t>& elements,
                               const InfoResultNames& result) {
  const bool flags = result.Kind == InfoResultKind::Flags;
  if (elements.size() == 1) {
    PrintNamed(stream, elements[0], result.Names, flags);
    return;
  }
  PrintList(stream, elements.size(),
            [&](size_t index) { PrintNamed(stream, elements[index], result.Names, flags); });
}

// The value an information query returned for the property `param`, by the names `results`
// give the values of some properties. A value the results do not name, or whose size does not
// fit them, is printed as without them.
inline void PrintInfo(FastOStream& stream,
                      const InfoQueryArgument& argument,
                      int64_t param,
                      std::span<const InfoResultNames> results) {
  const auto found =
      std::find_if(results.begin(), results.end(),
                   [&](const InfoResultNames& result) { return result.Param == param; });
  if (!argument.HasValue || found == results.end()) {
    PrintArgument(stream, argument);
    return;
  }
  const InfoResultNames& result = *found;
  const bool isList = result.Kind == InfoResultKind::PropertyList && result.List != nullptr;
  if (argument.ContentType == InfoQueryArgument::Content::ContextProperties && isList) {
    PrintContextProperties(stream, argument.GetElements<cl_context_properties>(), argument.KeyAt(0),
                           argument.KeyAt(1), *result.List);
  } else if (argument.ContentType == InfoQueryArgument::Content::IntPtrs) {
    const std::vector<intptr_t> elements = argument.GetElements<intptr_t>();
    if (isList) {
      PrintPropertyList(stream, elements, *result.List);
    } else {
      PrintNamedElements(stream, std::vector<int64_t>(elements.begin(), elements.end()), result);
    }
  } else if (argument.ContentType != InfoQueryArgument::Content::Data || argument.Data.empty() ||
             argument.Data.size() % result.ElementSize != 0) {
    PrintArgument(stream, argument);
  } else if (result.Kind == InfoResultKind::ImageFormat) {
    cl_image_format format{};
    std::memcpy(&format, argument.Data.data(), sizeof(format));
    PrintImageFormat(stream, format);
  } else if (isList) {
    PrintPropertyList(stream, InfoElements(argument.Data, result.ElementSize, result.Signed),
                      *result.List);
  } else {
    PrintNamedElements(stream, InfoElements(argument.Data, result.ElementSize, result.Signed),
                       result);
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

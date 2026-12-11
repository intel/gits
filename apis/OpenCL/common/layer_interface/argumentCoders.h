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

// How the arguments of a command are laid out in a stream. For every argument class
// GetSize gives the number of bytes Encode writes, and Decode reads what Encode wrote.
//
// An argument that stands for a pointer starts with a byte that says whether the pointer
// was null; nothing follows it then. A count is 64 bits wide.
//
// So is every number whose type is as wide as a pointer - size_t, intptr_t, uintptr_t and
// the types declared from them, such as cl_context_properties: its width in a stream does
// not depend on the process that recorded it. The generators give the argument of such a
// number a type of 64 bits (codegen/command_support.py); the hand-written argument
// classes hold what the application or the driver passed, and their coders widen it.
//
// A decoder takes the stream at its word, as those of the other APIs do. It only refuses
// what it could not hold: a content type it does not know, and a count whose size in bytes
// does not fit a size_t.

namespace gits::opencl {

template <typename T>
uint64_t GetSize(const T& arg) {
  return sizeof(arg);
}

template <typename T>
void Encode(char* dest, uint64_t& offset, const T& arg) {
  std::memcpy(dest + offset, &arg, sizeof(T));
  offset += sizeof(T);
}

template <typename T>
void Decode(const char* src, uint64_t& offset, T& arg) {
  std::memcpy(&arg, src + offset, sizeof(T));
  offset += sizeof(T);
}

// Elements of an array, without their count.
template <typename T>
void EncodeElements(char* dest, uint64_t& offset, const std::vector<T>& elements) {
  if (!elements.empty()) {
    std::memcpy(dest + offset, elements.data(), elements.size() * sizeof(T));
    offset += elements.size() * sizeof(T);
  }
}

template <typename T>
void DecodeElements(const char* src, uint64_t& offset, std::vector<T>& elements, uint64_t count) {
  elements.resize(static_cast<size_t>(count));
  if (count > 0) {
    std::memcpy(elements.data(), src + offset, elements.size() * sizeof(T));
    offset += count * sizeof(T);
  }
}

// The byte that says whether a pointer had a value.
inline void EncodeHasValue(char* dest, uint64_t& offset, bool hasValue) {
  Encode(dest, offset, static_cast<uint8_t>(hasValue ? 1 : 0));
}

inline bool DecodeHasValue(const char* src, uint64_t& offset) {
  uint8_t hasValue{};
  Decode(src, offset, hasValue);
  return hasValue != 0;
}

// The byte that says in which form an argument holds its value: one of the values of the
// enumeration ContentT, of which `last` is the greatest. `what` names the argument.
template <typename ContentT>
ContentT DecodeContentType(const char* src, uint64_t& offset, ContentT last, const char* what) {
  uint8_t contentType{};
  Decode(src, offset, contentType);
  if (contentType > static_cast<uint8_t>(last)) {
    throw std::runtime_error("OpenCL stream: " + std::string(what) + " has the content type " +
                             std::to_string(contentType) + ", which is not known.");
  }
  return static_cast<ContentT>(contentType);
}

// The number of bytes `count` elements of `elementSize` bytes take.
inline size_t ElementBytes(uint64_t count, size_t elementSize) {
  if (count > std::numeric_limits<size_t>::max() / elementSize) {
    throw std::runtime_error("OpenCL stream: an argument has " + std::to_string(count) +
                             " elements, more than fit into memory.");
  }
  return static_cast<size_t>(count) * elementSize;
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
void Decode(const char* src, uint64_t& offset, Argument<T>& arg) {
  Decode(src, offset, arg.Value);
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
void Decode(const char* src, uint64_t& offset, HandleArgument<T>& arg) {
  Decode(src, offset, arg.Key);
}

// ArrayArgument: the count, then the elements.

template <typename T>
uint64_t GetSize(const ArrayArgument<T>& arg) {
  uint64_t size = sizeof(uint8_t);
  if (arg.HasValue) {
    size += sizeof(uint64_t) + static_cast<uint64_t>(arg.Data.size()) * sizeof(T);
  }
  return size;
}

template <typename T>
void Encode(char* dest, uint64_t& offset, const ArrayArgument<T>& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (!arg.HasValue) {
    return;
  }
  Encode(dest, offset, static_cast<uint64_t>(arg.Data.size()));
  EncodeElements(dest, offset, arg.Data);
}

template <typename T>
void Decode(const char* src, uint64_t& offset, ArrayArgument<T>& arg) {
  arg.Data.clear();
  arg.HasValue = DecodeHasValue(src, offset);
  if (!arg.HasValue) {
    return;
  }
  uint64_t count{};
  Decode(src, offset, count);
  DecodeElements(src, offset, arg.Data, count);
}

// HandleArrayArgument: the count, then the keys.

template <typename T>
uint64_t GetSize(const HandleArrayArgument<T>& arg) {
  uint64_t size = sizeof(uint8_t);
  if (arg.HasValue) {
    size += sizeof(uint64_t) + static_cast<uint64_t>(arg.Key.size()) * sizeof(GITSKey);
  }
  return size;
}

template <typename T>
void Encode(char* dest, uint64_t& offset, const HandleArrayArgument<T>& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (!arg.HasValue) {
    return;
  }
  Encode(dest, offset, static_cast<uint64_t>(arg.Key.size()));
  EncodeElements(dest, offset, arg.Key);
}

template <typename T>
void Decode(const char* src, uint64_t& offset, HandleArrayArgument<T>& arg) {
  arg.Key.clear();
  arg.Value.clear();
  arg.HasValue = DecodeHasValue(src, offset);
  if (!arg.HasValue) {
    return;
  }
  uint64_t count{};
  Decode(src, offset, count);
  DecodeElements(src, offset, arg.Key, count);
  arg.Value.assign(static_cast<size_t>(count), T{});
}

// ArrayOfArrays: the count, then each array as an ArrayArgument.

template <typename T>
uint64_t GetSize(const ArrayOfArrays<T>& arg) {
  uint64_t size = sizeof(uint8_t);
  if (arg.HasValue) {
    size += sizeof(uint64_t);
    for (const ArrayArgument<T>& element : arg.Value) {
      size += GetSize(element);
    }
  }
  return size;
}

template <typename T>
void Encode(char* dest, uint64_t& offset, const ArrayOfArrays<T>& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (!arg.HasValue) {
    return;
  }
  Encode(dest, offset, static_cast<uint64_t>(arg.Value.size()));
  for (const ArrayArgument<T>& element : arg.Value) {
    Encode(dest, offset, element);
  }
}

template <typename T>
void Decode(const char* src, uint64_t& offset, ArrayOfArrays<T>& arg) {
  arg.Value.clear();
  arg.HasValue = DecodeHasValue(src, offset);
  if (!arg.HasValue) {
    return;
  }
  uint64_t count{};
  Decode(src, offset, count);
  arg.Value.resize(static_cast<size_t>(count));
  for (ArrayArgument<T>& element : arg.Value) {
    Decode(src, offset, element);
  }
}

// ProgramBinariesArgument: the binaries as an ArrayOfArrays, then the program and the index
// each one came from.

inline uint64_t GetSize(const ProgramBinariesArgument& arg) {
  uint64_t size = GetSize(static_cast<const ArrayOfArrays<uint8_t>&>(arg));
  if (arg.HasValue) {
    size += arg.Value.size() * (sizeof(GITSKey) + sizeof(uint32_t));
  }
  return size;
}

inline void Encode(char* dest, uint64_t& offset, const ProgramBinariesArgument& arg) {
  Encode(dest, offset, static_cast<const ArrayOfArrays<uint8_t>&>(arg));
  if (!arg.HasValue) {
    return;
  }
  for (size_t i = 0; i < arg.Value.size(); ++i) {
    const bool linked = i < arg.SourcePrograms.size() && i < arg.SourceIndices.size();
    Encode(dest, offset, linked ? arg.SourcePrograms[i] : GITSKey{0});
    Encode(dest, offset, linked ? arg.SourceIndices[i] : uint32_t{0});
  }
}

inline void Decode(const char* src, uint64_t& offset, ProgramBinariesArgument& arg) {
  Decode(src, offset, static_cast<ArrayOfArrays<uint8_t>&>(arg));
  arg.SourcePrograms.assign(arg.Value.size(), GITSKey{0});
  arg.SourceIndices.assign(arg.Value.size(), 0);
  arg.Replaced.assign(arg.Value.size(), false);
  for (size_t i = 0; i < arg.Value.size(); ++i) {
    Decode(src, offset, arg.SourcePrograms[i]);
    Decode(src, offset, arg.SourceIndices[i]);
  }
}

// The count, then the names and values in 64 bits each, with `platformKey` in the place of
// the platform and `glContextKey` in that of the OpenGL context.
inline void EncodeContextProperties(char* dest,
                                    uint64_t& offset,
                                    const std::vector<cl_context_properties>& properties,
                                    GITSKey platformKey,
                                    GITSKey glContextKey) {
  Encode(dest, offset, static_cast<uint64_t>(properties.size()));
  for (size_t i = 0; i < properties.size(); ++i) {
    int64_t element = static_cast<int64_t>(properties[i]);
    if (IsContextPlatformValue(properties.data(), i)) {
      element = static_cast<int64_t>(platformKey);
    } else if (IsContextGlContextValue(properties.data(), i)) {
      element = static_cast<int64_t>(glContextKey);
    }
    Encode(dest, offset, element);
  }
}

// ContextPropertiesArgument: as EncodeContextProperties writes them, with PlatformKey and
// GlContextKey.

inline uint64_t GetSize(const ContextPropertiesArgument& arg) {
  uint64_t size = sizeof(uint8_t);
  if (arg.HasValue) {
    size += sizeof(uint64_t) + static_cast<uint64_t>(arg.Value.size()) * sizeof(int64_t);
  }
  return size;
}

inline void Encode(char* dest, uint64_t& offset, const ContextPropertiesArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (!arg.HasValue) {
    return;
  }
  EncodeContextProperties(dest, offset, arg.Value, arg.PlatformKey, arg.GlContextKey);
}

inline void Decode(const char* src, uint64_t& offset, ContextPropertiesArgument& arg) {
  arg.Value.clear();
  arg.Replayed.clear();
  arg.PlatformKey = 0;
  arg.GlContextKey = 0;
  arg.HasValue = DecodeHasValue(src, offset);
  if (!arg.HasValue) {
    return;
  }
  uint64_t count{};
  Decode(src, offset, count);
  arg.Value.resize(static_cast<size_t>(count));
  for (size_t i = 0; i < arg.Value.size(); ++i) {
    int64_t element{};
    Decode(src, offset, element);
    if (IsContextPlatformValue(arg.Value.data(), i)) {
      arg.PlatformKey = static_cast<GITSKey>(element);
      element = 0;
    } else if (IsContextGlContextValue(arg.Value.data(), i)) {
      arg.GlContextKey = static_cast<GITSKey>(element);
      element = 0;
    }
    arg.Value[i] = static_cast<cl_context_properties>(element);
  }
}

// DevicePartitionPropertiesArgument: the count, then the elements in 64 bits each.

inline uint64_t GetSize(const DevicePartitionPropertiesArgument& arg) {
  uint64_t size = sizeof(uint8_t);
  if (arg.HasValue) {
    size += sizeof(uint64_t) + static_cast<uint64_t>(arg.Value.size()) * sizeof(int64_t);
  }
  return size;
}

inline void Encode(char* dest, uint64_t& offset, const DevicePartitionPropertiesArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (!arg.HasValue) {
    return;
  }
  Encode(dest, offset, static_cast<uint64_t>(arg.Value.size()));
  for (const cl_device_partition_property element : arg.Value) {
    Encode(dest, offset, static_cast<int64_t>(element));
  }
}

inline void Decode(const char* src, uint64_t& offset, DevicePartitionPropertiesArgument& arg) {
  arg.Value.clear();
  arg.HasValue = DecodeHasValue(src, offset);
  if (!arg.HasValue) {
    return;
  }
  uint64_t count{};
  Decode(src, offset, count);
  arg.Value.resize(static_cast<size_t>(count));
  for (cl_device_partition_property& element : arg.Value) {
    int64_t wide{};
    Decode(src, offset, wide);
    element = static_cast<cl_device_partition_property>(wide);
  }
}

// GlObjectArgument: the key.

template <typename T>
uint64_t GetSize(const GlObjectArgument<T>& arg) {
  return sizeof(arg.Key);
}

template <typename T>
void Encode(char* dest, uint64_t& offset, const GlObjectArgument<T>& arg) {
  Encode(dest, offset, arg.Key);
}

template <typename T>
void Decode(const char* src, uint64_t& offset, GlObjectArgument<T>& arg) {
  Decode(src, offset, arg.Key);
}

// PropertiesArgument: the count, then the names and values in 64 bits each, with the keys of
// DeviceKeys in the places of the devices and those of ExportKeys in the places of the handles.
// A handle without a key, and one a stream cannot hold, is held as 0.

template <typename Kind>
uint64_t GetSize(const PropertiesArgument<Kind>& arg) {
  uint64_t size = sizeof(uint8_t);
  if (arg.HasValue) {
    size += sizeof(uint64_t) + static_cast<uint64_t>(arg.Value.size()) * sizeof(uint64_t);
  }
  return size;
}

template <typename Kind>
void Encode(char* dest, uint64_t& offset, const PropertiesArgument<Kind>& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (!arg.HasValue) {
    return;
  }
  std::vector<uint64_t> elements(arg.Value.begin(), arg.Value.end());
  const std::vector<size_t> devices = arg.DevicePlaces();
  for (size_t i = 0; i < devices.size() && i < arg.DeviceKeys.size(); ++i) {
    elements[devices[i]] = arg.DeviceKeys[i];
  }
  const std::vector<size_t> handles = arg.HandlePlaces();
  for (size_t i = 0; i < handles.size(); ++i) {
    elements[handles[i]] = i < arg.ExportKeys.size() ? arg.ExportKeys[i] : 0;
  }
  for (const size_t place : arg.Places(PropertyValue::UnsupportedHandle)) {
    elements[place] = 0;
  }
  Encode(dest, offset, static_cast<uint64_t>(elements.size()));
  EncodeElements(dest, offset, elements);
}

template <typename Kind>
void Decode(const char* src, uint64_t& offset, PropertiesArgument<Kind>& arg) {
  arg.Value.clear();
  arg.DeviceKeys.clear();
  arg.ExportKeys.clear();
  arg.HasValue = DecodeHasValue(src, offset);
  if (!arg.HasValue) {
    return;
  }
  uint64_t count{};
  Decode(src, offset, count);
  DecodeElements(src, offset, arg.Value, count);
  // The keys stay in the places of the devices: a zero there would end a list of devices.
  for (const size_t place : arg.DevicePlaces()) {
    arg.DeviceKeys.push_back(static_cast<GITSKey>(arg.Value[place]));
  }
  for (const size_t place : arg.HandlePlaces()) {
    arg.ExportKeys.push_back(static_cast<GITSKey>(arg.Value[place]));
  }
}

// ExportedHandleArgument: whether there is memory for the handle, then its size.

inline uint64_t GetSize(const ExportedHandleArgument& arg) {
  return sizeof(uint8_t) + (arg.HasValue ? sizeof(uint64_t) : 0);
}

inline void Encode(char* dest, uint64_t& offset, const ExportedHandleArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (arg.HasValue) {
    Encode(dest, offset, static_cast<uint64_t>(arg.Size));
  }
}

inline void Decode(const char* src, uint64_t& offset, ExportedHandleArgument& arg) {
  arg.Value = nullptr;
  arg.Size = 0;
  arg.Replayed.clear();
  arg.HasValue = DecodeHasValue(src, offset);
  if (arg.HasValue) {
    uint64_t size{};
    Decode(src, offset, size);
    arg.Size = ElementBytes(size, 1);
  }
}

// MappedPointerArgument: the address, whether there is data, then the count and that many
// bytes.

inline uint64_t GetSize(const MappedPointerArgument& arg) {
  return sizeof(uint64_t) + sizeof(uint8_t) +
         (arg.HasData ? sizeof(uint64_t) + arg.Data.size() : 0);
}

inline void Encode(char* dest, uint64_t& offset, const MappedPointerArgument& arg) {
  Encode(dest, offset, arg.Value);
  EncodeHasValue(dest, offset, arg.HasData);
  if (arg.HasData) {
    Encode(dest, offset, static_cast<uint64_t>(arg.Data.size()));
    EncodeElements(dest, offset, arg.Data);
  }
}

inline void Decode(const char* src, uint64_t& offset, MappedPointerArgument& arg) {
  arg.Data.clear();
  Decode(src, offset, arg.Value);
  arg.HasData = DecodeHasValue(src, offset);
  if (arg.HasData) {
    uint64_t count{};
    Decode(src, offset, count);
    DecodeElements(src, offset, arg.Data, count);
  }
}

// SvmPointerArgument: the address.

inline uint64_t GetSize(const SvmPointerArgument& arg) {
  return sizeof(arg.Value);
}

inline void Encode(char* dest, uint64_t& offset, const SvmPointerArgument& arg) {
  Encode(dest, offset, arg.Value);
}

inline void Decode(const char* src, uint64_t& offset, SvmPointerArgument& arg) {
  Decode(src, offset, arg.Value);
}

// SvmPointerArrayArgument: whether there is an array, then the count and that many addresses.

inline uint64_t GetSize(const SvmPointerArrayArgument& arg) {
  return sizeof(uint8_t) +
         (arg.HasValue ? sizeof(uint64_t) + arg.Value.size() * sizeof(uint64_t) : 0);
}

inline void Encode(char* dest, uint64_t& offset, const SvmPointerArrayArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (arg.HasValue) {
    Encode(dest, offset, static_cast<uint64_t>(arg.Value.size()));
    EncodeElements(dest, offset, arg.Value);
  }
}

inline void Decode(const char* src, uint64_t& offset, SvmPointerArrayArgument& arg) {
  arg.Value.clear();
  arg.Replayed.clear();
  arg.HasValue = DecodeHasValue(src, offset);
  if (arg.HasValue) {
    uint64_t count{};
    Decode(src, offset, count);
    DecodeElements(src, offset, arg.Value, count);
  }
}

// SvmOrHostPointerArgument: the address, whether it is in the memory of the host, then the
// count and that many bytes.

inline uint64_t GetSize(const SvmOrHostPointerArgument& arg) {
  return sizeof(uint64_t) + sizeof(uint8_t) + sizeof(uint64_t) + arg.Data.size();
}

inline void Encode(char* dest, uint64_t& offset, const SvmOrHostPointerArgument& arg) {
  Encode(dest, offset, arg.Value);
  EncodeHasValue(dest, offset, arg.InHostMemory);
  Encode(dest, offset, static_cast<uint64_t>(arg.Data.size()));
  EncodeElements(dest, offset, arg.Data);
}

inline void Decode(const char* src, uint64_t& offset, SvmOrHostPointerArgument& arg) {
  arg.Data.clear();
  Decode(src, offset, arg.Value);
  arg.InHostMemory = DecodeHasValue(src, offset);
  uint64_t count{};
  Decode(src, offset, count);
  DecodeElements(src, offset, arg.Data, count);
}

// KernelExecInfoArgument: whether there is a value, then Pointers as SvmPointerArrayArgument
// and the count and that many bytes of Data.

inline uint64_t GetSize(const KernelExecInfoArgument& arg) {
  return sizeof(uint8_t) +
         (arg.HasValue ? GetSize(arg.Pointers) + sizeof(uint64_t) + arg.Data.size() : 0);
}

inline void Encode(char* dest, uint64_t& offset, const KernelExecInfoArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (arg.HasValue) {
    Encode(dest, offset, arg.Pointers);
    Encode(dest, offset, static_cast<uint64_t>(arg.Data.size()));
    EncodeElements(dest, offset, arg.Data);
  }
}

inline void Decode(const char* src, uint64_t& offset, KernelExecInfoArgument& arg) {
  arg.Pointers = {};
  arg.Data.clear();
  arg.HasValue = DecodeHasValue(src, offset);
  if (arg.HasValue) {
    Decode(src, offset, arg.Pointers);
    uint64_t count{};
    Decode(src, offset, count);
    DecodeElements(src, offset, arg.Data, count);
  }
}

// BuildOptionsArgument: the options as ArrayArgument<char>, then the count of Directories and
// for each of them whether it has a value; one that has is followed by the count of its files
// and for each file the count and the characters of its name and the count and the bytes of
// its content.

inline uint64_t GetSize(const BuildOptionsArgument& arg) {
  uint64_t size = GetSize(static_cast<const ArrayArgument<char>&>(arg)) + sizeof(uint64_t);
  for (const IncludeDirectoryFiles& directory : arg.Directories) {
    size += sizeof(uint8_t);
    if (directory.HasValue) {
      size += sizeof(uint64_t);
      for (const IncludeFile& file : directory.Files) {
        size += 2 * sizeof(uint64_t) + file.Name.size() + file.Data.size();
      }
    }
  }
  return size;
}

inline void Encode(char* dest, uint64_t& offset, const BuildOptionsArgument& arg) {
  Encode(dest, offset, static_cast<const ArrayArgument<char>&>(arg));
  Encode(dest, offset, static_cast<uint64_t>(arg.Directories.size()));
  for (const IncludeDirectoryFiles& directory : arg.Directories) {
    EncodeHasValue(dest, offset, directory.HasValue);
    if (!directory.HasValue) {
      continue;
    }
    Encode(dest, offset, static_cast<uint64_t>(directory.Files.size()));
    for (const IncludeFile& file : directory.Files) {
      Encode(dest, offset, static_cast<uint64_t>(file.Name.size()));
      std::memcpy(dest + offset, file.Name.data(), file.Name.size());
      offset += file.Name.size();
      Encode(dest, offset, static_cast<uint64_t>(file.Data.size()));
      EncodeElements(dest, offset, file.Data);
    }
  }
}

inline void Decode(const char* src, uint64_t& offset, BuildOptionsArgument& arg) {
  Decode(src, offset, static_cast<ArrayArgument<char>&>(arg));
  arg.Replayed.reset();
  uint64_t directories{};
  Decode(src, offset, directories);
  arg.Directories.assign(
      ElementBytes(directories, sizeof(IncludeDirectoryFiles)) / sizeof(IncludeDirectoryFiles), {});
  for (IncludeDirectoryFiles& directory : arg.Directories) {
    directory.HasValue = DecodeHasValue(src, offset);
    if (!directory.HasValue) {
      continue;
    }
    uint64_t files{};
    Decode(src, offset, files);
    directory.Files.resize(ElementBytes(files, sizeof(IncludeFile)) / sizeof(IncludeFile));
    for (IncludeFile& file : directory.Files) {
      uint64_t count{};
      Decode(src, offset, count);
      file.Name.assign(src + offset, ElementBytes(count, sizeof(char)));
      offset += count;
      Decode(src, offset, count);
      DecodeElements(src, offset, file.Data, count);
    }
  }
}

// ImageFormatArgument: the channel order, then the data type, 32 bits each.

inline uint64_t GetSize(const ImageFormatArgument& arg) {
  return sizeof(uint8_t) + (arg.HasValue ? 2 * sizeof(uint32_t) : 0);
}

inline void Encode(char* dest, uint64_t& offset, const ImageFormatArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (!arg.HasValue) {
    return;
  }
  Encode(dest, offset, static_cast<uint32_t>(arg.Value.image_channel_order));
  Encode(dest, offset, static_cast<uint32_t>(arg.Value.image_channel_data_type));
}

inline void Decode(const char* src, uint64_t& offset, ImageFormatArgument& arg) {
  arg.Value = {};
  arg.HasValue = DecodeHasValue(src, offset);
  if (!arg.HasValue) {
    return;
  }
  uint32_t order{};
  uint32_t type{};
  Decode(src, offset, order);
  Decode(src, offset, type);
  arg.Value.image_channel_order = order;
  arg.Value.image_channel_data_type = type;
}

// ImageDescArgument: the image type, the six sizes, each 64 bits wide, the number of mip
// levels and of samples, then MemObjectKey.

inline uint64_t GetSize(const ImageDescArgument& arg) {
  return sizeof(uint8_t) +
         (arg.HasValue ? 3 * sizeof(uint32_t) + 6 * sizeof(uint64_t) + sizeof(GITSKey) : 0);
}

inline void Encode(char* dest, uint64_t& offset, const ImageDescArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (!arg.HasValue) {
    return;
  }
  const cl_image_desc& desc = arg.Value;
  Encode(dest, offset, static_cast<uint32_t>(desc.image_type));
  Encode(dest, offset, static_cast<uint64_t>(desc.image_width));
  Encode(dest, offset, static_cast<uint64_t>(desc.image_height));
  Encode(dest, offset, static_cast<uint64_t>(desc.image_depth));
  Encode(dest, offset, static_cast<uint64_t>(desc.image_array_size));
  Encode(dest, offset, static_cast<uint64_t>(desc.image_row_pitch));
  Encode(dest, offset, static_cast<uint64_t>(desc.image_slice_pitch));
  Encode(dest, offset, static_cast<uint32_t>(desc.num_mip_levels));
  Encode(dest, offset, static_cast<uint32_t>(desc.num_samples));
  Encode(dest, offset, arg.MemObjectKey);
}

inline void Decode(const char* src, uint64_t& offset, ImageDescArgument& arg) {
  arg.Value = {};
  arg.MemObjectKey = 0;
  arg.HasValue = DecodeHasValue(src, offset);
  if (!arg.HasValue) {
    return;
  }
  uint32_t type{};
  uint32_t mipLevels{};
  uint32_t samples{};
  uint64_t sizes[6]{};
  Decode(src, offset, type);
  for (uint64_t& size : sizes) {
    Decode(src, offset, size);
  }
  Decode(src, offset, mipLevels);
  Decode(src, offset, samples);
  Decode(src, offset, arg.MemObjectKey);
  cl_image_desc& desc = arg.Value;
  desc.image_type = type;
  desc.image_width = static_cast<size_t>(sizes[0]);
  desc.image_height = static_cast<size_t>(sizes[1]);
  desc.image_depth = static_cast<size_t>(sizes[2]);
  desc.image_array_size = static_cast<size_t>(sizes[3]);
  desc.image_row_pitch = static_cast<size_t>(sizes[4]);
  desc.image_slice_pitch = static_cast<size_t>(sizes[5]);
  desc.num_mip_levels = mipLevels;
  desc.num_samples = samples;
}

// BufferRegionArgument: the origin, then the size.

inline uint64_t GetSize(const BufferRegionArgument& arg) {
  return sizeof(uint8_t) + (arg.HasValue ? 2 * sizeof(uint64_t) : 0);
}

inline void Encode(char* dest, uint64_t& offset, const BufferRegionArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (!arg.HasValue) {
    return;
  }
  Encode(dest, offset, static_cast<uint64_t>(arg.Value.origin));
  Encode(dest, offset, static_cast<uint64_t>(arg.Value.size));
}

inline void Decode(const char* src, uint64_t& offset, BufferRegionArgument& arg) {
  arg.Value = {};
  arg.HasValue = DecodeHasValue(src, offset);
  if (!arg.HasValue) {
    return;
  }
  uint64_t origin{};
  uint64_t size{};
  Decode(src, offset, origin);
  Decode(src, offset, size);
  arg.Value.origin = static_cast<size_t>(origin);
  arg.Value.size = static_cast<size_t>(size);
}

// InfoQueryArgument: the content type and a count, then
//   Data: that many bytes,
//   Handles: that many keys,
//   ContextProperties: that many names and values, as in a ContextPropertiesArgument,
//   Pointers: nothing; the count is the number of pointers the command wrote,
//   Sizes, IntPtrs: that many numbers in 64 bits each.

// The numbers of the type T in `bytes`, each as a StreamT.
template <typename T, typename StreamT>
void EncodeElementsAs(char* dest, uint64_t& offset, const std::vector<uint8_t>& bytes) {
  for (size_t i = 0; i + sizeof(T) <= bytes.size(); i += sizeof(T)) {
    T element{};
    std::memcpy(&element, bytes.data() + i, sizeof(T));
    Encode(dest, offset, static_cast<StreamT>(element));
  }
}

template <typename T, typename StreamT>
void DecodeElementsAs(const char* src,
                      uint64_t& offset,
                      std::vector<uint8_t>& bytes,
                      uint64_t count) {
  bytes.resize(ElementBytes(count, sizeof(T)));
  for (size_t i = 0; i < bytes.size(); i += sizeof(T)) {
    StreamT wide{};
    Decode(src, offset, wide);
    const T element = static_cast<T>(wide);
    std::memcpy(bytes.data() + i, &element, sizeof(T));
  }
}

inline uint64_t GetSize(const InfoQueryArgument& arg) {
  uint64_t size = sizeof(uint8_t);
  if (arg.HasValue) {
    size += sizeof(uint8_t) + sizeof(uint64_t);
    switch (arg.ContentType) {
    case InfoQueryArgument::Content::Data:
      size += arg.Data.size();
      break;
    case InfoQueryArgument::Content::Handles:
      size += static_cast<uint64_t>(arg.Keys.size()) * sizeof(GITSKey);
      break;
    case InfoQueryArgument::Content::ContextProperties:
      size += (arg.Data.size() / sizeof(cl_context_properties)) * sizeof(int64_t);
      break;
    case InfoQueryArgument::Content::Pointers:
      break;
    case InfoQueryArgument::Content::Sizes:
      size += (arg.Data.size() / sizeof(size_t)) * sizeof(uint64_t);
      break;
    case InfoQueryArgument::Content::IntPtrs:
      size += (arg.Data.size() / sizeof(intptr_t)) * sizeof(int64_t);
      break;
    }
  }
  return size;
}

inline void Encode(char* dest, uint64_t& offset, const InfoQueryArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (!arg.HasValue) {
    return;
  }
  Encode(dest, offset, static_cast<uint8_t>(arg.ContentType));
  switch (arg.ContentType) {
  case InfoQueryArgument::Content::Data:
    Encode(dest, offset, static_cast<uint64_t>(arg.Data.size()));
    EncodeElements(dest, offset, arg.Data);
    break;
  case InfoQueryArgument::Content::Handles:
    Encode(dest, offset, static_cast<uint64_t>(arg.Keys.size()));
    EncodeElements(dest, offset, arg.Keys);
    break;
  case InfoQueryArgument::Content::ContextProperties:
    EncodeContextProperties(dest, offset, arg.GetElements<cl_context_properties>(), arg.KeyAt(0),
                            arg.KeyAt(1));
    break;
  case InfoQueryArgument::Content::Pointers:
    Encode(dest, offset, static_cast<uint64_t>(arg.Data.size() / sizeof(void*)));
    break;
  case InfoQueryArgument::Content::Sizes:
    Encode(dest, offset, static_cast<uint64_t>(arg.Data.size() / sizeof(size_t)));
    EncodeElementsAs<size_t, uint64_t>(dest, offset, arg.Data);
    break;
  case InfoQueryArgument::Content::IntPtrs:
    Encode(dest, offset, static_cast<uint64_t>(arg.Data.size() / sizeof(intptr_t)));
    EncodeElementsAs<intptr_t, int64_t>(dest, offset, arg.Data);
    break;
  }
}

inline void Decode(const char* src, uint64_t& offset, InfoQueryArgument& arg) {
  arg.Data.clear();
  arg.Keys.clear();
  arg.ContentType = InfoQueryArgument::Content::Data;
  arg.HasValue = DecodeHasValue(src, offset);
  if (!arg.HasValue) {
    return;
  }
  arg.ContentType = DecodeContentType(src, offset, InfoQueryArgument::Content::IntPtrs,
                                      "the value of an information query");
  uint64_t count{};
  Decode(src, offset, count);
  switch (arg.ContentType) {
  case InfoQueryArgument::Content::Data:
    DecodeElements(src, offset, arg.Data, count);
    break;
  case InfoQueryArgument::Content::Handles:
    DecodeElements(src, offset, arg.Keys, count);
    arg.Data.assign(ElementBytes(count, sizeof(void*)), uint8_t{0});
    break;
  case InfoQueryArgument::Content::ContextProperties: {
    DecodeElementsAs<cl_context_properties, int64_t>(src, offset, arg.Data, count);
    // The keys of the platform and of the OpenGL context, with zeros left in their places:
    // Keys holds the platform, and the OpenGL context after it if the list names one.
    std::vector<cl_context_properties> properties = arg.GetElements<cl_context_properties>();
    for (size_t i = 1; i < properties.size(); i += 2) {
      const size_t place = properties[i - 1] == CL_CONTEXT_PLATFORM ? 0
                           : properties[i - 1] == CL_GL_CONTEXT_KHR ? 1
                                                                    : SIZE_MAX;
      if (place == SIZE_MAX) {
        continue;
      }
      if (arg.Keys.size() <= place) {
        arg.Keys.resize(place + 1, 0);
      }
      arg.Keys[place] = static_cast<GITSKey>(properties[i]);
      properties[i] = 0;
      std::memcpy(arg.Data.data() + i * sizeof(properties[i]), &properties[i],
                  sizeof(properties[i]));
    }
    break;
  }
  case InfoQueryArgument::Content::Pointers:
    arg.Data.assign(ElementBytes(count, sizeof(void*)), uint8_t{0});
    break;
  case InfoQueryArgument::Content::Sizes:
    DecodeElementsAs<size_t, uint64_t>(src, offset, arg.Data, count);
    break;
  case InfoQueryArgument::Content::IntPtrs:
    DecodeElementsAs<intptr_t, int64_t>(src, offset, arg.Data, count);
    break;
  }
}

// KernelArgValueArgument: the content type, then
//   Data: the count and that many bytes,
//   MemObject, Sampler: the key.

inline uint64_t GetSize(const KernelArgValueArgument& arg) {
  uint64_t size = sizeof(uint8_t);
  if (arg.HasValue) {
    size += sizeof(uint8_t) + sizeof(uint64_t);
    if (arg.ContentType == KernelArgValueArgument::Content::Data) {
      size += arg.Data.size();
    }
  }
  return size;
}

inline void Encode(char* dest, uint64_t& offset, const KernelArgValueArgument& arg) {
  EncodeHasValue(dest, offset, arg.HasValue);
  if (!arg.HasValue) {
    return;
  }
  Encode(dest, offset, static_cast<uint8_t>(arg.ContentType));
  if (arg.ContentType == KernelArgValueArgument::Content::Data) {
    Encode(dest, offset, static_cast<uint64_t>(arg.Data.size()));
    EncodeElements(dest, offset, arg.Data);
  } else {
    Encode(dest, offset, arg.Key);
  }
}

inline void Decode(const char* src, uint64_t& offset, KernelArgValueArgument& arg) {
  arg.Data.clear();
  arg.Key = 0;
  arg.ContentType = KernelArgValueArgument::Content::Data;
  arg.HasValue = DecodeHasValue(src, offset);
  if (!arg.HasValue) {
    return;
  }
  arg.ContentType = DecodeContentType(src, offset, KernelArgValueArgument::Content::Sampler,
                                      "the value of a kernel argument");
  if (arg.ContentType == KernelArgValueArgument::Content::Data) {
    uint64_t count{};
    Decode(src, offset, count);
    DecodeElements(src, offset, arg.Data, count);
  } else {
    Decode(src, offset, arg.Key);
    arg.Data.assign(sizeof(void*), uint8_t{0});
  }
}

} // namespace gits::opencl

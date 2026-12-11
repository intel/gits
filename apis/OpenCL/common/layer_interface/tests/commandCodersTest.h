// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "argumentCoders.h"
#include "arguments.h"
#include "command.h"
#include "commandSerializer.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <type_traits>
#include <vector>

// Test data for the coders of the OpenCL commands and the comparison of what was decoded
// with what was encoded. The test needs no OpenCL driver: it fills command objects with
// reproducible pseudo-random arguments.

namespace gits::opencl {

// Whether a decoded argument holds what the stream keeps of the encoded one. A handle or
// pointer of the process that encoded is not in the stream, so it does not come back.

template <typename T>
bool Equal(const Argument<T>& a, const Argument<T>& b) {
  return std::memcmp(&a.Value, &b.Value, sizeof(T)) == 0;
}

template <typename T>
bool Equal(const HandleArgument<T>& a, const HandleArgument<T>& b) {
  return a.Key == b.Key && b.Value == T{};
}

template <typename T>
bool Equal(const ArrayArgument<T>& a, const ArrayArgument<T>& b) {
  return a.HasValue == b.HasValue && a.Data == b.Data;
}

template <typename T>
bool Equal(const HandleArrayArgument<T>& a, const HandleArrayArgument<T>& b) {
  return a.HasValue == b.HasValue && a.Key == b.Key && b.Value.size() == b.Key.size() &&
         std::all_of(b.Value.begin(), b.Value.end(), [](T value) { return value == T{}; });
}

template <typename T>
bool Equal(const ArrayOfArrays<T>& a, const ArrayOfArrays<T>& b) {
  if (a.HasValue != b.HasValue || a.Value.size() != b.Value.size()) {
    return false;
  }
  for (size_t i = 0; i < a.Value.size(); ++i) {
    if (!Equal(a.Value[i], b.Value[i])) {
      return false;
    }
  }
  return true;
}

inline bool Equal(const ProgramBinariesArgument& a, const ProgramBinariesArgument& b) {
  return Equal(static_cast<const ArrayOfArrays<uint8_t>&>(a),
               static_cast<const ArrayOfArrays<uint8_t>&>(b)) &&
         a.SourcePrograms == b.SourcePrograms && a.SourceIndices == b.SourceIndices &&
         b.Replaced == std::vector<bool>(b.Value.size(), false);
}

template <typename T>
bool Equal(const GlObjectArgument<T>& a, const GlObjectArgument<T>& b) {
  return a.Key == b.Key && b.Value == T{};
}

// The list `encoded` with zeros in the places of the platform and of the OpenGL context,
// which is how a decoded list holds them.
inline std::vector<cl_context_properties> WithoutPlatform(
    std::vector<cl_context_properties> encoded) {
  for (size_t i = 1; i < encoded.size(); i += 2) {
    if (encoded[i - 1] == CL_CONTEXT_PLATFORM || encoded[i - 1] == CL_GL_CONTEXT_KHR) {
      encoded[i] = 0;
    }
  }
  return encoded;
}

inline bool Equal(const ContextPropertiesArgument& a, const ContextPropertiesArgument& b) {
  return a.HasValue == b.HasValue && a.PlatformKey == b.PlatformKey &&
         a.GlContextKey == b.GlContextKey && WithoutPlatform(a.Value) == b.Value &&
         b.GetPlatform() == nullptr && b.Replayed.empty();
}

inline bool Equal(const DevicePartitionPropertiesArgument& a,
                  const DevicePartitionPropertiesArgument& b) {
  return a.HasValue == b.HasValue && a.Value == b.Value;
}

// The decoded list holds the keys in the places of the devices and of the handles, and zero in
// those of the handles a stream cannot hold.
template <typename Kind>
bool Equal(const PropertiesArgument<Kind>& a, const PropertiesArgument<Kind>& b) {
  std::vector<typename Kind::Type> withKeys = a.Value;
  const std::vector<size_t> devices = a.DevicePlaces();
  for (size_t i = 0; i < devices.size() && i < a.DeviceKeys.size(); ++i) {
    withKeys[devices[i]] = a.DeviceKeys[i];
  }
  const std::vector<size_t> handles = a.HandlePlaces();
  for (size_t i = 0; i < handles.size() && i < a.ExportKeys.size(); ++i) {
    withKeys[handles[i]] = a.ExportKeys[i];
  }
  for (const size_t place : a.Places(PropertyValue::UnsupportedHandle)) {
    withKeys[place] = 0;
  }
  return a.HasValue == b.HasValue && a.DeviceKeys == b.DeviceKeys && a.ExportKeys == b.ExportKeys &&
         withKeys == b.Value;
}

inline bool Equal(const ExportedHandleArgument& a, const ExportedHandleArgument& b) {
  return a.HasValue == b.HasValue && a.Size == (a.HasValue ? b.Size : 0) && b.Value == nullptr;
}

inline bool Equal(const MappedPointerArgument& a, const MappedPointerArgument& b) {
  return a.Value == b.Value && a.HasData == b.HasData && a.Data == b.Data;
}

inline bool Equal(const SvmPointerArgument& a, const SvmPointerArgument& b) {
  return a.Value == b.Value;
}

inline bool Equal(const SvmPointerArrayArgument& a, const SvmPointerArrayArgument& b) {
  return a.HasValue == b.HasValue && a.Value == b.Value;
}

inline bool Equal(const SvmOrHostPointerArgument& a, const SvmOrHostPointerArgument& b) {
  return a.Value == b.Value && a.InHostMemory == b.InHostMemory && a.Data == b.Data;
}

inline bool Equal(const KernelExecInfoArgument& a, const KernelExecInfoArgument& b) {
  return a.HasValue == b.HasValue && Equal(a.Pointers, b.Pointers) && a.Data == b.Data;
}

inline bool Equal(const BuildOptionsArgument& a, const BuildOptionsArgument& b) {
  if (!Equal(static_cast<const ArrayArgument<char>&>(a), b) ||
      a.Directories.size() != b.Directories.size()) {
    return false;
  }
  for (size_t i = 0; i < a.Directories.size(); ++i) {
    const IncludeDirectoryFiles& x = a.Directories[i];
    const IncludeDirectoryFiles& y = b.Directories[i];
    if (x.HasValue != y.HasValue || x.Files.size() != y.Files.size()) {
      return false;
    }
    for (size_t file = 0; file < x.Files.size(); ++file) {
      if (x.Files[file].Name != y.Files[file].Name || x.Files[file].Data != y.Files[file].Data) {
        return false;
      }
    }
  }
  return true;
}

inline bool Equal(const BufferRegionArgument& a, const BufferRegionArgument& b) {
  return a.HasValue == b.HasValue && a.Value.origin == b.Value.origin &&
         a.Value.size == b.Value.size;
}

inline bool Equal(const ImageFormatArgument& a, const ImageFormatArgument& b) {
  return a.HasValue == b.HasValue && a.Value == b.Value;
}

inline bool Equal(const ImageDescArgument& a, const ImageDescArgument& b) {
  return a.HasValue == b.HasValue && a.MemObjectKey == b.MemObjectKey &&
         a.Value.image_type == b.Value.image_type && a.Value.image_width == b.Value.image_width &&
         a.Value.image_height == b.Value.image_height &&
         a.Value.image_depth == b.Value.image_depth &&
         a.Value.image_array_size == b.Value.image_array_size &&
         a.Value.image_row_pitch == b.Value.image_row_pitch &&
         a.Value.image_slice_pitch == b.Value.image_slice_pitch &&
         a.Value.num_mip_levels == b.Value.num_mip_levels &&
         a.Value.num_samples == b.Value.num_samples && b.Value.buffer == nullptr;
}

inline bool Equal(const InfoQueryArgument& a, const InfoQueryArgument& b) {
  if (a.HasValue != b.HasValue || a.ContentType != b.ContentType) {
    return false;
  }
  switch (a.ContentType) {
  case InfoQueryArgument::Content::Data:
    return a.Data == b.Data && b.Keys.empty();
  case InfoQueryArgument::Content::Handles:
    return a.Keys == b.Keys && b.Data.size() == b.Keys.size() * sizeof(void*);
  case InfoQueryArgument::Content::ContextProperties: {
    std::vector<cl_context_properties> encoded(a.Data.size() / sizeof(cl_context_properties));
    std::vector<cl_context_properties> decoded(b.Data.size() / sizeof(cl_context_properties));
    if (encoded.size() != decoded.size() || b.Data.size() % sizeof(cl_context_properties)) {
      return false;
    }
    if (!encoded.empty()) {
      std::memcpy(encoded.data(), a.Data.data(), encoded.size() * sizeof(encoded[0]));
      std::memcpy(decoded.data(), b.Data.data(), decoded.size() * sizeof(decoded[0]));
    }
    return a.Keys == b.Keys && WithoutPlatform(encoded) == decoded;
  }
  case InfoQueryArgument::Content::Pointers:
    return a.Data.size() == b.Data.size() && b.Keys.empty();
  case InfoQueryArgument::Content::Sizes:
  case InfoQueryArgument::Content::IntPtrs:
    return a.Data == b.Data && b.Keys.empty();
  }
  return false;
}

inline bool Equal(const KernelArgValueArgument& a, const KernelArgValueArgument& b) {
  if (a.HasValue != b.HasValue || a.ContentType != b.ContentType) {
    return false;
  }
  if (a.ContentType == KernelArgValueArgument::Content::Data) {
    return a.Data == b.Data && b.Key == 0;
  }
  return a.Key == b.Key;
}

class CoderTest {
public:
  explicit CoderTest(uint64_t seed) : m_Random(seed) {}

  unsigned Failures() const {
    return m_Failures;
  }

  void Check(const char* test, const char* what, bool passed) {
    if (!passed) {
      ++m_Failures;
      std::cout << "FAILED " << test << ": " << what << std::endl;
    }
  }

  uint64_t Next() {
    return m_Random();
  }

  // Number of elements of an array: often none, sometimes many.
  size_t Count() {
    const uint64_t pick = Next() % 8;
    return pick < 2 ? 0 : pick < 7 ? static_cast<size_t>(pick) : static_cast<size_t>(Next() % 300);
  }

  bool Present() {
    return Next() % 4 != 0;
  }

  template <typename T>
  T Number() {
    T value{};
    const uint64_t bits = Next();
    std::memcpy(&value, &bits, std::min(sizeof(T), sizeof(bits)));
    return value;
  }

  // A handle that is never null.
  template <typename T>
  T Handle() {
    return reinterpret_cast<T>(static_cast<uintptr_t>(Next() | 1));
  }

  void Fill(Command& command) {
    command.m_Key = Next();
    command.m_ThreadId = Number<uint32_t>();
  }

  template <typename T>
  void Fill(Argument<T>& arg) {
    arg.Value = Number<T>();
  }

  template <typename T>
  void Fill(HandleArgument<T>& arg) {
    if (Present()) {
      arg.Value = Handle<T>();
      arg.Key = Next();
    }
  }

  template <typename T>
  void Fill(ArrayArgument<T>& arg) {
    if (Present()) {
      arg.HasValue = true;
      arg.Data.resize(Count());
      for (T& element : arg.Data) {
        element = Number<T>();
      }
    }
  }

  template <typename T>
  void Fill(HandleArrayArgument<T>& arg) {
    if (Present()) {
      arg.HasValue = true;
      const size_t count = Count();
      for (size_t i = 0; i < count; ++i) {
        arg.Value.push_back(Handle<T>());
        arg.Key.push_back(Next());
      }
    }
  }

  template <typename T>
  void Fill(ArrayOfArrays<T>& arg) {
    if (Present()) {
      arg.HasValue = true;
      arg.Value.resize(Count());
      for (ArrayArgument<T>& element : arg.Value) {
        Fill(element);
      }
    }
  }

  // Binaries of which some came from a program and the others from none.
  void Fill(ProgramBinariesArgument& arg) {
    Fill(static_cast<ArrayOfArrays<uint8_t>&>(arg));
    for (size_t i = 0; i < arg.Value.size(); ++i) {
      const bool linked = Present();
      arg.SourcePrograms.push_back(linked ? Next() | 1 : 0);
      arg.SourceIndices.push_back(linked ? Number<uint32_t>() : 0);
    }
  }

  template <typename T>
  void Fill(GlObjectArgument<T>& arg) {
    if (Present()) {
      if constexpr (std::is_pointer_v<T>) {
        arg.Value = Handle<T>();
      } else {
        arg.Value = Number<T>();
      }
      arg.Key = Next();
    }
  }

  // The keys a list of context properties holds, and whether it names their objects.
  struct ContextPropertyKeys {
    GITSKey Platform{};
    GITSKey GlContext{};
    bool HasPlatform{false};
    bool HasGlContext{false};
  };

  // Names and values with the terminating name, a platform and an OpenGL context among them
  // or not, and a device context of WGL, which the stream holds as it is.
  std::vector<cl_context_properties> ContextProperties(ContextPropertyKeys& keys) {
    std::vector<cl_context_properties> properties;
    const size_t count = Next() % 5;
    const size_t platformIndex = Next() % 5;
    const size_t glContextIndex = Next() % 5;
    for (size_t i = 0; i < count; ++i) {
      if (i == platformIndex) {
        properties.push_back(CL_CONTEXT_PLATFORM);
        properties.push_back(static_cast<cl_context_properties>(Next() | 1));
        keys.Platform = Next();
        keys.HasPlatform = true;
      } else if (i == glContextIndex) {
        properties.push_back(CL_GL_CONTEXT_KHR);
        properties.push_back(static_cast<cl_context_properties>(Next() | 1));
        keys.GlContext = Next();
        keys.HasGlContext = true;
      } else if (Present()) {
        properties.push_back(CL_CONTEXT_INTEROP_USER_SYNC);
        properties.push_back(static_cast<cl_context_properties>(Next() % 2));
      } else {
        properties.push_back(CL_WGL_HDC_KHR);
        properties.push_back(static_cast<cl_context_properties>(Next()));
      }
    }
    properties.push_back(0);
    return properties;
  }

  void Fill(ContextPropertiesArgument& arg) {
    if (Present()) {
      arg.HasValue = true;
      ContextPropertyKeys keys;
      arg.Value = ContextProperties(keys);
      arg.PlatformKey = keys.Platform;
      arg.GlContextKey = keys.GlContext;
    }
  }

  // A partition type with its value, or with its list of counts, and the terminating zero.
  void Fill(DevicePartitionPropertiesArgument& arg) {
    if (!Present()) {
      return;
    }
    arg.HasValue = true;
    switch (Next() % 3) {
    case 0:
      arg.Value = {CL_DEVICE_PARTITION_EQUALLY, static_cast<cl_device_partition_property>(Next())};
      break;
    case 1: {
      arg.Value = {CL_DEVICE_PARTITION_BY_COUNTS};
      const size_t counts = Next() % 4;
      for (size_t i = 0; i < counts; ++i) {
        arg.Value.push_back(static_cast<cl_device_partition_property>(Next() | 1));
      }
      arg.Value.push_back(CL_DEVICE_PARTITION_BY_COUNTS_LIST_END);
      break;
    }
    default:
      arg.Value = {CL_DEVICE_PARTITION_BY_AFFINITY_DOMAIN,
                   static_cast<cl_device_partition_property>(Next() % 64)};
      break;
    }
    arg.Value.push_back(0);
  }

  // Names and values with the terminating name: devices, a list of devices, a number, a handle
  // Vulkan exported, or a handle a stream cannot hold.
  void Fill(MemPropertiesArgument& arg) {
    if (!Present()) {
      return;
    }
    arg.HasValue = true;
    const size_t count = Next() % 5;
    for (size_t i = 0; i < count; ++i) {
      switch (Next() % 5) {
      case 3:
        arg.Value.push_back(Present() ? CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR
                                      : CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KMT_KHR);
        arg.Value.push_back(Next());
        arg.ExportKeys.push_back(Next());
        break;
      case 4:
        arg.Value.push_back(CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_FD_KHR);
        arg.Value.push_back(Next());
        break;
      case 0:
        arg.Value.push_back(CL_MEM_DEVICE_ID_INTEL);
        arg.Value.push_back(Next() | 1);
        arg.DeviceKeys.push_back(Next());
        break;
      case 1: {
        arg.Value.push_back(CL_MEM_DEVICE_HANDLE_LIST_KHR);
        const size_t devices = Next() % 3;
        for (size_t device = 0; device < devices; ++device) {
          // A device of a list is not null, so its key is not 0.
          arg.Value.push_back(Next() | 1);
          arg.DeviceKeys.push_back(Next() | 1);
        }
        arg.Value.push_back(CL_MEM_DEVICE_HANDLE_LIST_END_KHR);
        break;
      }
      default:
        arg.Value.push_back(CL_MEM_ALLOC_FLAGS_INTEL);
        arg.Value.push_back(Next() % 8);
        break;
      }
    }
    arg.Value.push_back(0);
  }

  // Names and values with the terminating name: a list of devices, a list of handle types, a
  // number, a handle Vulkan exported, or a handle a stream cannot hold.
  void Fill(SemaphorePropertiesArgument& arg) {
    if (!Present()) {
      return;
    }
    arg.HasValue = true;
    const size_t count = Next() % 5;
    for (size_t i = 0; i < count; ++i) {
      switch (Next() % 5) {
      case 0: {
        arg.Value.push_back(CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR);
        const size_t devices = Next() % 3;
        for (size_t device = 0; device < devices; ++device) {
          arg.Value.push_back(Next() | 1);
          arg.DeviceKeys.push_back(Next() | 1);
        }
        arg.Value.push_back(CL_SEMAPHORE_DEVICE_HANDLE_LIST_END_KHR);
        break;
      }
      case 1:
        arg.Value.push_back(CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR);
        arg.Value.push_back(CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR);
        arg.Value.push_back(CL_SEMAPHORE_EXPORT_HANDLE_TYPES_LIST_END_KHR);
        break;
      case 2:
        arg.Value.push_back(Present() ? CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR
                                      : CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT_KHR);
        arg.Value.push_back(Next());
        arg.ExportKeys.push_back(Next());
        break;
      case 3:
        arg.Value.push_back(CL_SEMAPHORE_HANDLE_SYNC_FD_KHR);
        arg.Value.push_back(Next());
        break;
      default:
        arg.Value.push_back(CL_SEMAPHORE_TYPE_KHR);
        arg.Value.push_back(CL_SEMAPHORE_TYPE_BINARY_KHR);
        break;
      }
    }
    arg.Value.push_back(0);
  }

  void Fill(ExportedHandleArgument& arg) {
    if (Present()) {
      arg.HasValue = true;
      arg.Size = static_cast<size_t>(Next() % 16);
    }
  }

  void Fill(MappedPointerArgument& arg) {
    arg.Value = Next();
    if (Present()) {
      arg.HasData = true;
      arg.Data.resize(Count());
      for (uint8_t& byte : arg.Data) {
        byte = Number<uint8_t>();
      }
    }
  }

  void Fill(SvmPointerArgument& arg) {
    arg.Value = Next();
  }

  void Fill(SvmPointerArrayArgument& arg) {
    if (Present()) {
      arg.HasValue = true;
      arg.Value.resize(Count());
      for (uint64_t& address : arg.Value) {
        address = Next();
      }
    }
  }

  void Fill(SvmOrHostPointerArgument& arg) {
    arg.Value = Next();
    if (Present()) {
      arg.InHostMemory = true;
      arg.Data.resize(Count());
      for (uint8_t& byte : arg.Data) {
        byte = Number<uint8_t>();
      }
    }
  }

  void Fill(KernelExecInfoArgument& arg) {
    if (Present()) {
      arg.HasValue = true;
      Fill(arg.Pointers);
      if (!arg.Pointers.HasValue) {
        arg.Data.resize(Count());
        for (uint8_t& byte : arg.Data) {
          byte = Number<uint8_t>();
        }
      }
    }
  }

  void Fill(BuildOptionsArgument& arg) {
    Fill(static_cast<ArrayArgument<char>&>(arg));
    arg.Directories.resize(Next() % 3);
    for (IncludeDirectoryFiles& directory : arg.Directories) {
      if (!Present()) {
        continue;
      }
      directory.HasValue = true;
      directory.Files.resize(Next() % 3);
      for (IncludeFile& file : directory.Files) {
        file.Name.resize(Count());
        for (char& character : file.Name) {
          character = Number<char>();
        }
        file.Data.resize(Count());
        for (uint8_t& byte : file.Data) {
          byte = Number<uint8_t>();
        }
      }
    }
  }

  void Fill(BufferRegionArgument& arg) {
    if (Present()) {
      arg.HasValue = true;
      arg.Value.origin = Number<size_t>();
      arg.Value.size = Number<size_t>();
    }
  }

  void Fill(ImageFormatArgument& arg) {
    if (Present()) {
      arg.HasValue = true;
      arg.Value.image_channel_order = Number<uint32_t>();
      arg.Value.image_channel_data_type = Number<uint32_t>();
    }
  }

  void Fill(ImageDescArgument& arg) {
    if (Present()) {
      arg.HasValue = true;
      cl_image_desc& desc = arg.Value;
      desc.image_type = Number<uint32_t>();
      desc.image_width = Number<size_t>();
      desc.image_height = Number<size_t>();
      desc.image_depth = Number<size_t>();
      desc.image_array_size = Number<size_t>();
      desc.image_row_pitch = Number<size_t>();
      desc.image_slice_pitch = Number<size_t>();
      desc.num_mip_levels = Number<uint32_t>();
      desc.num_samples = Number<uint32_t>();
      arg.MemObjectKey = Next();
    }
  }

  void Fill(InfoQueryArgument& arg) {
    if (!Present()) {
      return;
    }
    arg.HasValue = true;
    arg.ContentType = static_cast<InfoQueryArgument::Content>(Next() % 6);
    switch (arg.ContentType) {
    case InfoQueryArgument::Content::Data:
      arg.Data.resize(Count());
      for (uint8_t& byte : arg.Data) {
        byte = Number<uint8_t>();
      }
      break;
    case InfoQueryArgument::Content::Pointers:
    case InfoQueryArgument::Content::Sizes:
    case InfoQueryArgument::Content::IntPtrs:
      // Whole elements, each as wide as a pointer.
      arg.Data.resize(Count() * sizeof(void*));
      for (uint8_t& byte : arg.Data) {
        byte = Number<uint8_t>();
      }
      break;
    case InfoQueryArgument::Content::Handles: {
      const size_t count = Count();
      for (size_t i = 0; i < count; ++i) {
        arg.Keys.push_back(Next());
      }
      arg.Data.resize(count * sizeof(void*));
      for (uint8_t& byte : arg.Data) {
        byte = Number<uint8_t>();
      }
      break;
    }
    case InfoQueryArgument::Content::ContextProperties: {
      ContextPropertyKeys keys;
      const std::vector<cl_context_properties> properties = ContextProperties(keys);
      arg.Data.resize(properties.size() * sizeof(properties[0]));
      std::memcpy(arg.Data.data(), properties.data(), arg.Data.size());
      // As the recorder keeps them: the platform, and the OpenGL context after it.
      if (keys.HasPlatform || keys.HasGlContext) {
        arg.Keys.push_back(keys.Platform);
      }
      if (keys.HasGlContext) {
        arg.Keys.push_back(keys.GlContext);
      }
      break;
    }
    }
  }

  void Fill(KernelArgValueArgument& arg) {
    if (!Present()) {
      return;
    }
    arg.HasValue = true;
    arg.ContentType = static_cast<KernelArgValueArgument::Content>(Next() % 3);
    if (arg.ContentType == KernelArgValueArgument::Content::Data) {
      arg.Data.resize(Count());
    } else {
      arg.Data.resize(sizeof(void*));
      arg.Key = Next();
    }
    for (uint8_t& byte : arg.Data) {
      byte = Number<uint8_t>();
    }
  }

  // Encodes `command`, decodes the result into `decoded` and encodes that again. Checks
  // the size, that no byte beyond it is written, that both encodings are the same, and
  // that `serializer`, made from `command`, holds the same bytes under the identifier `id`.
  template <typename CommandT>
  void RoundTrip(const char* name,
                 CommandId id,
                 const CommandT& command,
                 CommandT& decoded,
                 const stream::CommandSerializer& serializer) {
    constexpr char GUARD = 0x5A;
    constexpr size_t GUARD_SIZE = 16;
    const size_t size = static_cast<size_t>(GetSize(command));
    std::vector<char> encoded(size + GUARD_SIZE, GUARD);
    Encode(command, encoded.data());
    Check(name, "bytes written beyond the size",
          std::all_of(encoded.begin() + size, encoded.end(), [](char c) { return c == GUARD; }));

    Decode(encoded.data(), decoded);
    Check(name, "identifier", command.GetId() == id && decoded.GetId() == id);
    Check(name, "key", decoded.m_Key == command.m_Key);
    Check(name, "thread", decoded.m_ThreadId == command.m_ThreadId);

    const size_t decodedSize = static_cast<size_t>(GetSize(decoded));
    Check(name, "size of what was decoded", decodedSize == size);
    std::vector<char> encodedAgain(decodedSize + GUARD_SIZE, GUARD);
    Encode(decoded, encodedAgain.data());
    Check(name, "second encoding differs", encodedAgain == encoded);

    Check(name, "serializer",
          serializer.Id() == static_cast<unsigned>(id) && serializer.Size() == size &&
              (size == 0 || std::memcmp(serializer.Data(), encoded.data(), size) == 0));
  }

private:
  std::mt19937_64 m_Random;
  unsigned m_Failures{};
};

// Runs one round trip of every command enabled for capture and returns their number.
unsigned RunCommandRoundTrips(CoderTest& test);

} // namespace gits::opencl

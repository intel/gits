// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"
#include "contextProperties.h"
#include "memProperties.h"
#include "imageSize.h"
#include "semaphoreProperties.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

// A pixel format is a pair of numbers; the stream holds an array of them as they are.
inline bool operator==(const cl_image_format& a, const cl_image_format& b) {
  return a.image_channel_order == b.image_channel_order &&
         a.image_channel_data_type == b.image_channel_data_type;
}

namespace gits::opencl {

// Identifies an OpenCL object in a stream. The handle of an object differs from run to run,
// its key does not. Zero is the key of a null handle.
typedef uint64_t GITSKey;

// A number: an integer, a floating point value, a set of flags. T is the type a stream
// holds it in, which for a size_t and for the other types as wide as a pointer is a
// type of 64 bits (see argumentCoders.h).
template <typename T>
struct Argument {
  T Value{};
  Argument() {}
  Argument(T v) : Value(v) {}
};

// An object. Value is its handle in this process; the stream holds Key.
template <typename T>
struct HandleArgument {
  T Value{};
  GITSKey Key{};
  HandleArgument() {}
  HandleArgument(T v) : Value(v) {}
};

// Selects the constructor for a string that ends with a null character.
struct NullTerminatedTag {};
inline constexpr NullTerminatedTag NullTerminated{};

// Selects the constructor for a list of names and values that ends with the name zero.
struct ZeroTerminatedListTag {};
inline constexpr ZeroTerminatedListTag ZeroTerminatedList{};

// The numbers or bytes a pointer points to, as a copy. HasValue tells a null pointer from
// a pointer to no elements.
template <typename T>
struct ArrayArgument {
  std::vector<T> Data{};
  bool HasValue{false};

  ArrayArgument() {}

  // For what the command reads: copies it before the driver is called.
  ArrayArgument(const T* v, size_t count) {
    Capture(v, count);
  }

  // The terminator is part of the copy.
  ArrayArgument(const T* v, NullTerminatedTag) {
    CaptureTerminated(v, 1);
  }

  // The terminating name is part of the copy.
  ArrayArgument(const T* v, ZeroTerminatedListTag) {
    CaptureTerminated(v, 2);
  }

  // For what the command writes: copies it after the driver returned.
  void Capture(const T* v, size_t count) {
    if (v) {
      HasValue = true;
      Data.assign(v, v + count);
    }
  }

private:
  // Copies the elements up to and including the first zero among every `step`th element.
  void CaptureTerminated(const T* v, size_t step) {
    if (v) {
      const T* end = v;
      while (!(*end == T{})) {
        end += step;
      }
      Capture(v, static_cast<size_t>(end - v) + 1);
    }
  }
};

// The objects a pointer points to. Value holds their handles in this process; the stream
// holds Key, which has an element for each handle.
template <typename T>
struct HandleArrayArgument {
  std::vector<T> Value{};
  std::vector<GITSKey> Key{};
  bool HasValue{false};

  HandleArrayArgument() {}

  // For the objects the command reads.
  HandleArrayArgument(const T* v, size_t count) {
    Capture(v, count);
  }

  // For the objects the command writes: copies them after the driver returned.
  void Capture(const T* v, size_t count) {
    if (v) {
      HasValue = true;
      Value.assign(v, v + count);
      Key.assign(count, GITSKey{0});
    }
  }
};

// An array of pointers to arrays, such as the strings of a program source or its binaries.
// A string is held without its terminator, whether the application gave its length or
// terminated it.
template <typename T>
struct ArrayOfArrays {
  std::vector<ArrayArgument<T>> Value{};
  bool HasValue{false};
  // The addresses of the arrays, which the player builds to pass them to a command.
  std::vector<const T*> Pointers{};

  ArrayOfArrays() {}

  // Strings that end with a null character, such as the names of headers. Each one is held
  // with its terminator, so that it can be passed on as it is.
  template <typename U = T, typename = std::enable_if_t<std::is_same_v<U, char>>>
  ArrayOfArrays(const T* const* v, size_t count) {
    if (!v) {
      return;
    }
    HasValue = true;
    Value.resize(count);
    for (size_t i = 0; i < count; ++i) {
      if (v[i]) {
        Value[i] = ArrayArgument<T>(v[i], NullTerminated);
      }
    }
  }

  // `lengths` may be null, and a length may be zero: a string ends at its terminator then,
  // and any other array is empty.
  ArrayOfArrays(const T* const* v, size_t count, const size_t* lengths) {
    if (!v) {
      return;
    }
    HasValue = true;
    Value.resize(count);
    for (size_t i = 0; i < count; ++i) {
      if (!v[i]) {
        continue;
      }
      size_t length = lengths ? lengths[i] : 0;
      if constexpr (std::is_same_v<T, char>) {
        if (length == 0) {
          while (v[i][length] != '\0') {
            ++length;
          }
        }
      }
      Value[i].Capture(v[i], length);
    }
  }
};

// The binaries a program is created from. A binary is specific to the device and the driver
// that built it. One that has the bytes clGetProgramInfo returned for a program of the stream
// (CL_PROGRAM_BINARIES) names that program and the place of the binary among those of its
// devices: the player passes the binary the replay built for that program in its place.
struct ProgramBinariesArgument : ArrayOfArrays<uint8_t> {
  using ArrayOfArrays<uint8_t>::ArrayOfArrays;

  // For the binaries of the devices `devices`, one for each.
  ProgramBinariesArgument(const uint8_t* const* v,
                          size_t count,
                          const size_t* lengths,
                          const cl_device_id* devices)
      : ArrayOfArrays<uint8_t>(v, count, lengths) {
    if (devices != nullptr) {
      Devices.assign(devices, devices + count);
    }
  }

  // For each binary, the program it came from, or 0 for one of no program of the stream.
  std::vector<GITSKey> SourcePrograms{};
  std::vector<uint32_t> SourceIndices{};
  // Whether the player passes the binary of the replay in the place of each recorded one;
  // not part of the stream.
  std::vector<bool> Replaced{};
  // The device of each binary, by which the recorder tells which of the devices with the same
  // binary it came from; not part of the stream, whose device_list holds them.
  std::vector<cl_device_id> Devices{};
};

// The value of a pointer that is not read through when the command is called: one that the
// application gets back in a callback, a callback itself, or memory the command fills after
// it returned. It identifies the memory or the function in the process that recorded the
// stream and has no meaning in another.
typedef Argument<uint64_t> PointerArgument;

// An object of OpenGL that the OpenCL context of the command shares: the name of a buffer, a
// texture or a renderbuffer, or the handle of a sync object (see stream::CrossApiObjectRegistry).
// Value is the name or handle in this process; the stream holds Key, the key the OpenGL backend
// gave the object, which is 0 for an object it did not record.
template <typename T>
struct GlObjectArgument {
  T Value{};
  GITSKey Key{};
  GlObjectArgument() {}
  GlObjectArgument(T v) : Value(v) {}
};

// The properties of a context: names and values, ended by the name zero. The value of
// CL_CONTEXT_PLATFORM is a platform, that of CL_GL_CONTEXT_KHR an OpenGL context; the stream
// holds PlatformKey and GlContextKey, the key the OpenGL backend gave the context, in their
// places.
struct ContextPropertiesArgument {
  std::vector<cl_context_properties> Value{};
  GITSKey PlatformKey{};
  GITSKey GlContextKey{};
  bool HasValue{false};
  // The properties the player passes, with the objects of the replay; not part of the stream.
  std::vector<cl_context_properties> Replayed{};

  ContextPropertiesArgument() {}

  explicit ContextPropertiesArgument(const cl_context_properties* v) {
    if (v) {
      HasValue = true;
      const cl_context_properties* end = v;
      while (*end != 0) {
        end += 2;
      }
      Value.assign(v, end + 1);
    }
  }

  // The platform of the list, or null if it names none.
  cl_platform_id GetPlatform() const {
    return PlatformOfContextProperties(Value.data(), Value.size());
  }
};

// The kinds of partition properties PartitionPropertiesArgument holds: those of
// clCreateSubDevices and those of clCreateSubDevicesEXT (cl_ext_device_fission), which have
// other types, values and list ends.
struct DevicePartition {
  using Type = cl_device_partition_property;
  static constexpr Type Equally = CL_DEVICE_PARTITION_EQUALLY;
  static constexpr Type ByCounts = CL_DEVICE_PARTITION_BY_COUNTS;
  static constexpr Type CountsEnd = CL_DEVICE_PARTITION_BY_COUNTS_LIST_END;
  static constexpr Type ByAffinityDomain = CL_DEVICE_PARTITION_BY_AFFINITY_DOMAIN;

  // The end of the list that is the value of the partition type `type`, if it is a list.
  static std::optional<Type> ListEnd(Type type) {
    if (type == CL_DEVICE_PARTITION_BY_COUNTS) {
      return CL_DEVICE_PARTITION_BY_COUNTS_LIST_END;
    }
    if (type == CL_DEVICE_PARTITION_BY_NAMES_INTEL) {
      return CL_PARTITION_BY_NAMES_LIST_END_INTEL;
    }
    return std::nullopt;
  }
};

struct DevicePartitionExt {
  using Type = cl_device_partition_property_ext;
  static constexpr Type Equally = CL_DEVICE_PARTITION_EQUALLY_EXT;
  static constexpr Type ByCounts = CL_DEVICE_PARTITION_BY_COUNTS_EXT;
  static constexpr Type CountsEnd = CL_PARTITION_BY_COUNTS_LIST_END_EXT;
  static constexpr Type ByAffinityDomain = CL_DEVICE_PARTITION_BY_AFFINITY_DOMAIN_EXT;

  static std::optional<Type> ListEnd(Type type) {
    if (type == CL_DEVICE_PARTITION_BY_COUNTS_EXT) {
      return CL_PARTITION_BY_COUNTS_LIST_END_EXT;
    }
    if (type == CL_DEVICE_PARTITION_BY_NAMES_EXT) {
      return CL_PARTITION_BY_NAMES_LIST_END_EXT;
    }
    return std::nullopt;
  }
};

// The properties of a partition of a device into sub-devices: a partition type and its value,
// ended by zero. The value of a partition type by counts is a list of counts that ends with its
// own end, which is zero too, before the zero that ends the properties. That of a partition type
// by names is a list of sub-device names, which may be zero, ended by its own end.
template <typename Kind>
struct PartitionPropertiesArgument {
  std::vector<typename Kind::Type> Value{};
  bool HasValue{false};

  PartitionPropertiesArgument() {}

  explicit PartitionPropertiesArgument(const typename Kind::Type* v) {
    if (!v) {
      return;
    }
    HasValue = true;
    size_t i = 0;
    while (v[i] != 0) {
      if (const auto end = Kind::ListEnd(v[i++])) {
        while (v[i] != *end) {
          ++i;
        }
      }
      ++i;
    }
    Value.assign(v, v + i + 1);
  }
};

using DevicePartitionPropertiesArgument = PartitionPropertiesArgument<DevicePartition>;
using DevicePartitionPropertiesExtArgument = PartitionPropertiesArgument<DevicePartitionExt>;

// The kinds of property lists PropertiesArgument holds, each with the visitor of its values
// that are not numbers.
struct MemProperties {
  using Type = cl_mem_properties;
  template <typename PlaceFn>
  static size_t Visit(const Type* properties, PlaceFn&& place, size_t count = SIZE_MAX) {
    return VisitMemProperties(properties, std::forward<PlaceFn>(place), count);
  }
};

struct SemaphoreProperties {
  using Type = cl_semaphore_properties_khr;
  template <typename PlaceFn>
  static size_t Visit(const Type* properties, PlaceFn&& place, size_t count = SIZE_MAX) {
    return VisitSemaphoreProperties(properties, std::forward<PlaceFn>(place), count);
  }
};

// The properties of an object: names and values, ended by the name zero. Some of the values
// are devices, some Windows handles another API exported (see PropertyValue). The stream holds
// DeviceKeys in the places of the devices and ExportKeys, the keys of the commands that
// exported the handles (see externalHandleService.h), in those of the handles, each in the
// order of the list. A key 0 stands for a null handle, or for one no recorded command exported.
template <typename Kind>
struct PropertiesArgument {
  using Type = typename Kind::Type;
  std::vector<Type> Value{};
  std::vector<GITSKey> DeviceKeys{};
  std::vector<GITSKey> ExportKeys{};
  bool HasValue{false};

  PropertiesArgument() {}

  explicit PropertiesArgument(const Type* v) {
    if (v) {
      HasValue = true;
      Value.assign(v, v + Kind::Visit(v, [](size_t, PropertyValue) {}));
    }
  }

  // The places of the values of the kind `kind` in Value.
  std::vector<size_t> Places(PropertyValue kind) const {
    std::vector<size_t> places;
    Kind::Visit(
        Value.data(),
        [&](size_t index, PropertyValue value) {
          if (value == kind) {
            places.push_back(index);
          }
        },
        Value.size());
    return places;
  }

  std::vector<size_t> DevicePlaces() const {
    return Places(PropertyValue::Device);
  }

  std::vector<size_t> HandlePlaces() const {
    return Places(PropertyValue::ExportedHandle);
  }
};

using MemPropertiesArgument = PropertiesArgument<MemProperties>;
using SemaphorePropertiesArgument = PropertiesArgument<SemaphoreProperties>;

// The Windows handle clGetSemaphoreHandleForTypeKHR exports, which another API imports. It means
// nothing outside the process that exported it: the stream holds only whether the application
// passed memory for it, and the player gets the handle of the replay in memory of its own (see
// externalHandleService.h).
struct ExportedHandleArgument {
  // The memory of the application, or of the player, of `Size` bytes; not part of the stream.
  void* Value{};
  size_t Size{};
  bool HasValue{false};
  // The memory the player passes; not part of the stream.
  std::vector<uint8_t> Replayed{};

  ExportedHandleArgument() {}
  ExportedHandleArgument(void* v, size_t size) : Value(v), Size(size), HasValue(v != nullptr) {}

  // The handle the command wrote, or null if it wrote no whole handle.
  void* GetHandle() const {
    void* handle = nullptr;
    if (Value != nullptr && Size >= sizeof(handle)) {
      std::memcpy(&handle, Value, sizeof(handle));
    }
    return handle;
  }
};

// The address of a region a map returned, or of shared virtual memory the application mapped,
// and what the application wrote to the region before it unmapped it: the region as it was
// then if it was mapped for writing, nothing if it was mapped for reading only or the address
// is not that of a mapped region. The recorder fills Data; the stream holds the address,
// whether there is data, and the data.
struct MappedPointerArgument {
  uint64_t Value{};
  std::vector<uint8_t> Data;
  bool HasData{false};
  MappedPointerArgument() {}
  explicit MappedPointerArgument(const void* v) : Value(reinterpret_cast<uintptr_t>(v)) {}
};

// An address in an allocation the recorder keeps, shared virtual memory (SVM) that clSVMAlloc
// allocated or device memory of unified shared memory, as the application passed it. The player
// passes the address at the same offset in the allocation of the replay (see svmService.h).
struct SvmPointerArgument {
  uint64_t Value{};
  // The address in the memory of the replay, which the player passes to the command; null in
  // the recorder.
  void* Replayed{};
  SvmPointerArgument() {}
  explicit SvmPointerArgument(const void* v) : Value(reinterpret_cast<uintptr_t>(v)) {}
};

// An address that may be in no allocation the recorder keeps, such as one the application asks
// the driver about; the stream holds it as SvmPointerArgument does. The player passes an address
// in an allocation as SvmPointerArgument, and memory of its own for any other.
struct AddressArgument : SvmPointerArgument {
  using SvmPointerArgument::SvmPointerArgument;
};

// Addresses in shared virtual memory, each as SvmPointerArgument holds one.
struct SvmPointerArrayArgument {
  std::vector<uint64_t> Value{};
  bool HasValue{false};
  // The addresses in the memory of the replay, which the player builds to pass them to a
  // command.
  std::vector<void*> Replayed{};

  SvmPointerArrayArgument() {}

  SvmPointerArrayArgument(const void* const* v, size_t count) {
    if (v) {
      HasValue = true;
      for (size_t i = 0; i < count; ++i) {
        Value.push_back(reinterpret_cast<uintptr_t>(v[i]));
      }
    }
  }
};

// An address a command copies to or from: in an allocation the recorder keeps (see
// svmService.h), or in the memory of the host. Of memory of the host the command reads, the
// recorder refers to the bytes it reads (View), which the layers and the stream get before the
// call returns to the application; a command the recorder makes holds them in Data, as does a
// command the player decodes. The player passes those as memory of its own, and an address in
// an allocation at the same offset in the allocation of the replay. The stream holds the
// address, whether it is in the memory of the host, and the bytes.
struct SvmOrHostPointerArgument {
  uint64_t Value{};
  bool InHostMemory{false};
  std::vector<uint8_t> Data;
  const uint8_t* View{};
  uint64_t ViewSize{};
  SvmOrHostPointerArgument() {}
  explicit SvmOrHostPointerArgument(const void* v) : Value(reinterpret_cast<uintptr_t>(v)) {}

  // The bytes: those of View if it is set, otherwise those of Data.
  const uint8_t* Bytes() const {
    return View != nullptr ? View : Data.data();
  }
  uint64_t Size() const {
    return View != nullptr ? ViewSize : Data.size();
  }
};

// The value clSetKernelExecInfo sets. That of CL_KERNEL_EXEC_INFO_SVM_PTRS is addresses in
// shared virtual memory, and that of CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL addresses in unified
// shared memory, which Pointers holds; Data holds the bytes of any other value, and of one whose
// size is no whole number of addresses.
struct KernelExecInfoArgument {
  bool HasValue{false};
  SvmPointerArrayArgument Pointers{};
  std::vector<uint8_t> Data{};

  KernelExecInfoArgument() {}

  KernelExecInfoArgument(const void* v, cl_kernel_exec_info name, size_t size) {
    if (!v) {
      return;
    }
    HasValue = true;
    if ((name == CL_KERNEL_EXEC_INFO_SVM_PTRS || name == CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL) &&
        size % sizeof(void*) == 0) {
      Pointers = SvmPointerArrayArgument(static_cast<const void* const*>(v), size / sizeof(void*));
    } else {
      const auto* bytes = static_cast<const uint8_t*>(v);
      Data.assign(bytes, bytes + size);
    }
  }
};

// A file in a directory in which a build looks for headers: its path relative to the
// directory, with '/' between the names in it, and its bytes.
struct IncludeFile {
  std::string Name{};
  std::vector<uint8_t> Data{};
};

// The files in a directory in which a build looks for headers. A directory whose files the
// recorder did not copy has no value; one that did not exist has a value and no files.
struct IncludeDirectoryFiles {
  bool HasValue{false};
  std::vector<IncludeFile> Files{};
};

// The options of a program build or compilation, as text with its terminator, and the files in
// the directories they name with -I (see buildOptions.h): Directories has an element for each
// of them, in the order of the options, once the recorder looked at them. The player writes
// the files to directories of its own and passes options that name those instead.
struct BuildOptionsArgument : ArrayArgument<char> {
  std::vector<IncludeDirectoryFiles> Directories{};
  // The options the player passes, which it builds once; the stream does not hold them.
  std::optional<std::string> Replayed{};

  BuildOptionsArgument() {}
  explicit BuildOptionsArgument(const char* v) : ArrayArgument<char>(v, NullTerminated) {}
};

// What clCreateSubBuffer creates a sub-buffer of: the region of the buffer for
// CL_BUFFER_CREATE_TYPE_REGION. The command fails for any other type, without reading
// through the pointer, so the stream holds a null pointer then.
struct BufferRegionArgument {
  cl_buffer_region Value{};
  bool HasValue{false};

  BufferRegionArgument() {}

  BufferRegionArgument(const void* v, cl_buffer_create_type type) {
    if (v && type == CL_BUFFER_CREATE_TYPE_REGION) {
      HasValue = true;
      Value = *static_cast<const cl_buffer_region*>(v);
    }
  }
};

// The format of the pixels of an image the application passed to a command that creates one.
struct ImageFormatArgument {
  cl_image_format Value{};
  bool HasValue{false};

  ImageFormatArgument() {}

  explicit ImageFormatArgument(const cl_image_format* v) {
    if (v) {
      HasValue = true;
      Value = *v;
    }
  }
};

// The description of an image the application passed to clCreateImage. An image can be made
// of a buffer or of another image; the stream holds MemObjectKey, the key of that object, in
// place of its handle.
struct ImageDescArgument {
  cl_image_desc Value{};
  GITSKey MemObjectKey{};
  bool HasValue{false};

  ImageDescArgument() {}

  explicit ImageDescArgument(const cl_image_desc* v) {
    if (v) {
      HasValue = true;
      Value = *v;
    }
  }
};

// The bytes of the memory the application gives a command that creates an image: what the
// driver reads from it when the image is created with CL_MEM_COPY_HOST_PTR, and what the image
// uses for as long as it exists with CL_MEM_USE_HOST_PTR, which its format and description
// tell. Without one of those flags the command does not read the memory: zero, and the format
// is then not looked at, so that the driver decides about a format the size table lacks.
inline size_t ImageHostMemoryBytes(cl_mem_flags flags,
                                   const cl_image_format* format,
                                   const cl_image_desc* desc) {
  if ((flags & (CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR)) == 0 || format == nullptr ||
      desc == nullptr) {
    return 0;
  }
  return ImageHostMemorySize(*format, *desc);
}

// clCreateImage2D.
inline size_t ImageHostMemoryBytes(cl_mem_flags flags,
                                   const cl_image_format* format,
                                   size_t width,
                                   size_t height,
                                   size_t rowPitch) {
  cl_image_desc desc{};
  desc.image_type = CL_MEM_OBJECT_IMAGE2D;
  desc.image_width = width;
  desc.image_height = height;
  desc.image_row_pitch = rowPitch;
  return ImageHostMemoryBytes(flags, format, &desc);
}

// clCreateImage3D.
inline size_t ImageHostMemoryBytes(cl_mem_flags flags,
                                   const cl_image_format* format,
                                   size_t width,
                                   size_t height,
                                   size_t depth,
                                   size_t rowPitch,
                                   size_t slicePitch) {
  cl_image_desc desc{};
  desc.image_type = CL_MEM_OBJECT_IMAGE3D;
  desc.image_width = width;
  desc.image_height = height;
  desc.image_depth = depth;
  desc.image_row_pitch = rowPitch;
  desc.image_slice_pitch = slicePitch;
  return ImageHostMemoryBytes(flags, format, &desc);
}

// The value of an information query: what the command wrote to param_value. Most values
// are plain data. The others mean something in the process that recorded them only, and the
// stream holds them in another form.
struct InfoQueryArgument {
  enum class Content : uint8_t {
    Data = 0,
    // One handle or an array of them. The stream holds Keys.
    Handles = 1,
    // The properties a context was created with. The stream holds the list with Keys[0],
    // the key of the platform, in the place of the value of CL_CONTEXT_PLATFORM, and Keys[1],
    // the key the OpenGL backend gave the OpenGL context, in the place of the value of
    // CL_GL_CONTEXT_KHR.
    ContextProperties = 2,
    // Pointers into the memory of the application. The stream holds only how many there
    // are.
    Pointers = 3,
    // One size_t or an array of them. The stream holds each in 64 bits.
    Sizes = 4,
    // An array of intptr_t, such as a list of cl_device_partition_property. The stream
    // holds each in 64 bits.
    IntPtrs = 5,
  };

  // The bytes the command wrote.
  std::vector<uint8_t> Data{};
  Content ContentType{Content::Data};
  std::vector<GITSKey> Keys{};
  bool HasValue{false};
  // The player only, not in the stream: the bytes of the stream, while the command writes
  // Data.
  std::vector<uint8_t> Recorded{};

  InfoQueryArgument() {}

  // Copies what the command wrote, after the driver returned.
  void Capture(const void* v, size_t size) {
    if (v) {
      HasValue = true;
      const uint8_t* bytes = static_cast<const uint8_t*>(v);
      Data.assign(bytes, bytes + size);
    }
  }

  // What the command wrote, for a value that is one T or an array of them.
  template <typename T>
  std::vector<T> GetElements() const {
    std::vector<T> elements(Data.size() / sizeof(T));
    if (!elements.empty()) {
      std::memcpy(elements.data(), Data.data(), elements.size() * sizeof(T));
    }
    return elements;
  }

  // The key at `index` of Keys, or 0 if Keys has none there.
  GITSKey KeyAt(size_t index) const {
    return index < Keys.size() ? Keys[index] : 0;
  }

  // The platform of the list, for a value that is the properties of a context.
  cl_platform_id GetPlatform() const {
    const std::vector<cl_context_properties> properties = GetElements<cl_context_properties>();
    return PlatformOfContextProperties(properties.data(), properties.size());
  }
};

// The value of a kernel argument. clSetKernelArg takes the bytes of a number or of a
// struct and the handle of a memory object or of a sampler in the same way. For an object
// the stream holds Key in place of the bytes.
struct KernelArgValueArgument {
  enum class Content : uint8_t {
    Data = 0,
    MemObject = 1,
    Sampler = 2,
  };

  // The bytes the application passed.
  std::vector<uint8_t> Data{};
  Content ContentType{Content::Data};
  GITSKey Key{};
  bool HasValue{false};

  KernelArgValueArgument() {}

  KernelArgValueArgument(const void* v, size_t size) {
    if (v) {
      HasValue = true;
      const uint8_t* bytes = static_cast<const uint8_t*>(v);
      Data.assign(bytes, bytes + size);
    }
  }
};

} // namespace gits::opencl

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

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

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

  ArrayOfArrays() {}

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

// The value of a pointer that is not read through when the command is called: one that the
// application gets back in a callback, a callback itself, or memory the command fills after
// it returned. It identifies the memory or the function in the process that recorded the
// stream and has no meaning in another.
typedef Argument<uint64_t> PointerArgument;

// The properties of a context: names and values, ended by the name zero. The value of
// CL_CONTEXT_PLATFORM is a platform; the stream holds PlatformKey in its place.
struct ContextPropertiesArgument {
  std::vector<cl_context_properties> Value{};
  GITSKey PlatformKey{};
  bool HasValue{false};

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

// The address of a region a map returned, and what the application wrote to the region
// before it unmapped it: the region as it was then if it was mapped for writing, nothing if
// it was mapped for reading only or the address is not that of a mapped region. The
// recorder fills Data; the stream holds the address, whether there is data, and the data.
struct MappedPointerArgument {
  uint64_t Value{};
  std::vector<uint8_t> Data;
  bool HasData{false};
  MappedPointerArgument() {}
  explicit MappedPointerArgument(const void* v) : Value(reinterpret_cast<uintptr_t>(v)) {}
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

// The value of an information query: what the command wrote to param_value. Most values
// are plain data. The others mean something in the process that recorded them only, and the
// stream holds them in another form.
struct InfoQueryArgument {
  enum class Content : uint8_t {
    Data = 0,
    // One handle or an array of them. The stream holds Keys.
    Handles = 1,
    // The properties a context was created with. The stream holds the list with Keys[0],
    // the key of the platform, in the place of the value of CL_CONTEXT_PLATFORM.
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

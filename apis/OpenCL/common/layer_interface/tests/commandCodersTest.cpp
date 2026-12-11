// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandCodersTest.h"

#include "buildOptions.h"
#include "commandsCustom.h"

#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

// Tests the layout of the OpenCL commands in a stream without an OpenCL driver: how the
// argument classes copy what the application passes, what their coders write, and that
// every command enabled for capture is decoded as it was encoded.

namespace gits::opencl {

namespace {

template <typename ArgumentT>
std::vector<char> EncodeArgument(const ArgumentT& arg) {
  std::vector<char> encoded(static_cast<size_t>(GetSize(arg)));
  uint64_t offset = 0;
  Encode(encoded.data(), offset, arg);
  if (offset != encoded.size()) {
    encoded.clear();
    encoded.push_back('!');
  }
  return encoded;
}

template <typename ArgumentT>
ArgumentT DecodeArgument(const std::vector<char>& encoded, bool& consumedAll) {
  ArgumentT arg;
  uint64_t offset = 0;
  Decode(encoded.data(), offset, arg);
  consumedAll = offset == encoded.size();
  return arg;
}

// The bytes of `values`, one after another.
template <typename... Ts>
std::vector<char> Bytes(const Ts&... values) {
  std::vector<char> bytes;
  const auto append = [&bytes](const auto& value) {
    const char* begin = reinterpret_cast<const char*>(&value);
    bytes.insert(bytes.end(), begin, begin + sizeof(value));
  };
  (append(values), ...);
  return bytes;
}

std::vector<char> Text(const std::string& text) {
  return std::vector<char>(text.begin(), text.end());
}

std::vector<char> Join(std::initializer_list<std::vector<char>> parts) {
  std::vector<char> bytes;
  for (const std::vector<char>& part : parts) {
    bytes.insert(bytes.end(), part.begin(), part.end());
  }
  return bytes;
}

constexpr uint8_t ABSENT = 0;
constexpr uint8_t PRESENT = 1;

// Whether decoding `encoded` as an ArgumentT is refused.
template <typename ArgumentT>
bool DecodeIsRefused(const std::vector<char>& encoded) {
  try {
    bool consumedAll = false;
    DecodeArgument<ArgumentT>(encoded, consumedAll);
  } catch (const std::runtime_error&) {
    return true;
  }
  return false;
}

void TestValuesAndHandles(CoderTest& test) {
  const char* name = "values and handles";
  test.Check(name, "a value is its bytes",
             EncodeArgument(Argument<cl_uint>(0x01020304)) == Bytes(cl_uint{0x01020304}));
  HandleArgument<cl_mem> handle(reinterpret_cast<cl_mem>(uintptr_t{0x1234}));
  handle.Key = 77;
  test.Check(name, "a handle is its key", EncodeArgument(handle) == Bytes(GITSKey{77}));
  test.Check(name, "a pointer value is 64 bits wide",
             EncodeArgument(PointerArgument(0x1234)) == Bytes(uint64_t{0x1234}));
  // The generators give a size_t the type uint64_t and an intptr_t the type int64_t, so
  // that such a number takes 64 bits whatever its width in the process.
  test.Check(name, "a size is 64 bits wide",
             EncodeArgument(Argument<uint64_t>(uint32_t{0x89ABCDEF})) ==
                 Bytes(uint64_t{0x89ABCDEF}));
  test.Check(name, "a signed number as wide as a pointer keeps its sign in 64 bits",
             EncodeArgument(Argument<int64_t>(int32_t{-2})) == Bytes(int64_t{-2}));
}

void TestArrays(CoderTest& test) {
  const char* name = "arrays";
  const cl_uint numbers[] = {7, 8, 9};
  test.Check(name, "a null pointer is one byte",
             EncodeArgument(ArrayArgument<cl_uint>(nullptr, 3)) == Bytes(ABSENT));
  test.Check(name, "no elements differ from a null pointer",
             EncodeArgument(ArrayArgument<cl_uint>(numbers, 0)) == Bytes(PRESENT, uint64_t{0}));
  test.Check(name, "elements follow their count",
             EncodeArgument(ArrayArgument<cl_uint>(numbers, 3)) ==
                 Bytes(PRESENT, uint64_t{3}, cl_uint{7}, cl_uint{8}, cl_uint{9}));
  test.Check(name, "a string keeps its terminator",
             EncodeArgument(ArrayArgument<char>("ab", NullTerminated)) ==
                 Join({Bytes(PRESENT, uint64_t{3}), Text(std::string("ab\0", 3))}));
  test.Check(name, "a null string is one byte",
             EncodeArgument(ArrayArgument<char>(nullptr, NullTerminated)) == Bytes(ABSENT));
  const cl_queue_properties list[] = {CL_QUEUE_PROPERTIES, 2, CL_QUEUE_SIZE, 0, 0, 99};
  test.Check(name, "a list ends with the name zero, not with a value zero",
             EncodeArgument(ArrayArgument<cl_queue_properties>(list, ZeroTerminatedList)) ==
                 Bytes(PRESENT, uint64_t{5}, cl_queue_properties{CL_QUEUE_PROPERTIES},
                       cl_queue_properties{2}, cl_queue_properties{CL_QUEUE_SIZE},
                       cl_queue_properties{0}, cl_queue_properties{0}));
  ArrayArgument<cl_uint> written;
  written.Capture(numbers, 2);
  test.Check(name, "what a command wrote is captured",
             EncodeArgument(written) == Bytes(PRESENT, uint64_t{2}, cl_uint{7}, cl_uint{8}));
  // The wrapper captures the origin of a region of a mipmapped 2D image array or 3D image
  // again, with the mip level as the fourth coordinate (ImageOriginCount).
  const size_t origin[] = {1, 2, 3, 1};
  ArrayArgument<uint64_t> imageOrigin(origin, 3);
  imageOrigin.Capture(origin, 4);
  bool consumedAll = false;
  const auto decodedOrigin =
      DecodeArgument<ArrayArgument<uint64_t>>(EncodeArgument(imageOrigin), consumedAll);
  test.Check(name, "an origin keeps its mip level",
             consumedAll && decodedOrigin.HasValue &&
                 decodedOrigin.Data == std::vector<uint64_t>{1, 2, 3, 1});

  const cl_event events[] = {reinterpret_cast<cl_event>(uintptr_t{0x10}),
                             reinterpret_cast<cl_event>(uintptr_t{0x20})};
  HandleArrayArgument<cl_event> handles(events, 2);
  test.Check(name, "handles get a key each", handles.Key.size() == 2);
  handles.Key = {5, 6};
  test.Check(name, "handles are their keys",
             EncodeArgument(handles) == Bytes(PRESENT, uint64_t{2}, GITSKey{5}, GITSKey{6}));
  test.Check(name, "null handles are one byte",
             EncodeArgument(HandleArrayArgument<cl_event>(nullptr, 2)) == Bytes(ABSENT));
}

void TestArrayOfArrays(CoderTest& test) {
  const char* name = "array of arrays";
  const char* strings[] = {"abc", "defgh", nullptr, "ij"};
  const size_t lengths[] = {0, 2, 5, 2};
  test.Check(name, "lengths, terminators and a null string",
             EncodeArgument(ArrayOfArrays<char>(strings, 4, lengths)) ==
                 Join({Bytes(PRESENT, uint64_t{4}, PRESENT, uint64_t{3}), Text("abc"),
                       Bytes(PRESENT, uint64_t{2}), Text("de"), Bytes(ABSENT, PRESENT, uint64_t{2}),
                       Text("ij")}));
  const ArrayOfArrays<char> terminated(strings, 2, nullptr);
  test.Check(name, "strings without lengths end at their terminators",
             terminated.Value[0].Data.size() == 3 && terminated.Value[1].Data.size() == 5);
  const uint8_t binary[] = {7, 0, 9};
  const uint8_t* binaries[] = {binary, binary};
  const size_t binaryLengths[] = {3, 0};
  const ArrayOfArrays<uint8_t> loaded(binaries, 2, binaryLengths);
  test.Check(name, "a binary has the length given, zero bytes among it and no terminator",
             loaded.Value[0].Data.size() == 3 && loaded.Value[1].HasValue &&
                 loaded.Value[1].Data.empty());
  test.Check(name, "a null pointer is one byte",
             EncodeArgument(ArrayOfArrays<char>(nullptr, 4, lengths)) == Bytes(ABSENT));
}

void TestProgramBinaries(CoderTest& test) {
  const char* name = "program binaries";
  const uint8_t binary[] = {7, 0, 9};
  const uint8_t* binaries[] = {binary, nullptr};
  const size_t lengths[] = {3, 0};
  ProgramBinariesArgument arg(binaries, 2, lengths);
  test.Check(name, "no binary came from a program before the recorder looked",
             arg.SourcePrograms.empty());
  test.Check(name, "a binary of no program names the program 0",
             EncodeArgument(arg) == Bytes(PRESENT, uint64_t{2}, PRESENT, uint64_t{3}, uint8_t{7},
                                          uint8_t{0}, uint8_t{9}, ABSENT, GITSKey{0}, uint32_t{0},
                                          GITSKey{0}, uint32_t{0}));
  arg.SourcePrograms = {12, 0};
  arg.SourceIndices = {1, 0};
  test.Check(name, "the program and the index follow the binaries",
             EncodeArgument(arg) == Bytes(PRESENT, uint64_t{2}, PRESENT, uint64_t{3}, uint8_t{7},
                                          uint8_t{0}, uint8_t{9}, ABSENT, GITSKey{12}, uint32_t{1},
                                          GITSKey{0}, uint32_t{0}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<ProgramBinariesArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
  test.Check(name, "a null pointer is one byte",
             EncodeArgument(ProgramBinariesArgument(nullptr, 2, lengths)) == Bytes(ABSENT));
}

void TestContextProperties(CoderTest& test) {
  const char* name = "context properties";
  const cl_platform_id platform = reinterpret_cast<cl_platform_id>(uintptr_t{0x4000});
  const cl_context_properties properties[] = {CL_CONTEXT_INTEROP_USER_SYNC,
                                              CL_CONTEXT_PLATFORM,
                                              CL_CONTEXT_PLATFORM,
                                              reinterpret_cast<cl_context_properties>(platform),
                                              0,
                                              99};
  ContextPropertiesArgument arg(properties);
  test.Check(name, "the list ends with the name zero", arg.Value.size() == 5);
  test.Check(name, "the platform is found by its name", arg.GetPlatform() == platform);
  arg.PlatformKey = 42;
  test.Check(name, "the key stands for the platform, a value that looks like the name stays",
             EncodeArgument(arg) == Bytes(PRESENT, uint64_t{5},
                                          int64_t{CL_CONTEXT_INTEROP_USER_SYNC},
                                          int64_t{CL_CONTEXT_PLATFORM},
                                          int64_t{CL_CONTEXT_PLATFORM}, int64_t{42}, int64_t{0}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<ContextPropertiesArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
  test.Check(name, "a null pointer is one byte",
             EncodeArgument(ContextPropertiesArgument(nullptr)) == Bytes(ABSENT));
  test.Check(name, "a list without a platform has none",
             ContextPropertiesArgument(properties + 4).GetPlatform() == nullptr);

  const cl_context_properties shared[] = {CL_CONTEXT_PLATFORM,
                                          reinterpret_cast<cl_context_properties>(platform),
                                          CL_GL_CONTEXT_KHR,
                                          0x5000,
                                          CL_WGL_HDC_KHR,
                                          0x6000,
                                          0};
  ContextPropertiesArgument withGl(shared);
  test.Check(name, "the OpenGL context is found by its name",
             GlContextOfContextProperties(withGl.Value.data(), withGl.Value.size()) ==
                 reinterpret_cast<const void*>(uintptr_t{0x5000}));
  withGl.PlatformKey = 42;
  withGl.GlContextKey = 7;
  test.Check(name, "a key stands for the OpenGL context, the device context stays",
             EncodeArgument(withGl) == Bytes(PRESENT, uint64_t{7}, int64_t{CL_CONTEXT_PLATFORM},
                                             int64_t{42}, int64_t{CL_GL_CONTEXT_KHR}, int64_t{7},
                                             int64_t{CL_WGL_HDC_KHR}, int64_t{0x6000}, int64_t{0}));
  const auto decodedGl =
      DecodeArgument<ContextPropertiesArgument>(EncodeArgument(withGl), consumedAll);
  test.Check(name, "the key of the OpenGL context is decoded",
             consumedAll && Equal(withGl, decodedGl) && decodedGl.GlContextKey == 7);
  test.Check(name, "a list without an OpenGL context has none",
             GlContextOfContextProperties(properties) == nullptr &&
                 GlContextOfContextProperties(shared, 3) == nullptr);
}

void TestGlObject(CoderTest& test) {
  const char* name = "object of OpenGL";
  GlObjectArgument<cl_GLuint> texture(5);
  texture.Key = 77;
  test.Check(name, "the stream holds the key the OpenGL backend gave the object",
             EncodeArgument(texture) == Bytes(GITSKey{77}));
  bool consumedAll = false;
  const auto decoded =
      DecodeArgument<GlObjectArgument<cl_GLuint>>(EncodeArgument(texture), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(texture, decoded));
  GlObjectArgument<cl_GLsync> sync(reinterpret_cast<cl_GLsync>(uintptr_t{0x7000}));
  sync.Key = 78;
  const auto decodedSync =
      DecodeArgument<GlObjectArgument<cl_GLsync>>(EncodeArgument(sync), consumedAll);
  test.Check(name, "a sync object as well", consumedAll && Equal(sync, decodedSync));
}

void TestMemProperties(CoderTest& test) {
  const char* name = "memory properties";
  const cl_mem_properties device = 0x4000;
  const cl_mem_properties properties[] = {
      CL_MEM_DEVICE_HANDLE_LIST_KHR, device, device + 1, CL_MEM_DEVICE_HANDLE_LIST_END_KHR,
      CL_MEM_DEVICE_ID_INTEL,        device, 0,          99};
  MemPropertiesArgument arg(properties);
  test.Check(name, "the list ends with the name zero after the list of devices",
             arg.Value.size() == 7);
  test.Check(name, "the devices are found in their places",
             arg.DevicePlaces() == std::vector<size_t>{1, 2, 5});
  arg.DeviceKeys = {41, 42, 43};
  test.Check(name, "the keys stand for the devices",
             EncodeArgument(arg) ==
                 Bytes(PRESENT, uint64_t{7}, uint64_t{CL_MEM_DEVICE_HANDLE_LIST_KHR}, uint64_t{41},
                       uint64_t{42}, uint64_t{CL_MEM_DEVICE_HANDLE_LIST_END_KHR},
                       uint64_t{CL_MEM_DEVICE_ID_INTEL}, uint64_t{43}, uint64_t{0}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<MemPropertiesArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
  test.Check(name, "a null pointer is one byte",
             EncodeArgument(MemPropertiesArgument(nullptr)) == Bytes(ABSENT));

  const cl_mem_properties intel[] = {CL_MEM_ALLOC_FLAGS_INTEL,
                                     CL_MEM_ALLOC_WRITE_COMBINED_INTEL,
                                     CL_MEM_DEVICE_HANDLE_LIST_KHR,
                                     CL_MEM_FLAGS,
                                     CL_MEM_DEVICE_HANDLE_LIST_END_KHR,
                                     CL_MEM_FLAGS,
                                     CL_MEM_USE_HOST_PTR,
                                     0,
                                     CL_MEM_FLAGS,
                                     CL_MEM_COPY_HOST_PTR};
  test.Check(name, "Intel's flags add CL_MEM_FLAGS of the properties to the flags",
             IntelMemFlags(CL_MEM_READ_ONLY, intel) == (CL_MEM_READ_ONLY | CL_MEM_USE_HOST_PTR));
  test.Check(name, "Intel's flags take no device and no element after the end for CL_MEM_FLAGS",
             IntelMemFlags(0, intel, 6) == 0 && IntelMemFlags(0, nullptr) == 0);
}

void TestDevicePartitionProperties(CoderTest& test) {
  const char* name = "device partition properties";
  const cl_device_partition_property equally[] = {CL_DEVICE_PARTITION_EQUALLY, 4, 0, 99};
  const cl_device_partition_property byCounts[] = {CL_DEVICE_PARTITION_BY_COUNTS,          3, 1,
                                                   CL_DEVICE_PARTITION_BY_COUNTS_LIST_END, 0, 99};
  const cl_device_partition_property noCounts[] = {CL_DEVICE_PARTITION_BY_COUNTS,
                                                   CL_DEVICE_PARTITION_BY_COUNTS_LIST_END, 0, 99};
  const cl_device_partition_property affinity[] = {
      CL_DEVICE_PARTITION_BY_AFFINITY_DOMAIN, CL_DEVICE_AFFINITY_DOMAIN_NEXT_PARTITIONABLE, 0, 99};
  test.Check(name, "a partition type with a value ends after the value",
             DevicePartitionPropertiesArgument(equally).Value.size() == 3 &&
                 DevicePartitionPropertiesArgument(affinity).Value.size() == 3);
  const DevicePartitionPropertiesArgument arg(byCounts);
  test.Check(name, "the counts end with their own end before the end of the properties",
             arg.Value.size() == 5 &&
                 DevicePartitionPropertiesArgument(noCounts).Value.size() == 3);
  const cl_device_partition_property byNames[] = {CL_DEVICE_PARTITION_BY_NAMES_INTEL,   0, 2,
                                                  CL_PARTITION_BY_NAMES_LIST_END_INTEL, 0, 99};
  test.Check(
      name, "the names, zero among them, end with their own end",
      DevicePartitionPropertiesArgument(byNames).Value ==
          std::vector<cl_device_partition_property>(std::begin(byNames), std::end(byNames) - 1));
  test.Check(name, "the elements are 64 bits wide each",
             EncodeArgument(arg) ==
                 Bytes(PRESENT, uint64_t{5}, int64_t{CL_DEVICE_PARTITION_BY_COUNTS}, int64_t{3},
                       int64_t{1}, int64_t{CL_DEVICE_PARTITION_BY_COUNTS_LIST_END}, int64_t{0}));
  bool consumedAll = false;
  const auto decoded =
      DecodeArgument<DevicePartitionPropertiesArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
  test.Check(name, "a null pointer is one byte",
             EncodeArgument(DevicePartitionPropertiesArgument(nullptr)) == Bytes(ABSENT));

  const cl_device_partition_property_ext extNames[] = {CL_DEVICE_PARTITION_BY_NAMES_EXT,   0, 2,
                                                       CL_PARTITION_BY_NAMES_LIST_END_EXT, 0, 99};
  const DevicePartitionPropertiesExtArgument ext(extNames);
  test.Check(name, "the names of cl_ext_device_fission, zero among them, end with their own end",
             ext.Value == std::vector<cl_device_partition_property_ext>(std::begin(extNames),
                                                                        std::end(extNames) - 1));
  const cl_device_partition_property_ext extCounts[] = {CL_DEVICE_PARTITION_BY_COUNTS_EXT,   3, 1,
                                                        CL_PARTITION_BY_COUNTS_LIST_END_EXT, 0, 99};
  test.Check(name, "the counts of cl_ext_device_fission end with their own end",
             DevicePartitionPropertiesExtArgument(extCounts).Value.size() == 5);
  test.Check(name, "the elements of cl_ext_device_fission are 64 bits wide each",
             EncodeArgument(ext) == Bytes(PRESENT, uint64_t{5},
                                          int64_t{CL_DEVICE_PARTITION_BY_NAMES_EXT}, int64_t{0},
                                          int64_t{2}, int64_t{-1}, int64_t{0}));
  const auto decodedExt =
      DecodeArgument<DevicePartitionPropertiesExtArgument>(EncodeArgument(ext), consumedAll);
  test.Check(name, "cl_ext_device_fission: decoded as encoded",
             consumedAll && Equal(ext, decodedExt));
}

void TestExternalMemoryProperties(CoderTest& test) {
  const char* name = "external memory properties";
  const cl_mem_properties properties[] = {CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR,
                                          0x1234,
                                          CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KMT_KHR,
                                          0,
                                          CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_FD_KHR,
                                          7,
                                          0};
  MemPropertiesArgument arg(properties);
  test.Check(name, "the handles are found in their places",
             arg.HandlePlaces() == std::vector<size_t>{1, 3} && arg.DevicePlaces().empty());
  arg.ExportKeys = {51, 0};
  test.Check(name, "the export keys stand for the handles, and a descriptor is not held",
             EncodeArgument(arg) ==
                 Bytes(PRESENT, uint64_t{7}, uint64_t{CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR},
                       uint64_t{51}, uint64_t{CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KMT_KHR},
                       uint64_t{0}, uint64_t{CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_FD_KHR}, uint64_t{0},
                       uint64_t{0}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<MemPropertiesArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded",
             consumedAll && Equal(arg, decoded) &&
                 decoded.ExportKeys == std::vector<GITSKey>{51, 0});
}

void TestSemaphoreProperties(CoderTest& test) {
  const char* name = "semaphore properties";
  const cl_semaphore_properties_khr device = 0x4000;
  const cl_semaphore_properties_khr properties[] = {CL_SEMAPHORE_TYPE_KHR,
                                                    CL_SEMAPHORE_TYPE_BINARY_KHR,
                                                    CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR,
                                                    device,
                                                    CL_SEMAPHORE_DEVICE_HANDLE_LIST_END_KHR,
                                                    CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR,
                                                    CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR,
                                                    CL_SEMAPHORE_EXPORT_HANDLE_TYPES_LIST_END_KHR,
                                                    CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR,
                                                    0x5678,
                                                    CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR,
                                                    0x9abc,
                                                    0};
  SemaphorePropertiesArgument arg(properties);
  test.Check(name, "the list ends with the name zero after the lists",
             arg.Value.size() == std::size(properties));
  test.Check(name, "the devices are found in their places, the handle types are numbers",
             arg.DevicePlaces() == std::vector<size_t>{3} &&
                 arg.HandlePlaces() == std::vector<size_t>{9});
  arg.DeviceKeys = {61};
  arg.ExportKeys = {62};
  bool consumedAll = false;
  const auto decoded =
      DecodeArgument<SemaphorePropertiesArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded, without the fence",
             consumedAll && Equal(arg, decoded) && decoded.Value[11] == 0 &&
                 decoded.Value[6] == CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR);
}

void TestExportedHandle(CoderTest& test) {
  const char* name = "exported handle";
  void* handle = nullptr;
  const ExportedHandleArgument arg(&handle, sizeof(handle));
  test.Check(name, "the stream holds the size and not the handle",
             EncodeArgument(arg) == Bytes(PRESENT, uint64_t{sizeof(handle)}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<ExportedHandleArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
  handle = reinterpret_cast<void*>(uintptr_t{0x88});
  test.Check(name, "the handle written is read from the memory", arg.GetHandle() == handle);
  test.Check(name, "memory too small holds no handle",
             ExportedHandleArgument(&handle, 4).GetHandle() == nullptr);
  test.Check(name, "a null pointer is one byte",
             EncodeArgument(ExportedHandleArgument(nullptr, 8)) == Bytes(ABSENT));
}

void TestBufferRegion(CoderTest& test) {
  const char* name = "buffer region";
  const cl_buffer_region region = {256, 0x100000000ull};
  const BufferRegionArgument arg(&region, CL_BUFFER_CREATE_TYPE_REGION);
  test.Check(name, "origin and size are 64 bits wide each",
             EncodeArgument(arg) == Bytes(PRESENT, uint64_t{256}, uint64_t{0x100000000ull}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<BufferRegionArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
  test.Check(name, "a null pointer is one byte",
             EncodeArgument(BufferRegionArgument(nullptr, CL_BUFFER_CREATE_TYPE_REGION)) ==
                 Bytes(ABSENT));
  test.Check(name, "a type that is not a region is not read through",
             EncodeArgument(BufferRegionArgument(&region, 0)) == Bytes(ABSENT));
}

void TestNullTerminatedStrings(CoderTest& test) {
  const char* name = "null-terminated strings";
  const char* const names[] = {"a.h", "dir/b.h"};
  const ArrayOfArrays<char> arg(names, 2);
  test.Check(name, "each string is held with its terminator",
             arg.HasValue && arg.Value.size() == 2 && arg.Value[0].Data.size() == 4 &&
                 arg.Value[1].Data.size() == 8 && arg.Value[1].Data.back() == '\0');
  test.Check(name, "a null array is not held", !ArrayOfArrays<char>(nullptr, 2).HasValue);
  bool consumedAll = false;
  const auto decoded = DecodeArgument<ArrayOfArrays<char>>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
}

void TestBuildOptions(CoderTest& test) {
  const char* name = "build options";
  const char* options = "-cl-fast-relaxed-math -IC:/headers -I \"C:/a b\" -DX=1 -I\t/usr/include";
  const std::vector<IncludeDirectoryOption> found = FindIncludeDirectories(options);
  test.Check(name, "include directories are found with and without spaces and quotes",
             found.size() == 3 && found[0].Path == "C:/headers" && found[1].Path == "C:/a b" &&
                 found[2].Path == "/usr/include" &&
                 std::string(options).substr(found[1].Begin, found[1].End - found[1].Begin) ==
                     "\"C:/a b\"");
  test.Check(name, "other options are not include directories",
             FindIncludeDirectories(nullptr).empty() && FindIncludeDirectories("").empty() &&
                 FindIncludeDirectories("-DNAME=-Ivalue -cl-std=CL2.0 -Werror -I").empty());
  const std::vector<IncludeDirectoryOption> quoted =
      FindIncludeDirectories("-DMSG=\"hello -Iheaders world\" -Ireal -DQ=\\\" -Iescaped");
  test.Check(name, "an -I in quotes is not an include directory, one after an escaped quote is",
             quoted.size() == 2 && quoted[0].Path == "real" && quoted[1].Path == "escaped");
  test.Check(name, "the directories that have a path are replaced, one with a space in quotes",
             ReplaceIncludeDirectories(options, {"D:/x y", std::nullopt, "E:/z"}) ==
                 "-cl-fast-relaxed-math -I\"D:/x y\" -I \"C:/a b\" -DX=1 -I\tE:/z");
  test.Check(name, "options without directories stay as they are",
             ReplaceIncludeDirectories("-Werror", {}) == "-Werror");
  const auto at = [](const std::optional<IncludeDirectoryPlace>& place, size_t group,
                     const char* relative) {
    return place && place->Group == group && place->Relative == relative;
  };
  const auto nested = PlaceIncludeDirectories(
      {"include/sub", "include", "include/sub/deeper", "include/", "C:/abs", "D:/other"},
      std::vector<bool>(6, true));
  test.Check(name, "a directory in another is at its path from that one, the same at the same",
             nested.size() == 6 && at(nested[0], 0, "sub") && at(nested[1], 0, ".") &&
                 at(nested[2], 0, "sub/deeper") && at(nested[3], 0, ".") && at(nested[4], 1, ".") &&
                 at(nested[5], 2, "."));
  const auto siblings = PlaceIncludeDirectories(
      {"project/a", "project/b", "C:/x/inc", "C:/y/z", "../up/c", "../up/d"},
      std::vector<bool>(6, true));
  test.Check(name, "siblings are at their paths from the directory they share",
             at(siblings[0], 0, "a") && at(siblings[1], 0, "b") && at(siblings[2], 1, "x/inc") &&
                 at(siblings[3], 1, "y/z") && at(siblings[4], 2, "c") && at(siblings[5], 2, "d"));
  const auto spelled = PlaceIncludeDirectories(
      {"C:/Inc", "c:\\inc\\Sub\\", "./inc/x/../y", "inc", "../shared", "../../z"},
      std::vector<bool>(6, true));
  test.Check(name,
             "paths are compared lexically normal and without case; relative ones are not "
             "grouped with absolute ones, nor with those that begin with other \"..\"",
             at(spelled[0], 0, ".") && at(spelled[1], 0, "Sub") && at(spelled[2], 1, "y") &&
                 at(spelled[3], 1, ".") && at(spelled[4], 2, ".") && at(spelled[5], 3, "."));
  const auto notHeld = PlaceIncludeDirectories({"include", "include/sub"}, {false, true});
  test.Check(name, "a directory whose files the stream does not hold has no place",
             !notHeld[0] && at(notHeld[1], 0, "."));

  BuildOptionsArgument arg(options);
  arg.Directories.resize(2);
  arg.Directories[0].HasValue = true;
  arg.Directories[0].Files.push_back({"sub/a.h", {'#', '1'}});
  const std::string text(options, std::strlen(options) + 1);
  test.Check(name, "the options, then whether each directory has files, and their names and bytes",
             EncodeArgument(arg) ==
                 Join({Bytes(PRESENT, uint64_t{text.size()}), Text(text),
                       Bytes(uint64_t{2}, PRESENT, uint64_t{1}, uint64_t{7}), Text("sub/a.h"),
                       Bytes(uint64_t{2}), Text("#1"), Bytes(ABSENT)}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<BuildOptionsArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
  const std::string plain("-Werror", sizeof("-Werror"));
  const uint64_t tooMany = std::numeric_limits<uint64_t>::max();
  test.Check(name, "more directories than fit into memory are refused",
             DecodeIsRefused<BuildOptionsArgument>(
                 Join({Bytes(PRESENT, uint64_t{plain.size()}), Text(plain), Bytes(tooMany)})));
  test.Check(name, "more files than fit into memory are refused",
             DecodeIsRefused<BuildOptionsArgument>(
                 Join({Bytes(PRESENT, uint64_t{plain.size()}), Text(plain),
                       Bytes(uint64_t{1}, PRESENT, tooMany)})));
}

void TestImageFormat(CoderTest& test) {
  const char* name = "image format";
  const cl_image_format format = {CL_RGBA, CL_UNORM_INT8};
  const ImageFormatArgument arg(&format);
  test.Check(name, "the order and the type are 32 bits wide each",
             EncodeArgument(arg) == Bytes(PRESENT, uint32_t{CL_RGBA}, uint32_t{CL_UNORM_INT8}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<ImageFormatArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
  test.Check(name, "a null pointer is one byte",
             EncodeArgument(ImageFormatArgument(nullptr)) == Bytes(ABSENT));

  const std::vector<cl_image_format> formats = {{CL_R, CL_FLOAT}, {CL_RG, CL_HALF_FLOAT}};
  ArrayArgument<cl_image_format> array(formats.data(), formats.size());
  test.Check(name, "an array of them holds each as its two numbers",
             EncodeArgument(array) == Bytes(PRESENT, uint64_t{2}, uint32_t{CL_R},
                                            uint32_t{CL_FLOAT}, uint32_t{CL_RG},
                                            uint32_t{CL_HALF_FLOAT}));
}

void TestImageDesc(CoderTest& test) {
  const char* name = "image description";
  cl_image_desc desc{};
  desc.image_type = CL_MEM_OBJECT_IMAGE3D;
  desc.image_width = 5;
  desc.image_height = 6;
  desc.image_depth = 7;
  desc.image_array_size = 8;
  desc.image_row_pitch = 9;
  desc.image_slice_pitch = 10;
  desc.num_mip_levels = 11;
  desc.num_samples = 12;
  ImageDescArgument arg(&desc);
  arg.MemObjectKey = 0x100000001ull;
  test.Check(name, "the type, six sizes of 64 bits, the counts and the key of the object",
             EncodeArgument(arg) == Bytes(PRESENT, uint32_t{CL_MEM_OBJECT_IMAGE3D}, uint64_t{5},
                                          uint64_t{6}, uint64_t{7}, uint64_t{8}, uint64_t{9},
                                          uint64_t{10}, uint32_t{11}, uint32_t{12},
                                          uint64_t{0x100000001ull}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<ImageDescArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
  test.Check(name, "a null pointer is one byte",
             EncodeArgument(ImageDescArgument(nullptr)) == Bytes(ABSENT));
}

void TestImageSize(CoderTest& test) {
  const char* name = "image size";
  test.Check(name, "a pixel of an unpacked format has its channels",
             ImageElementSize(CL_RGBA, CL_UNORM_INT8) == 4 &&
                 ImageElementSize(CL_RG, CL_HALF_FLOAT) == 4 &&
                 ImageElementSize(CL_R, CL_FLOAT) == 4 &&
                 ImageElementSize(CL_RGBA, CL_SIGNED_INT32) == 16 &&
                 ImageElementSize(CL_RGB, CL_UNORM_SHORT_565) == 2 &&
                 ImageElementSize(CL_RGBx, CL_UNORM_INT_101010) == 4 &&
                 ImageElementSize(CL_RGBA, CL_UNORM_INT_101010_2) == 4 &&
                 ImageElementSize(CL_DEPTH, CL_FLOAT) == 4 &&
                 ImageElementSize(CL_DEPTH_STENCIL, CL_UNORM_INT24) == 4);
  test.Check(name, "a format the table lacks has no size",
             ImageElementSize(CL_RGBA, CL_UNORM_SHORT_565) == 0 &&
                 ImageElementSize(CL_RGB, CL_UNORM_INT_101010_2) == 0 &&
                 ImageElementSize(0, CL_FLOAT) == 0 && ImageElementSize(CL_R, 0) == 0);
  // 3 pixels of 4 bytes in a row, rows 16 bytes apart.
  test.Check(name, "the last row is not padded", ImageRegionExtent(4, 3, 2, 1, 16, 0) == 28);
  test.Check(name, "without pitches the rows follow each other",
             ImageRegionExtent(4, 3, 2, 2, 0, 0) == 48);
  test.Check(name, "slices are a pitch apart",
             ImageRegionExtent(4, 3, 2, 3, 12, 100) == 2 * 100 + 12 + 12);
  test.Check(name, "an empty region has no bytes", ImageRegionExtent(4, 0, 2, 1, 0, 0) == 0);
  bool refused = false;
  try {
    (void)ImageRegionExtent(16, std::numeric_limits<size_t>::max() / 2, 1, 1, 0, 0);
  } catch (const std::runtime_error&) {
    refused = true;
  }
  test.Check(name, "a region too large for memory is refused", refused);

  // The region of a 1D array counts its images in the second coordinate, a slice pitch apart.
  const size_t arrayRegion[3] = {3, 2, 1};
  test.Check(name, "the images of a 1D array are slices",
             ImageEnqueueExtent(4, CL_MEM_OBJECT_IMAGE1D_ARRAY, arrayRegion, 0, 40) == 40 + 12 &&
                 ImageEnqueueExtent(4, CL_MEM_OBJECT_IMAGE2D, arrayRegion, 0, 0) == 24);

  const size_t origin[3] = {2, 1, 1};
  const size_t rect[3] = {4, 2, 2};
  // Rows of 10 bytes, slices of 30: the region starts at 1 * 30 + 1 * 10 + 2 = 42, and ends
  // after 1 * 30 + 1 * 10 + 4 bytes.
  test.Check(name, "a rectangle of host memory ends where its last row does",
             HostRectBytes(origin, rect, 10, 30) == 42 + 44);
  test.Check(name, "a rectangle without pitches uses the sizes of the region",
             HostRectBytes(origin, rect, 0, 0) == 1 * 8 + 1 * 4 + 2 + (1 * 8 + 1 * 4 + 4));
  const size_t none[3] = {4, 0, 2};
  test.Check(name, "an empty rectangle takes nothing", HostRectBytes(origin, none, 0, 0) == 0);

  const cl_image_format rgba8 = {CL_RGBA, CL_UNORM_INT8};
  cl_image_desc desc{};
  desc.image_type = CL_MEM_OBJECT_IMAGE2D;
  desc.image_width = 5;
  desc.image_height = 4;
  test.Check(name, "an image of rows", ImageHostMemorySize(rgba8, desc) == 80);
  desc.image_row_pitch = 32;
  test.Check(name, "an image of padded rows", ImageHostMemorySize(rgba8, desc) == 3 * 32 + 20);
  desc.image_type = CL_MEM_OBJECT_IMAGE1D_ARRAY;
  desc.image_row_pitch = 0;
  desc.image_array_size = 3;
  desc.image_slice_pitch = 64;
  test.Check(name, "an array of 1D images", ImageHostMemorySize(rgba8, desc) == 2 * 64 + 20);
  desc.image_type = CL_MEM_OBJECT_IMAGE1D_BUFFER;
  test.Check(name, "an image made of a buffer has no host memory",
             ImageHostMemorySize(rgba8, desc) == 0);
  desc.image_type = CL_MEM_OBJECT_IMAGE2D;
  refused = false;
  try {
    const cl_image_format unknown = {CL_RGBA, CL_UNORM_SHORT_565};
    (void)ImageHostMemorySize(unknown, desc);
  } catch (const std::runtime_error&) {
    refused = true;
  }
  test.Check(name, "a format that has no size is refused", refused);

  desc.image_row_pitch = 0;
  desc.image_slice_pitch = 0;
  desc.image_array_size = 0;
  test.Check(name, "an image created with a copy of the memory reads the image",
             ImageHostMemoryBytes(CL_MEM_COPY_HOST_PTR, &rgba8, &desc) == 80);
  test.Check(name, "an image that uses the memory reads the image",
             ImageHostMemoryBytes(CL_MEM_USE_HOST_PTR, &rgba8, &desc) == 80);
  test.Check(name, "an image without either flag reads nothing",
             ImageHostMemoryBytes(0, &rgba8, &desc) == 0);
  const cl_image_format unknown = {CL_RGBA, CL_UNORM_SHORT_565};
  test.Check(name, "a format that has no size is left to the driver when nothing is read",
             ImageHostMemoryBytes(0, &unknown, &desc) == 0);
  test.Check(name, "no format or description, no memory",
             ImageHostMemoryBytes(CL_MEM_COPY_HOST_PTR, nullptr, &desc) == 0 &&
                 ImageHostMemoryBytes(CL_MEM_COPY_HOST_PTR, &rgba8, nullptr) == 0);
  test.Check(name, "clCreateImage2D takes the sizes as they are",
             ImageHostMemoryBytes(CL_MEM_COPY_HOST_PTR, &rgba8, 5, 4, 0) == 80);
  test.Check(name, "clCreateImage3D takes the sizes as they are",
             ImageHostMemoryBytes(CL_MEM_COPY_HOST_PTR, &rgba8, 5, 2, 2, 0, 0) == 80);
}

void TestMappedPointer(CoderTest& test) {
  const char* name = "mapped pointer";
  MappedPointerArgument arg(reinterpret_cast<const void*>(uintptr_t{0x1000}));
  test.Check(name, "without data: the address and one byte",
             EncodeArgument(arg) == Bytes(uint64_t{0x1000}, ABSENT));
  arg.HasData = true;
  arg.Data = {7, 8};
  test.Check(name, "with data: the address, the count and the bytes",
             EncodeArgument(arg) ==
                 Bytes(uint64_t{0x1000}, PRESENT, uint64_t{2}, uint8_t{7}, uint8_t{8}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<MappedPointerArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
}

void TestSvmPointer(CoderTest& test) {
  const char* name = "SVM pointer";
  const SvmPointerArgument arg(reinterpret_cast<const void*>(uintptr_t{0x2040}));
  test.Check(name, "the address", EncodeArgument(arg) == Bytes(uint64_t{0x2040}));
  test.Check(name, "null is the address 0",
             EncodeArgument(SvmPointerArgument(nullptr)) == Bytes(uint64_t{0}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<SvmPointerArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
}

void TestSvmPointerArray(CoderTest& test) {
  const char* name = "SVM pointer array";
  test.Check(name, "null is one byte",
             EncodeArgument(SvmPointerArrayArgument(nullptr, 2)) == Bytes(ABSENT));
  const void* addresses[] = {reinterpret_cast<const void*>(uintptr_t{0x2000}), nullptr};
  const SvmPointerArrayArgument arg(addresses, 2);
  test.Check(name, "the count and the addresses",
             EncodeArgument(arg) == Bytes(PRESENT, uint64_t{2}, uint64_t{0x2000}, uint64_t{0}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<SvmPointerArrayArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
}

void TestSvmOrHostPointer(CoderTest& test) {
  const char* name = "SVM or host pointer";
  SvmOrHostPointerArgument arg(reinterpret_cast<const void*>(uintptr_t{0x3000}));
  test.Check(name, "in shared virtual memory: the address, one byte and no bytes",
             EncodeArgument(arg) == Bytes(uint64_t{0x3000}, ABSENT, uint64_t{0}));
  arg.InHostMemory = true;
  arg.Data = {5, 6};
  test.Check(name, "in the memory of the host: the address, the count and the bytes",
             EncodeArgument(arg) ==
                 Bytes(uint64_t{0x3000}, PRESENT, uint64_t{2}, uint8_t{5}, uint8_t{6}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<SvmOrHostPointerArgument>(EncodeArgument(arg), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(arg, decoded));
  const uint8_t application[] = {5, 6};
  SvmOrHostPointerArgument view(reinterpret_cast<const void*>(uintptr_t{0x3000}));
  view.InHostMemory = true;
  view.View = application;
  view.ViewSize = sizeof(application);
  test.Check(name, "the bytes it refers to as those it holds",
             EncodeArgument(view) == EncodeArgument(arg));
  const auto decodedView =
      DecodeArgument<SvmOrHostPointerArgument>(EncodeArgument(view), consumedAll);
  test.Check(name, "decoded into bytes it holds",
             consumedAll && decodedView.View == nullptr && decodedView.Data == arg.Data);
}

void TestKernelExecInfo(CoderTest& test) {
  const char* name = "kernel exec info";
  test.Check(name, "null is one byte",
             EncodeArgument(KernelExecInfoArgument(nullptr, CL_KERNEL_EXEC_INFO_SVM_PTRS, 8)) ==
                 Bytes(ABSENT));
  const void* addresses[] = {reinterpret_cast<const void*>(uintptr_t{0x2000}),
                             reinterpret_cast<const void*>(uintptr_t{0x2040})};
  const KernelExecInfoArgument pointers(addresses, CL_KERNEL_EXEC_INFO_SVM_PTRS, sizeof(addresses));
  test.Check(name, "the addresses of CL_KERNEL_EXEC_INFO_SVM_PTRS and no bytes",
             EncodeArgument(pointers) == Bytes(PRESENT, PRESENT, uint64_t{2}, uint64_t{0x2000},
                                               uint64_t{0x2040}, uint64_t{0}));
  const KernelExecInfoArgument usm(addresses, CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL,
                                   sizeof(addresses));
  test.Check(name, "the addresses of CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL and no bytes",
             EncodeArgument(usm) == EncodeArgument(pointers));
  const KernelExecInfoArgument partial(addresses, CL_KERNEL_EXEC_INFO_SVM_PTRS, 9);
  test.Check(name, "a size that is no whole number of addresses is bytes",
             !partial.Pointers.HasValue && partial.Data.size() == 9);
  const cl_bool enabled = CL_TRUE;
  const KernelExecInfoArgument flag(&enabled, CL_KERNEL_EXEC_INFO_SVM_FINE_GRAIN_SYSTEM,
                                    sizeof(enabled));
  test.Check(name, "any other value is its bytes",
             EncodeArgument(flag) == Bytes(PRESENT, ABSENT, uint64_t{4}, enabled));
  for (const KernelExecInfoArgument* arg : {&pointers, &flag}) {
    bool consumedAll = false;
    const auto decoded = DecodeArgument<KernelExecInfoArgument>(EncodeArgument(*arg), consumedAll);
    test.Check(name, "decoded as encoded", consumedAll && Equal(*arg, decoded));
  }
}

void TestInfoQuery(CoderTest& test) {
  const char* name = "information query";
  using Content = InfoQueryArgument::Content;
  test.Check(name, "a query for the size only is one byte",
             EncodeArgument(InfoQueryArgument()) == Bytes(ABSENT));

  const cl_uint number = 0x11223344;
  InfoQueryArgument data;
  data.Capture(&number, sizeof(number));
  test.Check(name, "data is its bytes",
             EncodeArgument(data) == Bytes(PRESENT, Content::Data, uint64_t{4}, number));

  const cl_device_id devices[] = {reinterpret_cast<cl_device_id>(uintptr_t{0x100}),
                                  reinterpret_cast<cl_device_id>(uintptr_t{0x200})};
  InfoQueryArgument handles;
  handles.Capture(devices, sizeof(devices));
  handles.ContentType = Content::Handles;
  const std::vector<cl_device_id> captured = handles.GetElements<cl_device_id>();
  test.Check(name, "the handles a command wrote are read back",
             captured.size() == 2 && captured[0] == devices[0] && captured[1] == devices[1]);
  handles.Keys = {11, 12};
  test.Check(name, "handles are their keys",
             EncodeArgument(handles) ==
                 Bytes(PRESENT, Content::Handles, uint64_t{2}, GITSKey{11}, GITSKey{12}));

  const cl_context_properties properties[] = {
      CL_CONTEXT_INTEROP_USER_SYNC, CL_CONTEXT_PLATFORM, CL_CONTEXT_PLATFORM, 0x4000, 0, 99};
  InfoQueryArgument list;
  list.Capture(properties, sizeof(properties));
  list.ContentType = Content::ContextProperties;
  test.Check(name, "the platform of a property list is found by its name, before the end",
             list.GetPlatform() == reinterpret_cast<cl_platform_id>(uintptr_t{0x4000}));
  list.Capture(properties, 5 * sizeof(properties[0]));
  list.Keys = {42};
  test.Check(name, "the key stands for the platform of a property list",
             EncodeArgument(list) == Bytes(PRESENT, Content::ContextProperties, uint64_t{5},
                                           int64_t{CL_CONTEXT_INTEROP_USER_SYNC},
                                           int64_t{CL_CONTEXT_PLATFORM},
                                           int64_t{CL_CONTEXT_PLATFORM}, int64_t{42}, int64_t{0}));
  const cl_context_properties withGl[] = {CL_GL_CONTEXT_KHR, 0x5000, 0};
  InfoQueryArgument glList;
  glList.Capture(withGl, sizeof(withGl));
  glList.ContentType = Content::ContextProperties;
  glList.Keys = {0, 43};
  test.Check(name, "the key stands for the OpenGL context of a property list",
             EncodeArgument(glList) == Bytes(PRESENT, Content::ContextProperties, uint64_t{3},
                                             int64_t{CL_GL_CONTEXT_KHR}, int64_t{43}, int64_t{0}));
  bool consumedGl = false;
  const auto decodedGl = DecodeArgument<InfoQueryArgument>(EncodeArgument(glList), consumedGl);
  test.Check(name, "the key of the OpenGL context is decoded after that of the platform",
             consumedGl && Equal(glList, decodedGl));
  const cl_context_properties afterEnd[] = {0, 0, CL_CONTEXT_PLATFORM, 0x4000};
  InfoQueryArgument ended;
  ended.Capture(afterEnd, sizeof(afterEnd));
  test.Check(name, "a property list ends with the name zero", ended.GetPlatform() == nullptr);

  const void* hostPointers[] = {&number, &devices};
  InfoQueryArgument pointers;
  pointers.Capture(hostPointers, sizeof(hostPointers));
  pointers.ContentType = Content::Pointers;
  test.Check(name, "pointers of the application are left out",
             EncodeArgument(pointers) == Bytes(PRESENT, Content::Pointers, uint64_t{2}));

  const size_t workItemSizes[] = {1024, 512, 0x100000000ull};
  InfoQueryArgument sizes;
  sizes.Capture(workItemSizes, sizeof(workItemSizes));
  sizes.ContentType = Content::Sizes;
  test.Check(name, "sizes are 64 bits wide each",
             EncodeArgument(sizes) == Bytes(PRESENT, Content::Sizes, uint64_t{3}, uint64_t{1024},
                                            uint64_t{512}, uint64_t{0x100000000ull}));

  const intptr_t partition[] = {CL_DEVICE_PARTITION_BY_COUNTS, 3, -1, 0};
  InfoQueryArgument intPtrs;
  intPtrs.Capture(partition, sizeof(partition));
  intPtrs.ContentType = Content::IntPtrs;
  test.Check(name, "signed numbers as wide as a pointer are 64 bits wide each",
             EncodeArgument(intPtrs) == Bytes(PRESENT, Content::IntPtrs, uint64_t{4},
                                              int64_t{CL_DEVICE_PARTITION_BY_COUNTS}, int64_t{3},
                                              int64_t{-1}, int64_t{0}));

  for (const InfoQueryArgument* arg : {&data, &handles, &list, &pointers, &sizes, &intPtrs}) {
    bool consumedAll = false;
    const auto decoded = DecodeArgument<InfoQueryArgument>(EncodeArgument(*arg), consumedAll);
    test.Check(name, "decoded as encoded", consumedAll && Equal(*arg, decoded));
  }

  // The width in a stream does not follow the width in the process: numbers of 32 bits,
  // as a size_t and an intptr_t are in a 32-bit process, take 64 bits each and come back.
  const uint32_t narrow[] = {7, 0xFFFFFFFF};
  const int32_t narrowSigned[] = {7, -1};
  std::vector<uint8_t> bytes(sizeof(narrow));
  std::memcpy(bytes.data(), narrow, sizeof(narrow));
  std::vector<char> wide(2 * sizeof(uint64_t));
  uint64_t offset = 0;
  EncodeElementsAs<uint32_t, uint64_t>(wide.data(), offset, bytes);
  test.Check(name, "numbers of 32 bits are widened to 64",
             offset == wide.size() && wide == Bytes(uint64_t{7}, uint64_t{0xFFFFFFFF}));
  std::vector<uint8_t> narrowed;
  offset = 0;
  DecodeElementsAs<uint32_t, uint64_t>(wide.data(), offset, narrowed, 2);
  test.Check(name, "and narrowed again", offset == wide.size() && narrowed == bytes);
  std::memcpy(bytes.data(), narrowSigned, sizeof(narrowSigned));
  offset = 0;
  EncodeElementsAs<int32_t, int64_t>(wide.data(), offset, bytes);
  test.Check(name, "signed numbers of 32 bits keep their sign",
             wide == Bytes(int64_t{7}, int64_t{-1}));
  offset = 0;
  DecodeElementsAs<int32_t, int64_t>(wide.data(), offset, narrowed, 2);
  test.Check(name, "and come back", narrowed == bytes);

  test.Check(name, "a content type that is not known is refused",
             DecodeIsRefused<InfoQueryArgument>(Bytes(PRESENT, uint8_t{6}, uint64_t{0})));
  // A count whose size in bytes wraps around must not leave a short array behind for the
  // decoder to write beyond.
  for (const Content content :
       {Content::ContextProperties, Content::Pointers, Content::Sizes, Content::IntPtrs}) {
    test.Check(name, "a count whose size wraps around is refused",
               DecodeIsRefused<InfoQueryArgument>(
                   Bytes(PRESENT, content, uint64_t{1} << 61, uint64_t{0}, uint64_t{0})));
  }
}

void TestKernelArgValue(CoderTest& test) {
  const char* name = "kernel argument value";
  using Content = KernelArgValueArgument::Content;
  const cl_float number = 1.5f;
  KernelArgValueArgument data(&number, sizeof(number));
  test.Check(name, "a number is its bytes",
             EncodeArgument(data) == Bytes(PRESENT, Content::Data, uint64_t{4}, number));
  test.Check(name, "an argument without a value is one byte",
             EncodeArgument(KernelArgValueArgument(nullptr, 64)) == Bytes(ABSENT));

  const cl_mem buffer = reinterpret_cast<cl_mem>(uintptr_t{0x7000});
  KernelArgValueArgument object(&buffer, sizeof(buffer));
  object.ContentType = Content::MemObject;
  object.Key = 9;
  test.Check(name, "a memory object is its key",
             EncodeArgument(object) == Bytes(PRESENT, Content::MemObject, GITSKey{9}));
  object.ContentType = Content::Sampler;
  test.Check(name, "a sampler is its key",
             EncodeArgument(object) == Bytes(PRESENT, Content::Sampler, GITSKey{9}));

  for (const KernelArgValueArgument* arg : {&data, &object}) {
    bool consumedAll = false;
    const auto decoded = DecodeArgument<KernelArgValueArgument>(EncodeArgument(*arg), consumedAll);
    test.Check(name, "decoded as encoded", consumedAll && Equal(*arg, decoded));
  }
  test.Check(name, "a content type that is not known is refused",
             DecodeIsRefused<KernelArgValueArgument>(Bytes(PRESENT, uint8_t{3}, GITSKey{9})));
}

void TestUnsupportedCommand(CoderTest& test) {
  const char* name = "unsupported command";
  UnsupportedCommand command(7, "clFinish");
  command.m_Key = 3;
  const UnsupportedCommandSerializer serializer(command);
  const std::vector<char> bytes(serializer.Data(), serializer.Data() + serializer.Size());
  test.Check(name, "key, thread, length of the name and the name",
             bytes == Join({Bytes(uint64_t{3}, uint32_t{7}, uint64_t{8}), Text("clFinish")}));
  test.Check(name, "identifier",
             serializer.Id() == 0x100001 &&
                 command.GetId() == CommandId::ID_META_UNSUPPORTED_COMMAND);

  UnsupportedCommand decoded;
  Decode(bytes.data(), decoded);
  test.Check(name, "decoded as encoded",
             decoded.m_Key == 3 && decoded.m_ThreadId == 7 && decoded.m_Name == "clFinish");
}

void TestBlockingCallReturnedCommand(CoderTest& test) {
  const char* name = "blocking call returned";
  BlockingCallReturnedCommand command(7, 5);
  command.m_Key = 9;
  const BlockingCallReturnedCommandSerializer serializer(command);
  const std::vector<char> bytes(serializer.Data(), serializer.Data() + serializer.Size());
  test.Check(name, "key, thread and key of the call",
             bytes == Bytes(uint64_t{9}, uint32_t{7}, uint64_t{5}));
  test.Check(name, "identifier",
             serializer.Id() == 0x100002 &&
                 command.GetId() == CommandId::ID_META_BLOCKING_CALL_RETURNED);

  BlockingCallReturnedCommand decoded;
  Decode(bytes.data(), decoded);
  test.Check(name, "decoded as encoded",
             decoded.m_Key == 9 && decoded.m_ThreadId == 7 && decoded.m_CallKey == 5);
}

void TestUsmMemoryUpdateCommand(CoderTest& test) {
  const char* name = "USM memory update";
  UsmMemoryUpdateCommand command(7);
  command.m_Key = 9;
  command.m_Address = 0x1000;
  command.m_WriterEvents = {4};
  auto& region = command.m_Regions.emplace_back();
  region.Offset = 0x2000;
  region.Data.HasValue = true;
  region.Data.Data = {1, 2};
  const UsmMemoryUpdateCommandSerializer serializer(command);
  const std::vector<char> bytes(serializer.Data(), serializer.Data() + serializer.Size());
  test.Check(name, "key, thread, address, writer events and regions",
             bytes == Bytes(uint64_t{9}, uint32_t{7}, uint64_t{0x1000}, uint64_t{1}, uint64_t{4},
                            uint64_t{1}, uint64_t{0x2000}, uint8_t{1}, uint64_t{2}, uint8_t{1},
                            uint8_t{2}));
  test.Check(name, "identifier",
             serializer.Id() == 0x100003 &&
                 command.GetId() == CommandId::ID_META_USM_MEMORY_UPDATE);

  UsmMemoryUpdateCommand decoded;
  Decode(bytes.data(), decoded);
  test.Check(name, "decoded as encoded",
             decoded.m_Key == 9 && decoded.m_ThreadId == 7 && decoded.m_Address == 0x1000 &&
                 decoded.m_WriterEvents == std::vector<uint64_t>{4} &&
                 decoded.m_Regions.size() == 1 && decoded.m_Regions[0].Offset == 0x2000 &&
                 decoded.m_Regions[0].Data.Data == std::vector<uint8_t>{1, 2});

  const uint64_t tooMany = std::numeric_limits<uint64_t>::max();
  auto refused = [](const std::vector<char>& encoded) {
    try {
      UsmMemoryUpdateCommand command;
      Decode(encoded.data(), command);
    } catch (const std::runtime_error&) {
      return true;
    }
    return false;
  };
  test.Check(name, "more writer events than fit into memory are refused",
             refused(Bytes(uint64_t{9}, uint32_t{7}, uint64_t{0x1000}, tooMany)));
  test.Check(name, "more regions than fit into memory are refused",
             refused(Bytes(uint64_t{9}, uint32_t{7}, uint64_t{0x1000}, uint64_t{0}, tooMany)));
}

void TestUsmWriterEventCommand(CoderTest& test) {
  const char* name = "USM writer event";
  UsmWriterEventCommand command(7);
  command.m_Key = 9;
  command.m_Released = 3;
  command.m_Queue.Key = 4;
  command.m_Event.Key = 5;
  const UsmWriterEventCommandSerializer serializer(command);
  const std::vector<char> bytes(serializer.Data(), serializer.Data() + serializer.Size());
  test.Check(name, "key, thread, released command, queue and event",
             bytes == Bytes(uint64_t{9}, uint32_t{7}, uint64_t{3}, uint64_t{4}, uint64_t{5}));
  test.Check(name, "identifier",
             serializer.Id() == 0x100004 && command.GetId() == CommandId::ID_META_USM_WRITER_EVENT);

  UsmWriterEventCommand decoded;
  Decode(bytes.data(), decoded);
  test.Check(name, "decoded as encoded",
             decoded.m_Key == 9 && decoded.m_ThreadId == 7 && decoded.m_Released == 3 &&
                 decoded.m_Queue.Key == 4 && decoded.m_Event.Key == 5);
}

void TestBufferContentsCommand(CoderTest& test) {
  const char* name = "buffer contents";
  BufferContentsCommand command(7);
  command.m_Key = 9;
  command.m_Queue.Key = 4;
  command.m_Buffer.Key = 5;
  command.m_Data.HasValue = true;
  command.m_Data.Data = {1, 2};
  const BufferContentsCommandSerializer serializer(command);
  const std::vector<char> bytes(serializer.Data(), serializer.Data() + serializer.Size());
  test.Check(name, "key, thread, queue, buffer and bytes",
             bytes == Bytes(uint64_t{9}, uint32_t{7}, uint64_t{4}, uint64_t{5}, uint8_t{1},
                            uint64_t{2}, uint8_t{1}, uint8_t{2}));
  test.Check(name, "identifier",
             serializer.Id() == 0x100005 && command.GetId() == CommandId::ID_META_BUFFER_CONTENTS);

  BufferContentsCommand decoded;
  Decode(bytes.data(), decoded);
  test.Check(name, "decoded as encoded",
             decoded.m_Key == 9 && decoded.m_ThreadId == 7 && decoded.m_Queue.Key == 4 &&
                 decoded.m_Buffer.Key == 5 && decoded.m_Data.Data == std::vector<uint8_t>{1, 2});
}

} // namespace

} // namespace gits::opencl

int main(int argc, char** argv) {
  using namespace gits::opencl;
  // Every pass fills the commands with other arguments.
  const unsigned passes =
      argc > 1 ? static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)) : 200;

  CoderTest test(20261126);
  TestValuesAndHandles(test);
  TestArrays(test);
  TestArrayOfArrays(test);
  TestProgramBinaries(test);
  TestContextProperties(test);
  TestGlObject(test);
  TestMemProperties(test);
  TestDevicePartitionProperties(test);
  TestExternalMemoryProperties(test);
  TestSemaphoreProperties(test);
  TestExportedHandle(test);
  TestBufferRegion(test);
  TestNullTerminatedStrings(test);
  TestBuildOptions(test);
  TestImageFormat(test);
  TestImageDesc(test);
  TestImageSize(test);
  TestMappedPointer(test);
  TestSvmPointer(test);
  TestSvmPointerArray(test);
  TestSvmOrHostPointer(test);
  TestKernelExecInfo(test);
  TestInfoQuery(test);
  TestKernelArgValue(test);
  TestUnsupportedCommand(test);
  TestBlockingCallReturnedCommand(test);
  TestUsmMemoryUpdateCommand(test);
  TestUsmWriterEventCommand(test);
  TestBufferContentsCommand(test);

  unsigned commands = 0;
  for (unsigned pass = 0; pass < passes; ++pass) {
    commands = RunCommandRoundTrips(test);
  }
  if (commands == 0) {
    test.Check("commands", "no command is enabled for capture", false);
  }

  if (test.Failures() != 0) {
    std::cout << test.Failures() << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All command coder tests passed: " << commands << " commands, " << passes
            << " round trips each" << std::endl;
  return 0;
}

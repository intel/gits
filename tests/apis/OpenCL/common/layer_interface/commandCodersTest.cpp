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

#include <catch2/catch_test_macros.hpp>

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

TEST_CASE("OpenCL command coders: values and handles", "[OpenCL][commandCoders]") {
  UNSCOPED_INFO("a value is its bytes");
  CHECK(EncodeArgument(Argument<cl_uint>(0x01020304)) == Bytes(cl_uint{0x01020304}));
  HandleArgument<cl_mem> handle(reinterpret_cast<cl_mem>(uintptr_t{0x1234}));
  handle.Key = 77;
  UNSCOPED_INFO("a handle is its key");
  CHECK(EncodeArgument(handle) == Bytes(GITSKey{77}));
  UNSCOPED_INFO("a pointer value is 64 bits wide");
  CHECK(EncodeArgument(PointerArgument(0x1234)) == Bytes(uint64_t{0x1234}));
  // The generators give a size_t the type uint64_t and an intptr_t the type int64_t, so
  // that such a number takes 64 bits whatever its width in the process.
  UNSCOPED_INFO("a size is 64 bits wide");
  CHECK(EncodeArgument(Argument<uint64_t>(uint32_t{0x89ABCDEF})) == Bytes(uint64_t{0x89ABCDEF}));
  UNSCOPED_INFO("a signed number as wide as a pointer keeps its sign in 64 bits");
  CHECK(EncodeArgument(Argument<int64_t>(int32_t{-2})) == Bytes(int64_t{-2}));
}

TEST_CASE("OpenCL command coders: arrays", "[OpenCL][commandCoders]") {
  const cl_uint numbers[] = {7, 8, 9};
  UNSCOPED_INFO("a null pointer is one byte");
  CHECK(EncodeArgument(ArrayArgument<cl_uint>(nullptr, 3)) == Bytes(ABSENT));
  UNSCOPED_INFO("no elements differ from a null pointer");
  CHECK(EncodeArgument(ArrayArgument<cl_uint>(numbers, 0)) == Bytes(PRESENT, uint64_t{0}));
  UNSCOPED_INFO("elements follow their count");
  CHECK(EncodeArgument(ArrayArgument<cl_uint>(numbers, 3)) ==
        Bytes(PRESENT, uint64_t{3}, cl_uint{7}, cl_uint{8}, cl_uint{9}));
  UNSCOPED_INFO("a string keeps its terminator");
  CHECK(EncodeArgument(ArrayArgument<char>("ab", NullTerminated)) ==
        Join({Bytes(PRESENT, uint64_t{3}), Text(std::string("ab\0", 3))}));
  UNSCOPED_INFO("a null string is one byte");
  CHECK(EncodeArgument(ArrayArgument<char>(nullptr, NullTerminated)) == Bytes(ABSENT));
  const cl_queue_properties list[] = {CL_QUEUE_PROPERTIES, 2, CL_QUEUE_SIZE, 0, 0, 99};
  UNSCOPED_INFO("a list ends with the name zero, not with a value zero");
  CHECK(EncodeArgument(ArrayArgument<cl_queue_properties>(list, ZeroTerminatedList)) ==
        Bytes(PRESENT, uint64_t{5}, cl_queue_properties{CL_QUEUE_PROPERTIES},
              cl_queue_properties{2}, cl_queue_properties{CL_QUEUE_SIZE}, cl_queue_properties{0},
              cl_queue_properties{0}));
  ArrayArgument<cl_uint> written;
  written.Capture(numbers, 2);
  UNSCOPED_INFO("what a command wrote is captured");
  CHECK(EncodeArgument(written) == Bytes(PRESENT, uint64_t{2}, cl_uint{7}, cl_uint{8}));
  // The wrapper captures the origin of a region of a mipmapped 2D image array or 3D image
  // again, with the mip level as the fourth coordinate (ImageOriginCount).
  const size_t origin[] = {1, 2, 3, 1};
  ArrayArgument<uint64_t> imageOrigin(origin, 3);
  imageOrigin.Capture(origin, 4);
  bool consumedAll = false;
  const auto decodedOrigin =
      DecodeArgument<ArrayArgument<uint64_t>>(EncodeArgument(imageOrigin), consumedAll);
  UNSCOPED_INFO("an origin keeps its mip level");
  CHECK((consumedAll && decodedOrigin.HasValue &&
         decodedOrigin.Data == std::vector<uint64_t>{1, 2, 3, 1}));

  const cl_event events[] = {reinterpret_cast<cl_event>(uintptr_t{0x10}),
                             reinterpret_cast<cl_event>(uintptr_t{0x20})};
  HandleArrayArgument<cl_event> handles(events, 2);
  UNSCOPED_INFO("handles get a key each");
  CHECK(handles.Key.size() == 2);
  handles.Key = {5, 6};
  UNSCOPED_INFO("handles are their keys");
  CHECK(EncodeArgument(handles) == Bytes(PRESENT, uint64_t{2}, GITSKey{5}, GITSKey{6}));
  UNSCOPED_INFO("null handles are one byte");
  CHECK(EncodeArgument(HandleArrayArgument<cl_event>(nullptr, 2)) == Bytes(ABSENT));
}

TEST_CASE("OpenCL command coders: array of arrays", "[OpenCL][commandCoders]") {
  const char* strings[] = {"abc", "defgh", nullptr, "ij"};
  const size_t lengths[] = {0, 2, 5, 2};
  UNSCOPED_INFO("lengths, terminators and a null string");
  CHECK(EncodeArgument(ArrayOfArrays<char>(strings, 4, lengths)) ==
        Join({Bytes(PRESENT, uint64_t{4}, PRESENT, uint64_t{3}), Text("abc"),
              Bytes(PRESENT, uint64_t{2}), Text("de"), Bytes(ABSENT, PRESENT, uint64_t{2}),
              Text("ij")}));
  const ArrayOfArrays<char> terminated(strings, 2, nullptr);
  REQUIRE(terminated.Value.size() == 2);
  UNSCOPED_INFO("strings without lengths end at their terminators");
  CHECK((terminated.Value[0].Data.size() == 3 && terminated.Value[1].Data.size() == 5));
  const uint8_t binary[] = {7, 0, 9};
  const uint8_t* binaries[] = {binary, binary};
  const size_t binaryLengths[] = {3, 0};
  const ArrayOfArrays<uint8_t> loaded(binaries, 2, binaryLengths);
  REQUIRE(loaded.Value.size() == 2);
  UNSCOPED_INFO("a binary has the length given, zero bytes among it and no terminator");
  CHECK((loaded.Value[0].Data.size() == 3 && loaded.Value[1].HasValue &&
         loaded.Value[1].Data.empty()));
  UNSCOPED_INFO("a null pointer is one byte");
  CHECK(EncodeArgument(ArrayOfArrays<char>(nullptr, 4, lengths)) == Bytes(ABSENT));
}

TEST_CASE("OpenCL command coders: program binaries", "[OpenCL][commandCoders]") {
  const uint8_t binary[] = {7, 0, 9};
  const uint8_t* binaries[] = {binary, nullptr};
  const size_t lengths[] = {3, 0};
  ProgramBinariesArgument arg(binaries, 2, lengths);
  UNSCOPED_INFO("no binary came from a program before the recorder looked");
  CHECK(arg.SourcePrograms.empty());
  UNSCOPED_INFO("a binary of no program names the program 0");
  CHECK(EncodeArgument(arg) == Bytes(PRESENT, uint64_t{2}, PRESENT, uint64_t{3}, uint8_t{7},
                                     uint8_t{0}, uint8_t{9}, ABSENT, GITSKey{0}, uint32_t{0},
                                     GITSKey{0}, uint32_t{0}));
  arg.SourcePrograms = {12, 0};
  arg.SourceIndices = {1, 0};
  UNSCOPED_INFO("the program and the index follow the binaries");
  CHECK(EncodeArgument(arg) == Bytes(PRESENT, uint64_t{2}, PRESENT, uint64_t{3}, uint8_t{7},
                                     uint8_t{0}, uint8_t{9}, ABSENT, GITSKey{12}, uint32_t{1},
                                     GITSKey{0}, uint32_t{0}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<ProgramBinariesArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
  UNSCOPED_INFO("a null pointer is one byte");
  CHECK(EncodeArgument(ProgramBinariesArgument(nullptr, 2, lengths)) == Bytes(ABSENT));
}

TEST_CASE("OpenCL command coders: context properties", "[OpenCL][commandCoders]") {
  const cl_platform_id platform = reinterpret_cast<cl_platform_id>(uintptr_t{0x4000});
  const cl_context_properties properties[] = {CL_CONTEXT_INTEROP_USER_SYNC,
                                              CL_CONTEXT_PLATFORM,
                                              CL_CONTEXT_PLATFORM,
                                              reinterpret_cast<cl_context_properties>(platform),
                                              0,
                                              99};
  ContextPropertiesArgument arg(properties);
  UNSCOPED_INFO("the list ends with the name zero");
  CHECK(arg.Value.size() == 5);
  UNSCOPED_INFO("the platform is found by its name");
  CHECK(arg.GetPlatform() == platform);
  arg.PlatformKey = 42;
  UNSCOPED_INFO("the key stands for the platform, a value that looks like the name stays");
  CHECK(EncodeArgument(arg) == Bytes(PRESENT, uint64_t{5}, int64_t{CL_CONTEXT_INTEROP_USER_SYNC},
                                     int64_t{CL_CONTEXT_PLATFORM}, int64_t{CL_CONTEXT_PLATFORM},
                                     int64_t{42}, int64_t{0}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<ContextPropertiesArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
  UNSCOPED_INFO("a null pointer is one byte");
  CHECK(EncodeArgument(ContextPropertiesArgument(nullptr)) == Bytes(ABSENT));
  UNSCOPED_INFO("a list without a platform has none");
  CHECK(ContextPropertiesArgument(properties + 4).GetPlatform() == nullptr);

  const cl_context_properties shared[] = {CL_CONTEXT_PLATFORM,
                                          reinterpret_cast<cl_context_properties>(platform),
                                          CL_GL_CONTEXT_KHR,
                                          0x5000,
                                          CL_WGL_HDC_KHR,
                                          0x6000,
                                          0};
  ContextPropertiesArgument withGl(shared);
  UNSCOPED_INFO("the OpenGL context is found by its name");
  CHECK(GlContextOfContextProperties(withGl.Value.data(), withGl.Value.size()) ==
        reinterpret_cast<const void*>(uintptr_t{0x5000}));
  withGl.PlatformKey = 42;
  withGl.GlContextKey = 7;
  UNSCOPED_INFO("a key stands for the OpenGL context, the device context stays");
  CHECK(EncodeArgument(withGl) == Bytes(PRESENT, uint64_t{7}, int64_t{CL_CONTEXT_PLATFORM},
                                        int64_t{42}, int64_t{CL_GL_CONTEXT_KHR}, int64_t{7},
                                        int64_t{CL_WGL_HDC_KHR}, int64_t{0x6000}, int64_t{0}));
  const auto decodedGl =
      DecodeArgument<ContextPropertiesArgument>(EncodeArgument(withGl), consumedAll);
  UNSCOPED_INFO("the key of the OpenGL context is decoded");
  CHECK((consumedAll && Equal(withGl, decodedGl) && decodedGl.GlContextKey == 7));
  UNSCOPED_INFO("a list without an OpenGL context has none");
  CHECK((GlContextOfContextProperties(properties) == nullptr &&
         GlContextOfContextProperties(shared, 3) == nullptr));
}

TEST_CASE("OpenCL command coders: object of OpenGL", "[OpenCL][commandCoders]") {
  GlObjectArgument<cl_GLuint> texture(5);
  texture.Key = 77;
  UNSCOPED_INFO("the stream holds the key the OpenGL backend gave the object");
  CHECK(EncodeArgument(texture) == Bytes(GITSKey{77}));
  bool consumedAll = false;
  const auto decoded =
      DecodeArgument<GlObjectArgument<cl_GLuint>>(EncodeArgument(texture), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(texture, decoded)));
  GlObjectArgument<cl_GLsync> sync(reinterpret_cast<cl_GLsync>(uintptr_t{0x7000}));
  sync.Key = 78;
  const auto decodedSync =
      DecodeArgument<GlObjectArgument<cl_GLsync>>(EncodeArgument(sync), consumedAll);
  UNSCOPED_INFO("a sync object as well");
  CHECK((consumedAll && Equal(sync, decodedSync)));
}

TEST_CASE("OpenCL command coders: memory properties", "[OpenCL][commandCoders]") {
  const cl_mem_properties device = 0x4000;
  const cl_mem_properties properties[] = {
      CL_MEM_DEVICE_HANDLE_LIST_KHR, device, device + 1, CL_MEM_DEVICE_HANDLE_LIST_END_KHR,
      CL_MEM_DEVICE_ID_INTEL,        device, 0,          99};
  MemPropertiesArgument arg(properties);
  UNSCOPED_INFO("the list ends with the name zero after the list of devices");
  CHECK(arg.Value.size() == 7);
  UNSCOPED_INFO("the devices are found in their places");
  CHECK(arg.DevicePlaces() == std::vector<size_t>{1, 2, 5});
  arg.DeviceKeys = {41, 42, 43};
  UNSCOPED_INFO("the keys stand for the devices");
  CHECK(EncodeArgument(arg) == Bytes(PRESENT, uint64_t{7}, uint64_t{CL_MEM_DEVICE_HANDLE_LIST_KHR},
                                     uint64_t{41}, uint64_t{42},
                                     uint64_t{CL_MEM_DEVICE_HANDLE_LIST_END_KHR},
                                     uint64_t{CL_MEM_DEVICE_ID_INTEL}, uint64_t{43}, uint64_t{0}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<MemPropertiesArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
  UNSCOPED_INFO("a null pointer is one byte");
  CHECK(EncodeArgument(MemPropertiesArgument(nullptr)) == Bytes(ABSENT));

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
  UNSCOPED_INFO("Intel's flags add CL_MEM_FLAGS of the properties to the flags");
  CHECK((IntelMemFlags(CL_MEM_READ_ONLY, intel) == (CL_MEM_READ_ONLY | CL_MEM_USE_HOST_PTR)));
  UNSCOPED_INFO("Intel's flags take no device and no element after the end for CL_MEM_FLAGS");
  CHECK((IntelMemFlags(0, intel, 6) == 0 && IntelMemFlags(0, nullptr) == 0));
}

TEST_CASE("OpenCL command coders: device partition properties", "[OpenCL][commandCoders]") {
  const cl_device_partition_property equally[] = {CL_DEVICE_PARTITION_EQUALLY, 4, 0, 99};
  const cl_device_partition_property byCounts[] = {CL_DEVICE_PARTITION_BY_COUNTS,          3, 1,
                                                   CL_DEVICE_PARTITION_BY_COUNTS_LIST_END, 0, 99};
  const cl_device_partition_property noCounts[] = {CL_DEVICE_PARTITION_BY_COUNTS,
                                                   CL_DEVICE_PARTITION_BY_COUNTS_LIST_END, 0, 99};
  const cl_device_partition_property affinity[] = {
      CL_DEVICE_PARTITION_BY_AFFINITY_DOMAIN, CL_DEVICE_AFFINITY_DOMAIN_NEXT_PARTITIONABLE, 0, 99};
  UNSCOPED_INFO("a partition type with a value ends after the value");
  CHECK((DevicePartitionPropertiesArgument(equally).Value.size() == 3 &&
         DevicePartitionPropertiesArgument(affinity).Value.size() == 3));
  const DevicePartitionPropertiesArgument arg(byCounts);
  UNSCOPED_INFO("the counts end with their own end before the end of the properties");
  CHECK((arg.Value.size() == 5 && DevicePartitionPropertiesArgument(noCounts).Value.size() == 3));
  const cl_device_partition_property byNames[] = {CL_DEVICE_PARTITION_BY_NAMES_INTEL,   0, 2,
                                                  CL_PARTITION_BY_NAMES_LIST_END_INTEL, 0, 99};
  UNSCOPED_INFO("the names, zero among them, end with their own end");
  CHECK(DevicePartitionPropertiesArgument(byNames).Value ==
        std::vector<cl_device_partition_property>(std::begin(byNames), std::end(byNames) - 1));
  UNSCOPED_INFO("the elements are 64 bits wide each");
  CHECK(EncodeArgument(arg) == Bytes(PRESENT, uint64_t{5}, int64_t{CL_DEVICE_PARTITION_BY_COUNTS},
                                     int64_t{3}, int64_t{1},
                                     int64_t{CL_DEVICE_PARTITION_BY_COUNTS_LIST_END}, int64_t{0}));
  bool consumedAll = false;
  const auto decoded =
      DecodeArgument<DevicePartitionPropertiesArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
  UNSCOPED_INFO("a null pointer is one byte");
  CHECK(EncodeArgument(DevicePartitionPropertiesArgument(nullptr)) == Bytes(ABSENT));

  const cl_device_partition_property_ext extNames[] = {CL_DEVICE_PARTITION_BY_NAMES_EXT,   0, 2,
                                                       CL_PARTITION_BY_NAMES_LIST_END_EXT, 0, 99};
  const DevicePartitionPropertiesExtArgument ext(extNames);
  UNSCOPED_INFO("the names of cl_ext_device_fission, zero among them, end with their own end");
  CHECK(ext.Value == std::vector<cl_device_partition_property_ext>(std::begin(extNames),
                                                                   std::end(extNames) - 1));
  const cl_device_partition_property_ext extCounts[] = {CL_DEVICE_PARTITION_BY_COUNTS_EXT,   3, 1,
                                                        CL_PARTITION_BY_COUNTS_LIST_END_EXT, 0, 99};
  UNSCOPED_INFO("the counts of cl_ext_device_fission end with their own end");
  CHECK(DevicePartitionPropertiesExtArgument(extCounts).Value.size() == 5);
  UNSCOPED_INFO("the elements of cl_ext_device_fission are 64 bits wide each");
  CHECK(EncodeArgument(ext) == Bytes(PRESENT, uint64_t{5},
                                     int64_t{CL_DEVICE_PARTITION_BY_NAMES_EXT}, int64_t{0},
                                     int64_t{2}, int64_t{-1}, int64_t{0}));
  const auto decodedExt =
      DecodeArgument<DevicePartitionPropertiesExtArgument>(EncodeArgument(ext), consumedAll);
  UNSCOPED_INFO("cl_ext_device_fission: decoded as encoded");
  CHECK((consumedAll && Equal(ext, decodedExt)));
}

TEST_CASE("OpenCL command coders: external memory properties", "[OpenCL][commandCoders]") {
  const cl_mem_properties properties[] = {CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR,
                                          0x1234,
                                          CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KMT_KHR,
                                          0,
                                          CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_FD_KHR,
                                          7,
                                          0};
  MemPropertiesArgument arg(properties);
  UNSCOPED_INFO("the handles are found in their places");
  CHECK((arg.HandlePlaces() == std::vector<size_t>{1, 3} && arg.DevicePlaces().empty()));
  arg.ExportKeys = {51, 0};
  UNSCOPED_INFO("the export keys stand for the handles, and a descriptor is not held");
  CHECK(EncodeArgument(arg) ==
        Bytes(PRESENT, uint64_t{7}, uint64_t{CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR},
              uint64_t{51}, uint64_t{CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KMT_KHR}, uint64_t{0},
              uint64_t{CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_FD_KHR}, uint64_t{0}, uint64_t{0}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<MemPropertiesArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded) && decoded.ExportKeys == std::vector<GITSKey>{51, 0}));
}

TEST_CASE("OpenCL command coders: semaphore properties", "[OpenCL][commandCoders]") {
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
  UNSCOPED_INFO("the list ends with the name zero after the lists");
  CHECK(arg.Value.size() == std::size(properties));
  UNSCOPED_INFO("the devices are found in their places, the handle types are numbers");
  CHECK((arg.DevicePlaces() == std::vector<size_t>{3} &&
         arg.HandlePlaces() == std::vector<size_t>{9}));
  arg.DeviceKeys = {61};
  arg.ExportKeys = {62};
  bool consumedAll = false;
  const auto decoded =
      DecodeArgument<SemaphorePropertiesArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded, without the fence");
  CHECK((consumedAll && Equal(arg, decoded) && decoded.Value[11] == 0 &&
         decoded.Value[6] == CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR));
}

TEST_CASE("OpenCL command coders: exported handle", "[OpenCL][commandCoders]") {
  void* handle = nullptr;
  const ExportedHandleArgument arg(&handle, sizeof(handle));
  UNSCOPED_INFO("the stream holds the size and not the handle");
  CHECK(EncodeArgument(arg) == Bytes(PRESENT, uint64_t{sizeof(handle)}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<ExportedHandleArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
  handle = reinterpret_cast<void*>(uintptr_t{0x88});
  UNSCOPED_INFO("the handle written is read from the memory");
  CHECK(arg.GetHandle() == handle);
  UNSCOPED_INFO("memory too small holds no handle");
  CHECK(ExportedHandleArgument(&handle, 4).GetHandle() == nullptr);
  UNSCOPED_INFO("a null pointer is one byte");
  CHECK(EncodeArgument(ExportedHandleArgument(nullptr, 8)) == Bytes(ABSENT));
}

TEST_CASE("OpenCL command coders: buffer region", "[OpenCL][commandCoders]") {
  const cl_buffer_region region = {256, 0x100000000ull};
  const BufferRegionArgument arg(&region, CL_BUFFER_CREATE_TYPE_REGION);
  UNSCOPED_INFO("origin and size are 64 bits wide each");
  CHECK(EncodeArgument(arg) == Bytes(PRESENT, uint64_t{256}, uint64_t{0x100000000ull}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<BufferRegionArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
  UNSCOPED_INFO("a null pointer is one byte");
  CHECK(EncodeArgument(BufferRegionArgument(nullptr, CL_BUFFER_CREATE_TYPE_REGION)) ==
        Bytes(ABSENT));
  UNSCOPED_INFO("a type that is not a region is not read through");
  CHECK(EncodeArgument(BufferRegionArgument(&region, 0)) == Bytes(ABSENT));
}

TEST_CASE("OpenCL command coders: null-terminated strings", "[OpenCL][commandCoders]") {
  const char* const names[] = {"a.h", "dir/b.h"};
  const ArrayOfArrays<char> arg(names, 2);
  UNSCOPED_INFO("each string is held with its terminator");
  CHECK((arg.HasValue && arg.Value.size() == 2 && arg.Value[0].Data.size() == 4 &&
         arg.Value[1].Data.size() == 8 && arg.Value[1].Data.back() == '\0'));
  UNSCOPED_INFO("a null array is not held");
  CHECK(!ArrayOfArrays<char>(nullptr, 2).HasValue);
  bool consumedAll = false;
  const auto decoded = DecodeArgument<ArrayOfArrays<char>>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
}

TEST_CASE("OpenCL command coders: build options", "[OpenCL][commandCoders]") {
  const char* options = "-cl-fast-relaxed-math -IC:/headers -I \"C:/a b\" -DX=1 -I\t/usr/include";
  const std::vector<IncludeDirectoryOption> found = FindIncludeDirectories(options);
  UNSCOPED_INFO("include directories are found with and without spaces and quotes");
  CHECK(
      (found.size() == 3 && found[0].Path == "C:/headers" && found[1].Path == "C:/a b" &&
       found[2].Path == "/usr/include" &&
       std::string(options).substr(found[1].Begin, found[1].End - found[1].Begin) == "\"C:/a b\""));
  UNSCOPED_INFO("other options are not include directories");
  CHECK((FindIncludeDirectories(nullptr).empty() && FindIncludeDirectories("").empty() &&
         FindIncludeDirectories("-DNAME=-Ivalue -cl-std=CL2.0 -Werror -I").empty()));
  const std::vector<IncludeDirectoryOption> quoted =
      FindIncludeDirectories("-DMSG=\"hello -Iheaders world\" -Ireal -DQ=\\\" -Iescaped");
  UNSCOPED_INFO("an -I in quotes is not an include directory, one after an escaped quote is");
  CHECK((quoted.size() == 2 && quoted[0].Path == "real" && quoted[1].Path == "escaped"));
  UNSCOPED_INFO("the directories that have a path are replaced, one with a space in quotes");
  CHECK(ReplaceIncludeDirectories(options, {"D:/x y", std::nullopt, "E:/z"}) ==
        "-cl-fast-relaxed-math -I\"D:/x y\" -I \"C:/a b\" -DX=1 -I\tE:/z");
  UNSCOPED_INFO("options without directories stay as they are");
  CHECK(ReplaceIncludeDirectories("-Werror", {}) == "-Werror");
  const auto at = [](const std::optional<IncludeDirectoryPlace>& place, size_t group,
                     const char* relative) {
    return place && place->Group == group && place->Relative == relative;
  };
  const auto nested = PlaceIncludeDirectories(
      {"include/sub", "include", "include/sub/deeper", "include/", "C:/abs", "D:/other"},
      std::vector<bool>(6, true));
  UNSCOPED_INFO("a directory in another is at its path from that one, the same at the same");
  CHECK((nested.size() == 6 && at(nested[0], 0, "sub") && at(nested[1], 0, ".") &&
         at(nested[2], 0, "sub/deeper") && at(nested[3], 0, ".") && at(nested[4], 1, ".") &&
         at(nested[5], 2, ".")));
  const auto siblings = PlaceIncludeDirectories(
      {"project/a", "project/b", "C:/x/inc", "C:/y/z", "../up/c", "../up/d"},
      std::vector<bool>(6, true));
  UNSCOPED_INFO("siblings are at their paths from the directory they share");
  CHECK((at(siblings[0], 0, "a") && at(siblings[1], 0, "b") && at(siblings[2], 1, "x/inc") &&
         at(siblings[3], 1, "y/z") && at(siblings[4], 2, "c") && at(siblings[5], 2, "d")));
  const auto spelled = PlaceIncludeDirectories(
      {"C:/Inc", "c:\\inc\\Sub\\", "./inc/x/../y", "inc", "../shared", "../../z"},
      std::vector<bool>(6, true));
  UNSCOPED_INFO("paths are compared lexically normal and without case; relative ones are not "
                "grouped with absolute ones, nor with those that begin with other \"..\"");
  CHECK((at(spelled[0], 0, ".") && at(spelled[1], 0, "Sub") && at(spelled[2], 1, "y") &&
         at(spelled[3], 1, ".") && at(spelled[4], 2, ".") && at(spelled[5], 3, ".")));
  const auto notHeld = PlaceIncludeDirectories({"include", "include/sub"}, {false, true});
  UNSCOPED_INFO("a directory whose files the stream does not hold has no place");
  CHECK((!notHeld[0] && at(notHeld[1], 0, ".")));

  BuildOptionsArgument arg(options);
  arg.Directories.resize(2);
  arg.Directories[0].HasValue = true;
  arg.Directories[0].Files.push_back({"sub/a.h", {'#', '1'}});
  const std::string text(options, std::strlen(options) + 1);
  UNSCOPED_INFO("the options, then whether each directory has files, and their names and bytes");
  CHECK(EncodeArgument(arg) ==
        Join({Bytes(PRESENT, uint64_t{text.size()}), Text(text),
              Bytes(uint64_t{2}, PRESENT, uint64_t{1}, uint64_t{7}), Text("sub/a.h"),
              Bytes(uint64_t{2}), Text("#1"), Bytes(ABSENT)}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<BuildOptionsArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
  const std::string plain("-Werror", sizeof("-Werror"));
  const uint64_t tooMany = std::numeric_limits<uint64_t>::max();
  UNSCOPED_INFO("more directories than fit into memory are refused");
  CHECK(DecodeIsRefused<BuildOptionsArgument>(
      Join({Bytes(PRESENT, uint64_t{plain.size()}), Text(plain), Bytes(tooMany)})));
  UNSCOPED_INFO("more files than fit into memory are refused");
  CHECK(DecodeIsRefused<BuildOptionsArgument>(
      Join({Bytes(PRESENT, uint64_t{plain.size()}), Text(plain),
            Bytes(uint64_t{1}, PRESENT, tooMany)})));
}

TEST_CASE("OpenCL command coders: image format", "[OpenCL][commandCoders]") {
  const cl_image_format format = {CL_RGBA, CL_UNORM_INT8};
  const ImageFormatArgument arg(&format);
  UNSCOPED_INFO("the order and the type are 32 bits wide each");
  CHECK(EncodeArgument(arg) == Bytes(PRESENT, uint32_t{CL_RGBA}, uint32_t{CL_UNORM_INT8}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<ImageFormatArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
  UNSCOPED_INFO("a null pointer is one byte");
  CHECK(EncodeArgument(ImageFormatArgument(nullptr)) == Bytes(ABSENT));

  const std::vector<cl_image_format> formats = {{CL_R, CL_FLOAT}, {CL_RG, CL_HALF_FLOAT}};
  ArrayArgument<cl_image_format> array(formats.data(), formats.size());
  UNSCOPED_INFO("an array of them holds each as its two numbers");
  CHECK(EncodeArgument(array) == Bytes(PRESENT, uint64_t{2}, uint32_t{CL_R}, uint32_t{CL_FLOAT},
                                       uint32_t{CL_RG}, uint32_t{CL_HALF_FLOAT}));
}

TEST_CASE("OpenCL command coders: image description", "[OpenCL][commandCoders]") {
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
  UNSCOPED_INFO("the type, six sizes of 64 bits, the counts and the key of the object");
  CHECK(EncodeArgument(arg) == Bytes(PRESENT, uint32_t{CL_MEM_OBJECT_IMAGE3D}, uint64_t{5},
                                     uint64_t{6}, uint64_t{7}, uint64_t{8}, uint64_t{9},
                                     uint64_t{10}, uint32_t{11}, uint32_t{12},
                                     uint64_t{0x100000001ull}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<ImageDescArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
  UNSCOPED_INFO("a null pointer is one byte");
  CHECK(EncodeArgument(ImageDescArgument(nullptr)) == Bytes(ABSENT));
}

TEST_CASE("OpenCL command coders: image size", "[OpenCL][commandCoders]") {
  UNSCOPED_INFO("a pixel of an unpacked format has its channels");
  CHECK((ImageElementSize(CL_RGBA, CL_UNORM_INT8) == 4 &&
         ImageElementSize(CL_RG, CL_HALF_FLOAT) == 4 && ImageElementSize(CL_R, CL_FLOAT) == 4 &&
         ImageElementSize(CL_RGBA, CL_SIGNED_INT32) == 16 &&
         ImageElementSize(CL_RGB, CL_UNORM_SHORT_565) == 2 &&
         ImageElementSize(CL_RGBx, CL_UNORM_INT_101010) == 4 &&
         ImageElementSize(CL_RGBA, CL_UNORM_INT_101010_2) == 4 &&
         ImageElementSize(CL_DEPTH, CL_FLOAT) == 4 &&
         ImageElementSize(CL_DEPTH_STENCIL, CL_UNORM_INT24) == 4));
  UNSCOPED_INFO("a format the table lacks has no size");
  CHECK((ImageElementSize(CL_RGBA, CL_UNORM_SHORT_565) == 0 &&
         ImageElementSize(CL_RGB, CL_UNORM_INT_101010_2) == 0 &&
         ImageElementSize(0, CL_FLOAT) == 0 && ImageElementSize(CL_R, 0) == 0));
  // 3 pixels of 4 bytes in a row, rows 16 bytes apart.
  UNSCOPED_INFO("the last row is not padded");
  CHECK(ImageRegionExtent(4, 3, 2, 1, 16, 0) == 28);
  UNSCOPED_INFO("without pitches the rows follow each other");
  CHECK(ImageRegionExtent(4, 3, 2, 2, 0, 0) == 48);
  UNSCOPED_INFO("slices are a pitch apart");
  CHECK(ImageRegionExtent(4, 3, 2, 3, 12, 100) == 2 * 100 + 12 + 12);
  UNSCOPED_INFO("an empty region has no bytes");
  CHECK(ImageRegionExtent(4, 0, 2, 1, 0, 0) == 0);
  UNSCOPED_INFO("a region too large for memory is refused");
  CHECK_THROWS_AS(ImageRegionExtent(16, std::numeric_limits<size_t>::max() / 2, 1, 1, 0, 0),
                  std::runtime_error);

  // The region of a 1D array counts its images in the second coordinate, a slice pitch apart.
  const size_t arrayRegion[3] = {3, 2, 1};
  UNSCOPED_INFO("the images of a 1D array are slices");
  CHECK((ImageEnqueueExtent(4, CL_MEM_OBJECT_IMAGE1D_ARRAY, arrayRegion, 0, 40) == 40 + 12 &&
         ImageEnqueueExtent(4, CL_MEM_OBJECT_IMAGE2D, arrayRegion, 0, 0) == 24));

  const size_t origin[3] = {2, 1, 1};
  const size_t rect[3] = {4, 2, 2};
  // Rows of 10 bytes, slices of 30: the region starts at 1 * 30 + 1 * 10 + 2 = 42, and ends
  // after 1 * 30 + 1 * 10 + 4 bytes.
  UNSCOPED_INFO("a rectangle of host memory ends where its last row does");
  CHECK(HostRectBytes(origin, rect, 10, 30) == 42 + 44);
  UNSCOPED_INFO("a rectangle without pitches uses the sizes of the region");
  CHECK(HostRectBytes(origin, rect, 0, 0) == 1 * 8 + 1 * 4 + 2 + (1 * 8 + 1 * 4 + 4));
  const size_t none[3] = {4, 0, 2};
  UNSCOPED_INFO("an empty rectangle takes nothing");
  CHECK(HostRectBytes(origin, none, 0, 0) == 0);

  const cl_image_format rgba8 = {CL_RGBA, CL_UNORM_INT8};
  cl_image_desc desc{};
  desc.image_type = CL_MEM_OBJECT_IMAGE2D;
  desc.image_width = 5;
  desc.image_height = 4;
  UNSCOPED_INFO("an image of rows");
  CHECK(ImageHostMemorySize(rgba8, desc) == 80);
  desc.image_row_pitch = 32;
  UNSCOPED_INFO("an image of padded rows");
  CHECK(ImageHostMemorySize(rgba8, desc) == 3 * 32 + 20);
  desc.image_type = CL_MEM_OBJECT_IMAGE1D_ARRAY;
  desc.image_row_pitch = 0;
  desc.image_array_size = 3;
  desc.image_slice_pitch = 64;
  UNSCOPED_INFO("an array of 1D images");
  CHECK(ImageHostMemorySize(rgba8, desc) == 2 * 64 + 20);
  desc.image_type = CL_MEM_OBJECT_IMAGE1D_BUFFER;
  UNSCOPED_INFO("an image made of a buffer has no host memory");
  CHECK(ImageHostMemorySize(rgba8, desc) == 0);
  desc.image_type = CL_MEM_OBJECT_IMAGE2D;
  const cl_image_format unknown = {CL_RGBA, CL_UNORM_SHORT_565};
  UNSCOPED_INFO("a format that has no size is refused");
  CHECK_THROWS_AS(ImageHostMemorySize(unknown, desc), std::runtime_error);

  desc.image_row_pitch = 0;
  desc.image_slice_pitch = 0;
  desc.image_array_size = 0;
  UNSCOPED_INFO("an image created with a copy of the memory reads the image");
  CHECK(ImageHostMemoryBytes(CL_MEM_COPY_HOST_PTR, &rgba8, &desc) == 80);
  UNSCOPED_INFO("an image that uses the memory reads the image");
  CHECK(ImageHostMemoryBytes(CL_MEM_USE_HOST_PTR, &rgba8, &desc) == 80);
  UNSCOPED_INFO("an image without either flag reads nothing");
  CHECK(ImageHostMemoryBytes(0, &rgba8, &desc) == 0);
  UNSCOPED_INFO("a format that has no size is left to the driver when nothing is read");
  CHECK(ImageHostMemoryBytes(0, &unknown, &desc) == 0);
  UNSCOPED_INFO("no format or description, no memory");
  CHECK((ImageHostMemoryBytes(CL_MEM_COPY_HOST_PTR, nullptr, &desc) == 0 &&
         ImageHostMemoryBytes(CL_MEM_COPY_HOST_PTR, &rgba8, nullptr) == 0));
  UNSCOPED_INFO("clCreateImage2D takes the sizes as they are");
  CHECK(ImageHostMemoryBytes(CL_MEM_COPY_HOST_PTR, &rgba8, 5, 4, 0) == 80);
  UNSCOPED_INFO("clCreateImage3D takes the sizes as they are");
  CHECK(ImageHostMemoryBytes(CL_MEM_COPY_HOST_PTR, &rgba8, 5, 2, 2, 0, 0) == 80);
}

TEST_CASE("OpenCL command coders: mapped pointer", "[OpenCL][commandCoders]") {
  MappedPointerArgument arg(reinterpret_cast<const void*>(uintptr_t{0x1000}));
  UNSCOPED_INFO("without data: the address and one byte");
  CHECK(EncodeArgument(arg) == Bytes(uint64_t{0x1000}, ABSENT));
  arg.HasData = true;
  arg.Data = {7, 8};
  UNSCOPED_INFO("with data: the address, the count and the bytes");
  CHECK(EncodeArgument(arg) ==
        Bytes(uint64_t{0x1000}, PRESENT, uint64_t{2}, uint8_t{7}, uint8_t{8}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<MappedPointerArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
}

TEST_CASE("OpenCL command coders: SVM pointer", "[OpenCL][commandCoders]") {
  const SvmPointerArgument arg(reinterpret_cast<const void*>(uintptr_t{0x2040}));
  UNSCOPED_INFO("the address");
  CHECK(EncodeArgument(arg) == Bytes(uint64_t{0x2040}));
  UNSCOPED_INFO("null is the address 0");
  CHECK(EncodeArgument(SvmPointerArgument(nullptr)) == Bytes(uint64_t{0}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<SvmPointerArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
}

TEST_CASE("OpenCL command coders: SVM pointer array", "[OpenCL][commandCoders]") {
  UNSCOPED_INFO("null is one byte");
  CHECK(EncodeArgument(SvmPointerArrayArgument(nullptr, 2)) == Bytes(ABSENT));
  const void* addresses[] = {reinterpret_cast<const void*>(uintptr_t{0x2000}), nullptr};
  const SvmPointerArrayArgument arg(addresses, 2);
  UNSCOPED_INFO("the count and the addresses");
  CHECK(EncodeArgument(arg) == Bytes(PRESENT, uint64_t{2}, uint64_t{0x2000}, uint64_t{0}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<SvmPointerArrayArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
}

TEST_CASE("OpenCL command coders: SVM or host pointer", "[OpenCL][commandCoders]") {
  SvmOrHostPointerArgument arg(reinterpret_cast<const void*>(uintptr_t{0x3000}));
  UNSCOPED_INFO("in shared virtual memory: the address, one byte and no bytes");
  CHECK(EncodeArgument(arg) == Bytes(uint64_t{0x3000}, ABSENT, uint64_t{0}));
  arg.InHostMemory = true;
  arg.Data = {5, 6};
  UNSCOPED_INFO("in the memory of the host: the address, the count and the bytes");
  CHECK(EncodeArgument(arg) ==
        Bytes(uint64_t{0x3000}, PRESENT, uint64_t{2}, uint8_t{5}, uint8_t{6}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<SvmOrHostPointerArgument>(EncodeArgument(arg), consumedAll);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((consumedAll && Equal(arg, decoded)));
  const uint8_t application[] = {5, 6};
  SvmOrHostPointerArgument view(reinterpret_cast<const void*>(uintptr_t{0x3000}));
  view.InHostMemory = true;
  view.View = application;
  view.ViewSize = sizeof(application);
  UNSCOPED_INFO("the bytes it refers to as those it holds");
  CHECK(EncodeArgument(view) == EncodeArgument(arg));
  const auto decodedView =
      DecodeArgument<SvmOrHostPointerArgument>(EncodeArgument(view), consumedAll);
  UNSCOPED_INFO("decoded into bytes it holds");
  CHECK((consumedAll && decodedView.View == nullptr && decodedView.Data == arg.Data));
}

TEST_CASE("OpenCL command coders: kernel exec info", "[OpenCL][commandCoders]") {
  UNSCOPED_INFO("null is one byte");
  CHECK(EncodeArgument(KernelExecInfoArgument(nullptr, CL_KERNEL_EXEC_INFO_SVM_PTRS, 8)) ==
        Bytes(ABSENT));
  const void* addresses[] = {reinterpret_cast<const void*>(uintptr_t{0x2000}),
                             reinterpret_cast<const void*>(uintptr_t{0x2040})};
  const KernelExecInfoArgument pointers(addresses, CL_KERNEL_EXEC_INFO_SVM_PTRS, sizeof(addresses));
  UNSCOPED_INFO("the addresses of CL_KERNEL_EXEC_INFO_SVM_PTRS and no bytes");
  CHECK(EncodeArgument(pointers) ==
        Bytes(PRESENT, PRESENT, uint64_t{2}, uint64_t{0x2000}, uint64_t{0x2040}, uint64_t{0}));
  const KernelExecInfoArgument usm(addresses, CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL,
                                   sizeof(addresses));
  UNSCOPED_INFO("the addresses of CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL and no bytes");
  CHECK(EncodeArgument(usm) == EncodeArgument(pointers));
  const KernelExecInfoArgument partial(addresses, CL_KERNEL_EXEC_INFO_SVM_PTRS, 9);
  UNSCOPED_INFO("a size that is no whole number of addresses is bytes");
  CHECK((!partial.Pointers.HasValue && partial.Data.size() == 9));
  const cl_bool enabled = CL_TRUE;
  const KernelExecInfoArgument flag(&enabled, CL_KERNEL_EXEC_INFO_SVM_FINE_GRAIN_SYSTEM,
                                    sizeof(enabled));
  UNSCOPED_INFO("any other value is its bytes");
  CHECK(EncodeArgument(flag) == Bytes(PRESENT, ABSENT, uint64_t{4}, enabled));
  for (const KernelExecInfoArgument* arg : {&pointers, &flag}) {
    bool consumedAll = false;
    const auto decoded = DecodeArgument<KernelExecInfoArgument>(EncodeArgument(*arg), consumedAll);
    UNSCOPED_INFO("decoded as encoded");
    CHECK((consumedAll && Equal(*arg, decoded)));
  }
}

TEST_CASE("OpenCL command coders: information query", "[OpenCL][commandCoders]") {
  using Content = InfoQueryArgument::Content;
  UNSCOPED_INFO("a query for the size only is one byte");
  CHECK(EncodeArgument(InfoQueryArgument()) == Bytes(ABSENT));

  const cl_uint number = 0x11223344;
  InfoQueryArgument data;
  data.Capture(&number, sizeof(number));
  UNSCOPED_INFO("data is its bytes");
  CHECK(EncodeArgument(data) == Bytes(PRESENT, Content::Data, uint64_t{4}, number));

  const cl_device_id devices[] = {reinterpret_cast<cl_device_id>(uintptr_t{0x100}),
                                  reinterpret_cast<cl_device_id>(uintptr_t{0x200})};
  InfoQueryArgument handles;
  handles.Capture(devices, sizeof(devices));
  handles.ContentType = Content::Handles;
  const std::vector<cl_device_id> captured = handles.GetElements<cl_device_id>();
  UNSCOPED_INFO("the handles a command wrote are read back");
  CHECK((captured.size() == 2 && captured[0] == devices[0] && captured[1] == devices[1]));
  handles.Keys = {11, 12};
  UNSCOPED_INFO("handles are their keys");
  CHECK(EncodeArgument(handles) ==
        Bytes(PRESENT, Content::Handles, uint64_t{2}, GITSKey{11}, GITSKey{12}));

  const cl_context_properties properties[] = {
      CL_CONTEXT_INTEROP_USER_SYNC, CL_CONTEXT_PLATFORM, CL_CONTEXT_PLATFORM, 0x4000, 0, 99};
  InfoQueryArgument list;
  list.Capture(properties, sizeof(properties));
  list.ContentType = Content::ContextProperties;
  UNSCOPED_INFO("the platform of a property list is found by its name, before the end");
  CHECK(list.GetPlatform() == reinterpret_cast<cl_platform_id>(uintptr_t{0x4000}));
  list.Capture(properties, 5 * sizeof(properties[0]));
  list.Keys = {42};
  UNSCOPED_INFO("the key stands for the platform of a property list");
  CHECK(EncodeArgument(list) == Bytes(PRESENT, Content::ContextProperties, uint64_t{5},
                                      int64_t{CL_CONTEXT_INTEROP_USER_SYNC},
                                      int64_t{CL_CONTEXT_PLATFORM}, int64_t{CL_CONTEXT_PLATFORM},
                                      int64_t{42}, int64_t{0}));
  const cl_context_properties withGl[] = {CL_GL_CONTEXT_KHR, 0x5000, 0};
  InfoQueryArgument glList;
  glList.Capture(withGl, sizeof(withGl));
  glList.ContentType = Content::ContextProperties;
  glList.Keys = {0, 43};
  UNSCOPED_INFO("the key stands for the OpenGL context of a property list");
  CHECK(EncodeArgument(glList) == Bytes(PRESENT, Content::ContextProperties, uint64_t{3},
                                        int64_t{CL_GL_CONTEXT_KHR}, int64_t{43}, int64_t{0}));
  bool consumedGl = false;
  const auto decodedGl = DecodeArgument<InfoQueryArgument>(EncodeArgument(glList), consumedGl);
  UNSCOPED_INFO("the key of the OpenGL context is decoded after that of the platform");
  CHECK((consumedGl && Equal(glList, decodedGl)));
  const cl_context_properties afterEnd[] = {0, 0, CL_CONTEXT_PLATFORM, 0x4000};
  InfoQueryArgument ended;
  ended.Capture(afterEnd, sizeof(afterEnd));
  UNSCOPED_INFO("a property list ends with the name zero");
  CHECK(ended.GetPlatform() == nullptr);

  const void* hostPointers[] = {&number, &devices};
  InfoQueryArgument pointers;
  pointers.Capture(hostPointers, sizeof(hostPointers));
  pointers.ContentType = Content::Pointers;
  UNSCOPED_INFO("pointers of the application are left out");
  CHECK(EncodeArgument(pointers) == Bytes(PRESENT, Content::Pointers, uint64_t{2}));

  const size_t workItemSizes[] = {1024, 512, 0x100000000ull};
  InfoQueryArgument sizes;
  sizes.Capture(workItemSizes, sizeof(workItemSizes));
  sizes.ContentType = Content::Sizes;
  UNSCOPED_INFO("sizes are 64 bits wide each");
  CHECK(EncodeArgument(sizes) == Bytes(PRESENT, Content::Sizes, uint64_t{3}, uint64_t{1024},
                                       uint64_t{512}, uint64_t{0x100000000ull}));

  const intptr_t partition[] = {CL_DEVICE_PARTITION_BY_COUNTS, 3, -1, 0};
  InfoQueryArgument intPtrs;
  intPtrs.Capture(partition, sizeof(partition));
  intPtrs.ContentType = Content::IntPtrs;
  UNSCOPED_INFO("signed numbers as wide as a pointer are 64 bits wide each");
  CHECK(EncodeArgument(intPtrs) == Bytes(PRESENT, Content::IntPtrs, uint64_t{4},
                                         int64_t{CL_DEVICE_PARTITION_BY_COUNTS}, int64_t{3},
                                         int64_t{-1}, int64_t{0}));

  for (const InfoQueryArgument* arg : {&data, &handles, &list, &pointers, &sizes, &intPtrs}) {
    bool consumedAll = false;
    const auto decoded = DecodeArgument<InfoQueryArgument>(EncodeArgument(*arg), consumedAll);
    UNSCOPED_INFO("decoded as encoded");
    CHECK((consumedAll && Equal(*arg, decoded)));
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
  UNSCOPED_INFO("numbers of 32 bits are widened to 64");
  CHECK((offset == wide.size() && wide == Bytes(uint64_t{7}, uint64_t{0xFFFFFFFF})));
  std::vector<uint8_t> narrowed;
  offset = 0;
  DecodeElementsAs<uint32_t, uint64_t>(wide.data(), offset, narrowed, 2);
  UNSCOPED_INFO("and narrowed again");
  CHECK((offset == wide.size() && narrowed == bytes));
  std::memcpy(bytes.data(), narrowSigned, sizeof(narrowSigned));
  offset = 0;
  EncodeElementsAs<int32_t, int64_t>(wide.data(), offset, bytes);
  UNSCOPED_INFO("signed numbers of 32 bits keep their sign");
  CHECK(wide == Bytes(int64_t{7}, int64_t{-1}));
  offset = 0;
  DecodeElementsAs<int32_t, int64_t>(wide.data(), offset, narrowed, 2);
  UNSCOPED_INFO("and come back");
  CHECK(narrowed == bytes);

  UNSCOPED_INFO("a content type that is not known is refused");
  CHECK(DecodeIsRefused<InfoQueryArgument>(Bytes(PRESENT, uint8_t{6}, uint64_t{0})));
  // A count whose size in bytes wraps around must not leave a short array behind for the
  // decoder to write beyond.
  for (const Content content :
       {Content::ContextProperties, Content::Pointers, Content::Sizes, Content::IntPtrs}) {
    UNSCOPED_INFO("a count whose size wraps around is refused");
    CHECK(DecodeIsRefused<InfoQueryArgument>(
        Bytes(PRESENT, content, uint64_t{1} << 61, uint64_t{0}, uint64_t{0})));
  }
}

TEST_CASE("OpenCL command coders: kernel argument value", "[OpenCL][commandCoders]") {
  using Content = KernelArgValueArgument::Content;
  const cl_float number = 1.5f;
  KernelArgValueArgument data(&number, sizeof(number));
  UNSCOPED_INFO("a number is its bytes");
  CHECK(EncodeArgument(data) == Bytes(PRESENT, Content::Data, uint64_t{4}, number));
  UNSCOPED_INFO("an argument without a value is one byte");
  CHECK(EncodeArgument(KernelArgValueArgument(nullptr, 64)) == Bytes(ABSENT));

  const cl_mem buffer = reinterpret_cast<cl_mem>(uintptr_t{0x7000});
  KernelArgValueArgument object(&buffer, sizeof(buffer));
  object.ContentType = Content::MemObject;
  object.Key = 9;
  UNSCOPED_INFO("a memory object is its key");
  CHECK(EncodeArgument(object) == Bytes(PRESENT, Content::MemObject, GITSKey{9}));
  object.ContentType = Content::Sampler;
  UNSCOPED_INFO("a sampler is its key");
  CHECK(EncodeArgument(object) == Bytes(PRESENT, Content::Sampler, GITSKey{9}));

  for (const KernelArgValueArgument* arg : {&data, &object}) {
    bool consumedAll = false;
    const auto decoded = DecodeArgument<KernelArgValueArgument>(EncodeArgument(*arg), consumedAll);
    UNSCOPED_INFO("decoded as encoded");
    CHECK((consumedAll && Equal(*arg, decoded)));
  }
  UNSCOPED_INFO("a content type that is not known is refused");
  CHECK(DecodeIsRefused<KernelArgValueArgument>(Bytes(PRESENT, uint8_t{3}, GITSKey{9})));
}

TEST_CASE("OpenCL command coders: unsupported command", "[OpenCL][commandCoders]") {
  UnsupportedCommand command(7, "clFinish");
  command.m_Key = 3;
  const UnsupportedCommandSerializer serializer(command);
  const std::vector<char> bytes(serializer.Data(), serializer.Data() + serializer.Size());
  UNSCOPED_INFO("key, thread, length of the name and the name");
  CHECK(bytes == Join({Bytes(uint64_t{3}, uint32_t{7}, uint64_t{8}), Text("clFinish")}));
  UNSCOPED_INFO("identifier");
  CHECK((serializer.Id() == 0x100001 && command.GetId() == CommandId::ID_META_UNSUPPORTED_COMMAND));

  UnsupportedCommand decoded;
  Decode(bytes.data(), decoded);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((decoded.m_Key == 3 && decoded.m_ThreadId == 7 && decoded.m_Name == "clFinish"));
}

TEST_CASE("OpenCL command coders: blocking call returned", "[OpenCL][commandCoders]") {
  BlockingCallReturnedCommand command(7, 5);
  command.m_Key = 9;
  const BlockingCallReturnedCommandSerializer serializer(command);
  const std::vector<char> bytes(serializer.Data(), serializer.Data() + serializer.Size());
  UNSCOPED_INFO("key, thread and key of the call");
  CHECK(bytes == Bytes(uint64_t{9}, uint32_t{7}, uint64_t{5}));
  UNSCOPED_INFO("identifier");
  CHECK((serializer.Id() == 0x100002 &&
         command.GetId() == CommandId::ID_META_BLOCKING_CALL_RETURNED));

  BlockingCallReturnedCommand decoded;
  Decode(bytes.data(), decoded);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((decoded.m_Key == 9 && decoded.m_ThreadId == 7 && decoded.m_CallKey == 5));
}

TEST_CASE("OpenCL command coders: USM memory update", "[OpenCL][commandCoders]") {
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
  UNSCOPED_INFO("key, thread, address, writer events and regions");
  CHECK(bytes == Bytes(uint64_t{9}, uint32_t{7}, uint64_t{0x1000}, uint64_t{1}, uint64_t{4},
                       uint64_t{1}, uint64_t{0x2000}, uint8_t{1}, uint64_t{2}, uint8_t{1},
                       uint8_t{2}));
  UNSCOPED_INFO("identifier");
  CHECK((serializer.Id() == 0x100003 && command.GetId() == CommandId::ID_META_USM_MEMORY_UPDATE));

  UsmMemoryUpdateCommand decoded;
  Decode(bytes.data(), decoded);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((decoded.m_Key == 9 && decoded.m_ThreadId == 7 && decoded.m_Address == 0x1000 &&
         decoded.m_WriterEvents == std::vector<uint64_t>{4} && decoded.m_Regions.size() == 1 &&
         decoded.m_Regions[0].Offset == 0x2000 &&
         decoded.m_Regions[0].Data.Data == std::vector<uint8_t>{1, 2}));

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
  UNSCOPED_INFO("more writer events than fit into memory are refused");
  CHECK(refused(Bytes(uint64_t{9}, uint32_t{7}, uint64_t{0x1000}, tooMany)));
  UNSCOPED_INFO("more regions than fit into memory are refused");
  CHECK(refused(Bytes(uint64_t{9}, uint32_t{7}, uint64_t{0x1000}, uint64_t{0}, tooMany)));
}

TEST_CASE("OpenCL command coders: USM writer event", "[OpenCL][commandCoders]") {
  UsmWriterEventCommand command(7);
  command.m_Key = 9;
  command.m_Released = 3;
  command.m_Queue.Key = 4;
  command.m_Event.Key = 5;
  const UsmWriterEventCommandSerializer serializer(command);
  const std::vector<char> bytes(serializer.Data(), serializer.Data() + serializer.Size());
  UNSCOPED_INFO("key, thread, released command, queue and event");
  CHECK(bytes == Bytes(uint64_t{9}, uint32_t{7}, uint64_t{3}, uint64_t{4}, uint64_t{5}));
  UNSCOPED_INFO("identifier");
  CHECK((serializer.Id() == 0x100004 && command.GetId() == CommandId::ID_META_USM_WRITER_EVENT));

  UsmWriterEventCommand decoded;
  Decode(bytes.data(), decoded);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((decoded.m_Key == 9 && decoded.m_ThreadId == 7 && decoded.m_Released == 3 &&
         decoded.m_Queue.Key == 4 && decoded.m_Event.Key == 5));
}

TEST_CASE("OpenCL command coders: buffer contents", "[OpenCL][commandCoders]") {
  BufferContentsCommand command(7);
  command.m_Key = 9;
  command.m_Queue.Key = 4;
  command.m_Buffer.Key = 5;
  command.m_Data.HasValue = true;
  command.m_Data.Data = {1, 2};
  const BufferContentsCommandSerializer serializer(command);
  const std::vector<char> bytes(serializer.Data(), serializer.Data() + serializer.Size());
  UNSCOPED_INFO("key, thread, queue, buffer and bytes");
  CHECK(bytes == Bytes(uint64_t{9}, uint32_t{7}, uint64_t{4}, uint64_t{5}, uint8_t{1}, uint64_t{2},
                       uint8_t{1}, uint8_t{2}));
  UNSCOPED_INFO("identifier");
  CHECK((serializer.Id() == 0x100005 && command.GetId() == CommandId::ID_META_BUFFER_CONTENTS));

  BufferContentsCommand decoded;
  Decode(bytes.data(), decoded);
  UNSCOPED_INFO("decoded as encoded");
  CHECK((decoded.m_Key == 9 && decoded.m_ThreadId == 7 && decoded.m_Queue.Key == 4 &&
         decoded.m_Buffer.Key == 5 && decoded.m_Data.Data == std::vector<uint8_t>{1, 2}));
}

TEST_CASE("OpenCL command coders: round trips for every enabled command",
          "[OpenCL][commandCoders]") {
  CoderTest test(20261126);
  for (unsigned pass = 0; pass < 200; ++pass) {
    CAPTURE(pass);
    const unsigned commands = RunCommandRoundTrips(test);
    REQUIRE(commands > 0);
  }
}

} // namespace

} // namespace gits::opencl

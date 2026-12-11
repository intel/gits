// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandCodersTest.h"

#include "commandsCustom.h"

#include <cstdlib>
#include <initializer_list>
#include <stdexcept>
#include <string>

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
  TestContextProperties(test);
  TestBufferRegion(test);
  TestMappedPointer(test);
  TestInfoQuery(test);
  TestKernelArgValue(test);
  TestUnsupportedCommand(test);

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

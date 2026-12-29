// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "printArguments.h"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

// Checks how the trace prints values the registry names. It needs no OpenCL driver.

namespace gits::opencl {
namespace {

constexpr EnumName FLAGS[] = {
    {1, "READ_WRITE"},     {4, "READ_ONLY"},   {32, "COPY_HOST_PTR"},
    {0xFFFFFFFFLL, "ALL"}, {INT64_MIN, "TOP"},
};

constexpr EnumName ERRORS[] = {
    {0, "CL_SUCCESS"},
    {-30, "CL_INVALID_VALUE"},
};

// What `print` prints to a stream, which is a file of the temporary directory. The stream is
// not on the stack: the compiler would see the casts of fastOStream.h to the other kind of
// stream there and warn of an overrun.
template <typename Print>
std::string Printed(Print print) {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "OpenCL_print_arguments_test.txt";
  {
    auto stream = std::make_unique<FastOFileStream>(path.string());
    print(*stream);
    stream->Close();
  }
  std::ifstream file(path, std::ios::binary);
  std::string printed((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  file.close();
  std::filesystem::remove(path);
  return printed;
}

template <typename T>
std::string Flags(T value) {
  return Printed([&](FastOStream& stream) { PrintFlags(stream, value, FLAGS); });
}

template <typename T>
std::string Enum(T value) {
  return Printed([&](FastOStream& stream) { PrintEnum(stream, value, ERRORS); });
}

void TestFlags() {
  UNSCOPED_INFO("one flag");
  CHECK(Flags(uint64_t{4}) == "READ_ONLY");
  UNSCOPED_INFO("flags in the order of the names");
  CHECK(Flags(uint64_t{36}) == "READ_ONLY|COPY_HOST_PTR");
  UNSCOPED_INFO("bits without a name");
  CHECK(Flags(uint64_t{0x305}) == "READ_WRITE|READ_ONLY|0x300");
  UNSCOPED_INFO("a name of several bits");
  CHECK(Flags(uint64_t{0xFFFFFFFF}) == "ALL");
  UNSCOPED_INFO("the 64th bit");
  CHECK((Flags(uint64_t{1} << 63 | 1) == "READ_WRITE|TOP"));
  UNSCOPED_INFO("no bit with a name");
  CHECK(Flags(uint64_t{0x300}) == "768");
  UNSCOPED_INFO("no flags");
  CHECK(Flags(uint64_t{0}) == "0");
}

void TestEnum() {
  UNSCOPED_INFO("a name");
  CHECK(Enum(cl_int{-30}) == "CL_INVALID_VALUE");
  UNSCOPED_INFO("zero");
  CHECK(Enum(cl_int{0}) == "CL_SUCCESS");
  UNSCOPED_INFO("no name");
  CHECK(Enum(cl_int{-9999}) == "-9999");
  UNSCOPED_INFO("an unsigned value");
  CHECK(Enum(cl_uint{0xFFFFFFE2}) == "4294967266");
}

constexpr EnumName PROPERTIES[] = {
    {1, "NUMBER_PROP"},
    {2, "LIST_PROP"},
    {3, "FLAGS_PROP"},
    {5, "ZERO_LIST_PROP"},
};

constexpr PropertyNames VALUES[] = {
    {2, {}, false, true, -1, "LIST_END"},
    {3, FLAGS, true, false, 0, nullptr},
    {4, ERRORS, false, false, 0, nullptr},
    {5, {}, false, true, 0, "ZERO_LIST_END"},
};

constexpr PropertyListNames LIST{PROPERTIES, VALUES};

std::string Properties(const std::vector<int64_t>& values) {
  return Printed([&](FastOStream& stream) { PrintPropertyList(stream, values, LIST); });
}

void TestPropertyLists() {
  UNSCOPED_INFO("names, flags and a value without names");
  CHECK(Properties({3, 36, 1, 7, 0}) == "[FLAGS_PROP, READ_ONLY|COPY_HOST_PTR, NUMBER_PROP, 7, 0]");
  UNSCOPED_INFO("a value that is a list");
  CHECK(Properties({2, 7, 8, -1, 1, 9, 0}) == "[LIST_PROP, 7, 8, LIST_END, NUMBER_PROP, 9, 0]");
  UNSCOPED_INFO("a list that ends with 0 is not the end of the properties");
  CHECK(Properties({5, 7, 0, 1, 9, 0}) == "[ZERO_LIST_PROP, 7, ZERO_LIST_END, NUMBER_PROP, 9, 0]");
  UNSCOPED_INFO("a property without a name with a value with names");
  CHECK(Properties({4, -30, 0}) == "[4, CL_INVALID_VALUE, 0]");
  UNSCOPED_INFO("nothing after the end is named");
  CHECK(Properties({1, 2, 0, 3}) == "[NUMBER_PROP, 2, 0, 3]");
  UNSCOPED_INFO("a list without its end");
  CHECK(Properties({2, 7}) == "[LIST_PROP, 7]");
  UNSCOPED_INFO("no names");
  CHECK(Printed([](FastOStream& stream) {
          PrintPropertyList(stream, std::vector<int64_t>{3, 36, 0}, PropertyListNames{});
        }) == "[3, 36, 0]");
}

constexpr InfoResultNames RESULTS[] = {
    {10, InfoResultKind::Flags, FLAGS, nullptr, sizeof(cl_ulong), false},
    {11, InfoResultKind::Enum, ERRORS, nullptr, sizeof(cl_int), true},
    {12, InfoResultKind::PropertyList, {}, &LIST, sizeof(cl_ulong), false},
    {13, InfoResultKind::ImageFormat, {}, nullptr, sizeof(cl_image_format), false},
    {14, InfoResultKind::PropertyList, {}, &LIST, sizeof(intptr_t), true},
};

template <typename T>
InfoQueryArgument Data(const std::vector<T>& values) {
  InfoQueryArgument argument;
  argument.Capture(values.data(), values.size() * sizeof(T));
  return argument;
}

std::string Info(const InfoQueryArgument& argument, int64_t param) {
  return Printed([&](FastOStream& stream) { PrintInfo(stream, argument, param, RESULTS); });
}

void TestInfoResults() {
  UNSCOPED_INFO("one element");
  CHECK(Info(Data<cl_ulong>({4}), 10) == "READ_ONLY");
  UNSCOPED_INFO("several elements");
  CHECK(Info(Data<cl_int>({0, -30}), 11) == "[CL_SUCCESS, CL_INVALID_VALUE]");
  UNSCOPED_INFO("a property list");
  CHECK(Info(Data<cl_ulong>({3, 4, 0}), 12) == "[FLAGS_PROP, READ_ONLY, 0]");
  UNSCOPED_INFO("a size the results do not fit");
  CHECK(Info(Data<uint8_t>({1, 2, 3}), 11) == "data[count=3]");
  UNSCOPED_INFO("a property without results");
  CHECK(Info(Data<cl_int>({-30}), 99) == "data[count=4]");
  UNSCOPED_INFO("no value");
  CHECK(Info(InfoQueryArgument{}, 11) == "nullptr");
  const cl_image_format format{CL_RGBA, CL_UNORM_INT8};
  UNSCOPED_INFO("an image format");
  CHECK(Info(Data<cl_image_format>({format}), 13) == "{order=CL_RGBA, type=CL_UNORM_INT8}");
  InfoQueryArgument partition = Data<intptr_t>({2, 7, -1, 0});
  partition.ContentType = InfoQueryArgument::Content::IntPtrs;
  UNSCOPED_INFO("a property list of pointer size");
  CHECK(Info(partition, 14) == "[LIST_PROP, 7, LIST_END, 0]");
}

TEST_CASE("OpenCL print arguments: trace formatting", "[OpenCL][printArguments]") {
  SECTION("flags") {
    TestFlags();
  }
  SECTION("enum") {
    TestEnum();
  }
  SECTION("property lists") {
    TestPropertyLists();
  }
  SECTION("info results") {
    TestInfoResults();
  }
}

} // namespace
} // namespace gits::opencl

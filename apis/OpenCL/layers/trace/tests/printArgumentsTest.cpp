// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "printArguments.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>

// Checks how the trace prints values the registry names. It needs no OpenCL driver.

namespace gits::opencl {
namespace {

unsigned g_Failures = 0;

void Check(const char* what, const std::string& printed, const std::string& expected) {
  if (printed != expected) {
    ++g_Failures;
    std::cout << "FAILED " << what << ": \"" << printed << "\" instead of \"" << expected << "\""
              << std::endl;
  }
}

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
  Check("one flag", Flags(uint64_t{4}), "READ_ONLY");
  Check("flags in the order of the names", Flags(uint64_t{36}), "READ_ONLY|COPY_HOST_PTR");
  Check("bits without a name", Flags(uint64_t{0x305}), "READ_WRITE|READ_ONLY|0x300");
  Check("a name of several bits", Flags(uint64_t{0xFFFFFFFF}), "ALL");
  Check("the 64th bit", Flags(uint64_t{1} << 63 | 1), "READ_WRITE|TOP");
  Check("no bit with a name", Flags(uint64_t{0x300}), "768");
  Check("no flags", Flags(uint64_t{0}), "0");
}

void TestEnum() {
  Check("a name", Enum(cl_int{-30}), "CL_INVALID_VALUE");
  Check("zero", Enum(cl_int{0}), "CL_SUCCESS");
  Check("no name", Enum(cl_int{-9999}), "-9999");
  Check("an unsigned value", Enum(cl_uint{0xFFFFFFE2}), "4294967266");
}

} // namespace
} // namespace gits::opencl

int main() {
  gits::opencl::TestFlags();
  gits::opencl::TestEnum();
  if (gits::opencl::g_Failures != 0) {
    std::cout << gits::opencl::g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All checks passed" << std::endl;
  return 0;
}

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "replayArguments.h"

#include <cstdint>
#include <cstring>
#include <iostream>

// Tests which values of kernel arguments the player translates the addresses in, and when it
// stops at a partition of a device into sub-devices, without an OpenCL driver. The addresses
// are made up; nothing reads through them.

namespace gits::opencl {

namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

// A struct passed by value that holds the address of unified shared memory, as a SYCL kernel
// takes what its lambda captures.
struct Captures {
  uint32_t Count;
  uint32_t Padding;
  uint64_t Pointer;
  uint64_t End;
};

uint64_t Word(const KernelArgValueArgument& arg, size_t index) {
  uint64_t word{};
  std::memcpy(&word, arg.Data.data() + index * sizeof(word), sizeof(word));
  return word;
}

void TestKernelArgValues() {
  auto& svm = SvmService::Get();
  svm.Allocated(0x10000, 0x100, reinterpret_cast<void*>(0x70000));

  const Captures captures{0x10000, 0, 0x10010, 0x10100};
  KernelArgValueArgument value(&captures, sizeof(captures));
  Check("the addresses in a struct are translated",
        TranslateKernelArgAddresses(value, nullptr) == 3 && Word(value, 0) == 0x70000 &&
            Word(value, 1) == 0x70010 && Word(value, 2) == 0x70100);

  uint64_t number = 0x10020;
  KernelArgValueArgument scalar(&number, sizeof(number));
  Check("a number with the bytes of an address is taken for one",
        TranslateKernelArgAddresses(scalar, nullptr) == 1 && Word(scalar, 0) == 0x70020);

  uint32_t narrow = 0x10020;
  KernelArgValueArgument narrowValue(&narrow, sizeof(narrow));
  Check("a value narrower than an address stays",
        TranslateKernelArgAddresses(narrowValue, nullptr) == 0);

  KernelArgValueArgument object(&number, sizeof(number));
  object.ContentType = KernelArgValueArgument::Content::MemObject;
  KernelArgValueArgument sampler(&number, sizeof(number));
  sampler.ContentType = KernelArgValueArgument::Content::Sampler;
  Check("a memory object and a sampler stay",
        TranslateKernelArgAddresses(object, nullptr) == 0 &&
            TranslateKernelArgAddresses(sampler, nullptr) == 0 && Word(object, 0) == number &&
            Word(sampler, 0) == number);

  KernelArgValueArgument local(nullptr, 64);
  Check("an argument without a value, of local memory, stays",
        TranslateKernelArgAddresses(local, nullptr) == 0);

  svm.Allocated(0x10100, 0x10, reinterpret_cast<void*>(0x90000));
  uint64_t end = 0x10100;
  KernelArgValueArgument ambiguousValue(&end, sizeof(end));
  size_t ambiguous = 0;
  TranslateKernelArgAddresses(ambiguousValue, &ambiguous);
  Check("the end of memory that is the start of other memory is counted and taken for the start",
        ambiguous == 1 && Word(ambiguousValue, 0) == 0x90000);
  svm.Freed(0x10000);
  svm.Freed(0x10100);
}

void TestSubDevices() {
  Check("a partition as recorded goes on",
        SubDevicesMismatch(CL_SUCCESS, 4, CL_SUCCESS, 4).empty());
  Check("a partition that failed when it was recorded is not checked",
        SubDevicesMismatch(CL_DEVICE_PARTITION_FAILED, std::nullopt, CL_SUCCESS, 2).empty() &&
            SubDevicesMismatch(CL_INVALID_VALUE, 0, CL_INVALID_VALUE, 0).empty());
  Check("a partition that fails in the replay stops it",
        SubDevicesMismatch(CL_SUCCESS, 4, CL_INVALID_VALUE, std::nullopt)
                .find("returned -30 in the replay") != std::string::npos);
  Check("another number of sub-devices stops the replay",
        SubDevicesMismatch(CL_SUCCESS, 4, CL_SUCCESS, 2)
                .find("into 2 sub-devices, the device "
                      "of the stream into 4") != std::string::npos);
  Check("a count the application did not ask for is not compared",
        SubDevicesMismatch(CL_SUCCESS, std::nullopt, CL_SUCCESS, 2).empty() &&
            SubDevicesMismatch(CL_SUCCESS, 4, CL_SUCCESS, std::nullopt).empty());
}

} // namespace
} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  TestKernelArgValues();
  TestSubDevices();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All replay argument tests passed" << std::endl;
  return 0;
}

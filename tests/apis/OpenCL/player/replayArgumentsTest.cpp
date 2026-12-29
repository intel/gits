// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "replayArguments.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

// Tests which values of kernel arguments the player translates the addresses in, when it
// stops at a partition of a device into sub-devices, and when the objects it replays end,
// without an OpenCL driver. The addresses are made up; nothing reads through them.

namespace gits::opencl {

std::vector<GITSKey> g_Released;

// The player forgets the memory of an object here; the test notes which objects ended.
void ObjectReleased(GITSKey key) {
  g_Released.push_back(key);
}

namespace {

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

TEST_CASE("OpenCL replay arguments: kernel arg values", "[OpenCL][replayArguments]") {
  auto& svm = SvmService::Get();
  svm.Allocated(0x10000, 0x100, reinterpret_cast<void*>(0x70000));

  const Captures captures{0x10000, 0, 0x10010, 0x10100};
  KernelArgValueArgument value(&captures, sizeof(captures));
  UNSCOPED_INFO("the addresses in a struct are translated");
  CHECK((TranslateKernelArgAddresses(value, nullptr) == 3 && Word(value, 0) == 0x70000 &&
         Word(value, 1) == 0x70010 && Word(value, 2) == 0x70100));

  uint64_t number = 0x10020;
  KernelArgValueArgument scalar(&number, sizeof(number));
  UNSCOPED_INFO("a number with the bytes of an address is taken for one");
  CHECK((TranslateKernelArgAddresses(scalar, nullptr) == 1 && Word(scalar, 0) == 0x70020));

  uint32_t narrow = 0x10020;
  KernelArgValueArgument narrowValue(&narrow, sizeof(narrow));
  UNSCOPED_INFO("a value narrower than an address stays");
  CHECK(TranslateKernelArgAddresses(narrowValue, nullptr) == 0);

  KernelArgValueArgument object(&number, sizeof(number));
  object.ContentType = KernelArgValueArgument::Content::MemObject;
  KernelArgValueArgument sampler(&number, sizeof(number));
  sampler.ContentType = KernelArgValueArgument::Content::Sampler;
  UNSCOPED_INFO("a memory object and a sampler stay");
  CHECK((TranslateKernelArgAddresses(object, nullptr) == 0 &&
         TranslateKernelArgAddresses(sampler, nullptr) == 0 && Word(object, 0) == number &&
         Word(sampler, 0) == number));

  KernelArgValueArgument local(nullptr, 64);
  UNSCOPED_INFO("an argument without a value, of local memory, stays");
  CHECK(TranslateKernelArgAddresses(local, nullptr) == 0);

  svm.Allocated(0x10100, 0x10, reinterpret_cast<void*>(0x90000));
  uint64_t end = 0x10100;
  KernelArgValueArgument ambiguousValue(&end, sizeof(end));
  size_t ambiguous = 0;
  TranslateKernelArgAddresses(ambiguousValue, &ambiguous);
  UNSCOPED_INFO(
      "the end of memory that is the start of other memory is counted and taken for the start");
  CHECK((ambiguous == 1 && Word(ambiguousValue, 0) == 0x90000));
  svm.Freed(0x10000);
  svm.Freed(0x10100);
}

TEST_CASE("OpenCL replay arguments: sub devices", "[OpenCL][replayArguments]") {
  UNSCOPED_INFO("a partition as recorded goes on");
  CHECK(SubDevicesMismatch(CL_SUCCESS, 4, CL_SUCCESS, 4).empty());
  UNSCOPED_INFO("a partition that failed when it was recorded is not checked");
  CHECK((SubDevicesMismatch(CL_DEVICE_PARTITION_FAILED, std::nullopt, CL_SUCCESS, 2).empty() &&
         SubDevicesMismatch(CL_INVALID_VALUE, 0, CL_INVALID_VALUE, 0).empty()));
  UNSCOPED_INFO("a partition that fails in the replay stops it");
  CHECK(SubDevicesMismatch(CL_SUCCESS, 4, CL_INVALID_VALUE, std::nullopt)
            .find("returned -30 in the replay") != std::string::npos);
  UNSCOPED_INFO("another number of sub-devices stops the replay");
  CHECK(SubDevicesMismatch(CL_SUCCESS, 4, CL_SUCCESS, 2)
            .find("into 2 sub-devices, the device "
                  "of the stream into 4") != std::string::npos);
  UNSCOPED_INFO("a count the application did not ask for is not compared");
  CHECK((SubDevicesMismatch(CL_SUCCESS, std::nullopt, CL_SUCCESS, 2).empty() &&
         SubDevicesMismatch(CL_SUCCESS, 4, CL_SUCCESS, std::nullopt).empty()));
}

HandleArgument<cl_mem> Created(uintptr_t address, GITSKey key) {
  HandleArgument<cl_mem> arg;
  arg.Value = reinterpret_cast<cl_mem>(address);
  arg.Key = key;
  ReferenceCountService::Get().Create(key);
  HandleMapService::Get().SetHandle(key, arg.Value);
  return arg;
}

bool HasHandle(GITSKey key) {
  try {
    HandleMapService::Get().GetHandle<cl_mem>(key);
    return true;
  } catch (const std::runtime_error&) {
    return false;
  }
}

// An image made of a buffer, or of a sub-buffer, keeps what it is made of until its own last
// reference is released, so later commands with the image still find the buffer.
TEST_CASE("OpenCL replay arguments: image keeps its buffer", "[OpenCL][replayArguments]") {
  const auto buffer = Created(0x1000, 701);
  const auto image = Created(0x2000, 702);
  ImageDescArgument desc;
  desc.MemObjectKey = buffer.Key;
  HoldParent(image, desc);
  ReleaseHandle(buffer);
  UNSCOPED_INFO("a buffer released before its image keeps its handle");
  CHECK((g_Released.empty() && HasHandle(701)));
  ReleaseHandle(image);
  UNSCOPED_INFO("the last release of the image ends both");
  CHECK((g_Released == std::vector<GITSKey>{702, 701} && !HasHandle(701) && !HasHandle(702)));

  g_Released.clear();
  const auto chainBuffer = Created(0x3000, 703);
  const auto chainSub = Created(0x4000, 704);
  const auto chainImage = Created(0x5000, 705);
  HoldParent(chainSub, chainBuffer);
  desc.MemObjectKey = chainSub.Key;
  HoldParent(chainImage, desc);
  ReleaseHandle(chainBuffer);
  ReleaseHandle(chainSub);
  UNSCOPED_INFO("an image of a sub-buffer keeps the sub-buffer and its buffer");
  CHECK((g_Released.empty() && HasHandle(703) && HasHandle(704)));
  ReleaseHandle(chainImage);
  UNSCOPED_INFO("the last release of the image ends all three");
  CHECK((g_Released == std::vector<GITSKey>{705, 704, 703} && !HasHandle(703) && !HasHandle(704)));
}

} // namespace
} // namespace gits::opencl

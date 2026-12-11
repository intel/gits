// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "clTypes.h"

#include <mutex>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace gits::opencl {

// What a kernel argument takes. clSetKernelArg takes all of these in the same way, as
// bytes; a stream holds an object by its key.
enum class KernelArgKind {
  MemObject, // A buffer, an image or a pipe.
  Sampler,
  Data,    // A number or a struct, or no value at all for an argument with local memory.
  Unknown, // The driver has no information about the arguments of the kernel.
};

// What an argument takes for which clGetKernelArgInfo reports the address qualifier
// `address`, the access qualifier `access` and the type name `typeName`.
//
// A pointer to global or constant memory takes a buffer, a pointer to local memory takes
// no value. An access qualifier other than CL_KERNEL_ARG_ACCESS_NONE is that of an image
// or a pipe, whatever the name of its type and whatever address qualifier the driver
// reports for it. A sampler has neither; it is told by the name of its type, so one whose
// type is declared through a typedef is taken for data.
KernelArgKind GetKernelArgKind(cl_kernel_arg_address_qualifier address,
                               cl_kernel_arg_access_qualifier access,
                               std::string_view typeName);

// Keeps what the arguments of kernels take, by the key of the kernel and the index of the
// argument, so that the driver is asked once for each. It is the same for the whole life
// of a kernel. To be used only for kernels whose references the recorder counts (see
// referenceCountService.h): the key of any other kernel can pass to a later kernel at the
// same address.
class KernelArgKindService {
public:
  // Constructed by the first call that asks for it and never destroyed: other threads may
  // still be in a wrapper when the process exits.
  static KernelArgKindService& Get();
  KernelArgKindService(const KernelArgKindService&) = delete;
  KernelArgKindService& operator=(const KernelArgKindService&) = delete;

  // What the argument `argIndex` of the kernel `kernel` takes, if it was set.
  std::optional<KernelArgKind> Find(GITSKey kernel, cl_uint argIndex);
  void Set(GITSKey kernel, cl_uint argIndex, KernelArgKind kind);
  // The application released the last reference to the kernel `kernel`.
  void RemoveKernel(GITSKey kernel);

private:
  KernelArgKindService() = default;
  ~KernelArgKindService() = default;

  std::mutex m_Mutex;
  std::unordered_map<GITSKey, std::unordered_map<cl_uint, KernelArgKind>> m_Kinds;
};

} // namespace gits::opencl

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "kernelArgKindService.h"

namespace gits::opencl {

KernelArgKind GetKernelArgKind(cl_kernel_arg_address_qualifier address,
                               cl_kernel_arg_access_qualifier access,
                               std::string_view typeName) {
  if (address == CL_KERNEL_ARG_ADDRESS_LOCAL) {
    return KernelArgKind::Data;
  }
  if (address == CL_KERNEL_ARG_ADDRESS_GLOBAL || address == CL_KERNEL_ARG_ADDRESS_CONSTANT ||
      access != CL_KERNEL_ARG_ACCESS_NONE) {
    return KernelArgKind::MemObject;
  }
  return typeName == "sampler_t" ? KernelArgKind::Sampler : KernelArgKind::Data;
}

KernelArgKindService& KernelArgKindService::Get() {
  static KernelArgKindService* instance = new KernelArgKindService();
  return *instance;
}

std::optional<KernelArgKind> KernelArgKindService::Find(GITSKey kernel, cl_uint argIndex) {
  const std::lock_guard lock(m_Mutex);
  const auto kernelIt = m_Kinds.find(kernel);
  if (kernelIt == m_Kinds.end()) {
    return std::nullopt;
  }
  const auto it = kernelIt->second.find(argIndex);
  if (it == kernelIt->second.end()) {
    return std::nullopt;
  }
  return it->second;
}

void KernelArgKindService::Set(GITSKey kernel, cl_uint argIndex, KernelArgKind kind) {
  const std::lock_guard lock(m_Mutex);
  m_Kinds[kernel][argIndex] = kind;
}

void KernelArgKindService::RemoveKernel(GITSKey kernel) {
  const std::lock_guard lock(m_Mutex);
  m_Kinds.erase(kernel);
}

} // namespace gits::opencl

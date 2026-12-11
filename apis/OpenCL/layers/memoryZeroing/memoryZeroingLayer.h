// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"

#include <cstdint>
#include <functional>
#include <string>

namespace gits::opencl {

// OpenCL.Recorder.ZeroMemoryAfterCreation and OpenCL.Player.ZeroMemoryAfterCreation: zeroes
// the memory a command created without data once the driver created it, so that kernels read
// zeros, and not what the driver left there, from memory nothing wrote. That is the memory of
// buffers and images created without CL_MEM_USE_HOST_PTR, CL_MEM_COPY_HOST_PTR or external
// memory, other than images of a buffer or of another image, of coarse-grained shared virtual
// memory and of device memory of cl_intel_unified_shared_memory. The other memory has data, or
// is host or shared memory, which the recorder and the player zero when it is allocated (see
// usmMemoryCapture.h). The zeroing is a fill on a command queue of the layer's own, which the
// layer waits for; the stream does not hold it. A failed fill is logged as an error.
class MemoryZeroingLayer : public Layer {
public:
  // `option` is the option that enabled the layer, for the log. `resolve` gives the address of
  // the memory clSVMAlloc or clDeviceMemAllocINTEL allocated from the address the command holds.
  MemoryZeroingLayer(std::string option, std::function<void*(uint64_t)> resolve);

  void Post(clCreateBufferCommand& command) override;
  void Post(clCreateBufferWithPropertiesCommand& command) override;
  void Post(clCreateBufferWithPropertiesINTELCommand& command) override;
  void Post(clCreateImageCommand& command) override;
  void Post(clCreateImage2DCommand& command) override;
  void Post(clCreateImage3DCommand& command) override;
  void Post(clCreateImageWithPropertiesCommand& command) override;
  void Post(clCreateImageWithPropertiesINTELCommand& command) override;
  void Post(clSVMAllocCommand& command) override;
  void Post(clDeviceMemAllocINTELCommand& command) override;

private:
  void ZeroBuffer(const Command& command, cl_context context, cl_mem buffer, uint64_t size);
  void ZeroImage(const Command& command, cl_context context, cl_mem image);
  void Report(const Command& command, const std::string& error) const;

  const std::string m_Option;
  const std::function<void*(uint64_t)> m_Resolve;
};

} // namespace gits::opencl

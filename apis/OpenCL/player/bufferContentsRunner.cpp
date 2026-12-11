// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "bufferContentsRunner.h"

#include "clDispatchAuto.h"
#include "layerAuto.h"
#include "playerManager.h"
#include "replayArguments.h"

#include <stdexcept>
#include <string>

namespace gits::opencl {

void BufferContentsRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_Queue);
    UpdateHandle(command.m_Buffer);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  auto& data = command.m_Data.Data;
  if (manager.ExecuteCommands() && !data.empty()) {
    const auto& dispatch = g_DispatchTable;
    auto check = [&](cl_int error, const char* call) {
      if (error != CL_SUCCESS) {
        throw std::runtime_error("BufferContentsCommand " + std::to_string(command.m_Key) + ": " +
                                 call + " returned " + std::to_string(error) + ", so the buffer " +
                                 std::to_string(command.m_Buffer.Key) +
                                 " does not get the contents it had when the range started.");
      }
    };
    TranslateBufferAddresses("BufferContentsCommand", data);
    cl_context context = nullptr;
    check(dispatch.clGetMemObjectInfo.load(std::memory_order_acquire)(
              command.m_Buffer.Value, CL_MEM_CONTEXT, sizeof(context), &context, nullptr),
          "clGetMemObjectInfo");
    cl_int error = CL_SUCCESS;
    cl_mem source = dispatch.clCreateBuffer.load(std::memory_order_acquire)(
        context, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, data.size(), data.data(), &error);
    check(error, "clCreateBuffer");
    error = dispatch.clEnqueueCopyBuffer.load(std::memory_order_acquire)(
        command.m_Queue.Value, source, command.m_Buffer.Value, 0, 0, data.size(), 0, nullptr,
        nullptr);
    dispatch.clReleaseMemObject.load(std::memory_order_acquire)(source);
    check(error, "clEnqueueCopyBuffer");
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

} // namespace gits::opencl

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "hostPtrMemoryCapture.h"

#include "clDispatchAuto.h"
#include "commandsAuto.h"
#include "handleMapService.h"
#include "hostPtrObjectService.h"
#include "memProperties.h"
#include "recorderWrappers.h"

#include <string>
#include <vector>

namespace gits::opencl {

namespace {

// Whether a device of `context` shares memory with the host (CL_DEVICE_HOST_UNIFIED_MEMORY).
bool SharesMemoryWithHost(cl_context context) {
  const auto getContextInfo = g_DispatchTable.clGetContextInfo.load(std::memory_order_acquire);
  size_t size = 0;
  if (getContextInfo(context, CL_CONTEXT_DEVICES, 0, nullptr, &size) != CL_SUCCESS) {
    return false;
  }
  std::vector<cl_device_id> devices(size / sizeof(cl_device_id));
  if (getContextInfo(context, CL_CONTEXT_DEVICES, size, devices.data(), nullptr) != CL_SUCCESS) {
    return false;
  }
  const auto getDeviceInfo = g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire);
  for (const cl_device_id device : devices) {
    cl_bool unified = CL_FALSE;
    if (getDeviceInfo(device, CL_DEVICE_HOST_UNIFIED_MEMORY, sizeof(unified), &unified, nullptr) ==
            CL_SUCCESS &&
        unified != CL_FALSE) {
      return true;
    }
  }
  return false;
}

// Keeps the object `created` returns if `command` created it with CL_MEM_USE_HOST_PTR (`flags`)
// over memory of the host, `hostPtr`, in `context`.
void KeepCreated(cl_context context,
                 cl_mem_flags flags,
                 const SvmOrHostPointerArgument& hostPtr,
                 const HandleArgument<cl_mem>& created) {
  if (created.Value == nullptr || created.Key == 0 || (flags & CL_MEM_USE_HOST_PTR) == 0 ||
      !hostPtr.InHostMemory || hostPtr.Data.empty() || !SharesMemoryWithHost(context)) {
    return;
  }
  HostPtrObjectService::Get().Created(
      created.Key, hostPtr.Value, hostPtr.Data.size(),
      HostPtrObjectService::Hash(hostPtr.Data.data(), hostPtr.Data.size()));
}

// An image created from the buffer of `desc`, if any, uses the memory of the buffer.
void KeepImageOfBuffer(const ImageDescArgument& desc, const HandleArgument<cl_mem>& created) {
  if (created.Value != nullptr && created.Key != 0 && desc.MemObjectKey != 0) {
    HostPtrObjectService::Get().Derived(created.Key, desc.MemObjectKey, 0);
  }
}

template <typename CommandT>
cl_mem_flags IntelFlagsOf(const CommandT& command) {
  const auto& properties = command.m_properties.Value;
  return IntelMemFlags(command.m_flags.Value, properties.data(), properties.size());
}

// Stops the recording at `command` if the host changed the memory `object` uses since the object
// was created, and this is the first command that uses it.
void Check(const char* command, GITSKey object) {
  const auto unchecked = HostPtrObjectService::Get().TakeUnchecked(object);
  if (!unchecked || HostPtrObjectService::Hash(
                        reinterpret_cast<const void*>(static_cast<uintptr_t>(unchecked->Address)),
                        unchecked->Size) == unchecked->Hash) {
    return;
  }
  RefuseForStream(command,
                  std::string(command) +
                      " uses a memory object created with CL_MEM_USE_HOST_PTR whose memory the "
                      "host wrote after the object was created, without a command such as a "
                      "write or a map. A device that shares memory with the host sees what the "
                      "host wrote, but the stream holds the memory only as it was when the "
                      "object was created, so the replay would use other data. The OpenCL "
                      "recorder does not support such writes.",
                  GIVEN_TO_LAYERS_AS_USUAL);
}

GITSKey KeyOf(cl_mem memObject) {
  return memObject != nullptr ? HandleMapService::Get().TryGetKey(memObject) : 0;
}

// Follows the objects created with CL_MEM_USE_HOST_PTR, those that use their memory and the
// kernel arguments set to them.
class HostPtrMemoryLayer : public Layer {
public:
  HostPtrMemoryLayer() : Layer("HostPtrMemoryLayer") {}

  void Post(clCreateBufferCommand& command) override {
    KeepCreated(command.m_context.Value, command.m_flags.Value, command.m_host_ptr,
                command.m_Return);
  }
  void Post(clCreateBufferWithPropertiesCommand& command) override {
    KeepCreated(command.m_context.Value, command.m_flags.Value, command.m_host_ptr,
                command.m_Return);
  }
  void Post(clCreateBufferWithPropertiesINTELCommand& command) override {
    KeepCreated(command.m_context.Value, IntelFlagsOf(command), command.m_host_ptr,
                command.m_Return);
  }
  void Post(clCreateImageCommand& command) override {
    KeepCreated(command.m_context.Value, command.m_flags.Value, command.m_host_ptr,
                command.m_Return);
    KeepImageOfBuffer(command.m_image_desc, command.m_Return);
  }
  void Post(clCreateImageWithPropertiesCommand& command) override {
    KeepCreated(command.m_context.Value, command.m_flags.Value, command.m_host_ptr,
                command.m_Return);
    KeepImageOfBuffer(command.m_image_desc, command.m_Return);
  }
  void Post(clCreateImageWithPropertiesINTELCommand& command) override {
    KeepCreated(command.m_context.Value, IntelFlagsOf(command), command.m_hostPtr,
                command.m_Return);
    KeepImageOfBuffer(command.m_imageDesc, command.m_Return);
  }
  void Post(clCreateImage2DCommand& command) override {
    KeepCreated(command.m_context.Value, command.m_flags.Value, command.m_host_ptr,
                command.m_Return);
  }
  void Post(clCreateImage3DCommand& command) override {
    KeepCreated(command.m_context.Value, command.m_flags.Value, command.m_host_ptr,
                command.m_Return);
  }
  void Post(clCreateSubBufferCommand& command) override {
    if (command.m_Return.Value != nullptr && command.m_Return.Key != 0 &&
        command.m_buffer_create_info.HasValue) {
      m_Objects.Derived(command.m_Return.Key, command.m_buffer.Key,
                        command.m_buffer_create_info.Value.origin);
    }
  }
  void Post(clSetKernelArgCommand& command) override {
    if (command.m_Return.Value != CL_SUCCESS || !m_Objects.HasObjects()) {
      return;
    }
    const auto& value = command.m_arg_value;
    m_Objects.SetKernelArg(
        command.m_kernel.Key, command.m_arg_index.Value,
        value.ContentType == KernelArgValueArgument::Content::MemObject ? value.Key : 0);
  }
  void Post(clCloneKernelCommand& command) override {
    if (command.m_Return.Key != 0) {
      m_Objects.CloneKernel(command.m_source_kernel.Key, command.m_Return.Key);
    }
  }

private:
  HostPtrObjectService& m_Objects = HostPtrObjectService::Get();
};

} // namespace

void CheckHostPtrOfKernel(const char* command, cl_kernel kernel) {
  auto& objects = HostPtrObjectService::Get();
  if (!objects.HasObjects() || kernel == nullptr) {
    return;
  }
  for (const GITSKey object : objects.KernelObjects(HandleMapService::Get().TryGetKey(kernel))) {
    Check(command, object);
  }
}

void CheckHostPtrOf(const char* command, cl_mem memObject) {
  if (HostPtrObjectService::Get().HasObjects()) {
    Check(command, KeyOf(memObject));
  }
}

void CheckHostPtrOfEach(const char* command, cl_uint count, const cl_mem* memObjects) {
  if (!HostPtrObjectService::Get().HasObjects() || memObjects == nullptr) {
    return;
  }
  for (cl_uint i = 0; i < count; ++i) {
    Check(command, KeyOf(memObjects[i]));
  }
}

std::unique_ptr<Layer> CreateHostPtrMemoryLayer() {
  return std::make_unique<HostPtrMemoryLayer>();
}

} // namespace gits::opencl

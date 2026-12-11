// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "memoryZeroingLayer.h"

#include "clDispatchAuto.h"
#include "log.h"
#include "memProperties.h"

#include <algorithm>
#include <string>
#include <vector>

namespace gits::opencl {

namespace {

constexpr cl_mem_flags DATA_FLAGS = CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR;

// Whether `properties` import memory another API exported, which has data.
bool ImportsMemory(const MemPropertiesArgument& properties) {
  if (!properties.HasValue || properties.Value.empty()) {
    return false;
  }
  bool imports = false;
  VisitMemProperties(
      properties.Value.data(),
      [&](size_t, PropertyValue kind) { imports = imports || kind != PropertyValue::Device; },
      properties.Value.size());
  return imports;
}

// Whether a command with `flags` and `properties` created a memory object without data.
bool WithoutData(cl_mem_flags flags, const MemPropertiesArgument* properties = nullptr) {
  if (properties != nullptr && properties->HasValue) {
    flags = IntelMemFlags(flags, properties->Value.data(), properties->Value.size());
    if (ImportsMemory(*properties)) {
      return false;
    }
  }
  return (flags & DATA_FLAGS) == 0;
}

// Whether an image with the description `desc` has memory of its own, and not that of the
// buffer or the image it is made of.
bool OwnMemory(const ImageDescArgument& desc) {
  return !desc.HasValue || (desc.MemObjectKey == 0 && desc.Value.mem_object == nullptr);
}

// Calls `enqueue` with a command queue of its own on `device`, or on the first device of
// `context` if `device` is null, and waits for the commands it enqueued. Returns what failed,
// or an empty text.
template <typename EnqueueFn>
std::string OnOwnQueue(cl_context context, cl_device_id device, EnqueueFn enqueue) {
  if (device == nullptr) {
    const auto getContextInfo = g_DispatchTable.clGetContextInfo.load(std::memory_order_acquire);
    size_t size = 0;
    std::vector<cl_device_id> devices;
    if (getContextInfo(context, CL_CONTEXT_DEVICES, 0, nullptr, &size) == CL_SUCCESS) {
      devices.resize(size / sizeof(cl_device_id));
    }
    if (devices.empty() ||
        getContextInfo(context, CL_CONTEXT_DEVICES, size, devices.data(), nullptr) != CL_SUCCESS) {
      return "the devices of its context are not known";
    }
    device = devices[0];
  }
  cl_int error = CL_SUCCESS;
  cl_command_queue queue = g_DispatchTable.clCreateCommandQueue.load(std::memory_order_acquire)(
      context, device, 0, &error);
  if (queue == nullptr) {
    return "creating a command queue failed with " + std::to_string(error);
  }
  std::string failed;
  error = enqueue(queue);
  if (error != CL_SUCCESS) {
    failed = "the fill failed with " + std::to_string(error);
  } else if ((error = g_DispatchTable.clFinish.load(std::memory_order_acquire)(queue)) !=
             CL_SUCCESS) {
    failed = "clFinish after the fill failed with " + std::to_string(error);
  }
  g_DispatchTable.clReleaseCommandQueue.load(std::memory_order_acquire)(queue);
  return failed;
}

size_t ImageInfo(cl_mem image, cl_image_info name) {
  size_t value = 0;
  g_DispatchTable.clGetImageInfo.load(std::memory_order_acquire)(image, name, sizeof(value), &value,
                                                                 nullptr);
  return value;
}

} // namespace

MemoryZeroingLayer::MemoryZeroingLayer(std::string option, std::function<void*(uint64_t)> resolve)
    : Layer("MemoryZeroing"), m_Option(std::move(option)), m_Resolve(std::move(resolve)) {
  LOG_INFO << m_Option << ": the memory of buffers, images, coarse-grained shared virtual "
           << "memory and device memory created without data is zeroed after its creation";
}

void MemoryZeroingLayer::Post(clCreateBufferCommand& command) {
  if (WithoutData(command.m_flags.Value)) {
    ZeroBuffer(command, command.m_context.Value, command.m_Return.Value, command.m_size.Value);
  }
}

void MemoryZeroingLayer::Post(clCreateBufferWithPropertiesCommand& command) {
  if (WithoutData(command.m_flags.Value, &command.m_properties)) {
    ZeroBuffer(command, command.m_context.Value, command.m_Return.Value, command.m_size.Value);
  }
}

void MemoryZeroingLayer::Post(clCreateBufferWithPropertiesINTELCommand& command) {
  if (WithoutData(command.m_flags.Value, &command.m_properties)) {
    ZeroBuffer(command, command.m_context.Value, command.m_Return.Value, command.m_size.Value);
  }
}

void MemoryZeroingLayer::Post(clCreateImageCommand& command) {
  if (WithoutData(command.m_flags.Value) && OwnMemory(command.m_image_desc)) {
    ZeroImage(command, command.m_context.Value, command.m_Return.Value);
  }
}

void MemoryZeroingLayer::Post(clCreateImage2DCommand& command) {
  if (WithoutData(command.m_flags.Value)) {
    ZeroImage(command, command.m_context.Value, command.m_Return.Value);
  }
}

void MemoryZeroingLayer::Post(clCreateImage3DCommand& command) {
  if (WithoutData(command.m_flags.Value)) {
    ZeroImage(command, command.m_context.Value, command.m_Return.Value);
  }
}

void MemoryZeroingLayer::Post(clCreateImageWithPropertiesCommand& command) {
  if (WithoutData(command.m_flags.Value, &command.m_properties) &&
      OwnMemory(command.m_image_desc)) {
    ZeroImage(command, command.m_context.Value, command.m_Return.Value);
  }
}

void MemoryZeroingLayer::Post(clCreateImageWithPropertiesINTELCommand& command) {
  if (WithoutData(command.m_flags.Value, &command.m_properties) && OwnMemory(command.m_imageDesc)) {
    ZeroImage(command, command.m_context.Value, command.m_Return.Value);
  }
}

void MemoryZeroingLayer::Post(clSVMAllocCommand& command) {
  if ((command.m_flags.Value & CL_MEM_SVM_FINE_GRAIN_BUFFER) != 0 || command.m_Return.Value == 0) {
    return;
  }
  void* memory = m_Resolve(command.m_Return.Value);
  if (memory == nullptr) {
    return;
  }
  const size_t size = static_cast<size_t>(command.m_size.Value);
  const std::string error = OnOwnQueue(command.m_context.Value, nullptr, [&](cl_command_queue q) {
    const uint8_t zero = 0;
    return g_DispatchTable.clEnqueueSVMMemFill.load(std::memory_order_acquire)(
        q, memory, &zero, sizeof(zero), size, 0, nullptr, nullptr);
  });
  Report(command, error);
}

void MemoryZeroingLayer::Post(clDeviceMemAllocINTELCommand& command) {
  if (command.m_Return.Value == 0) {
    return;
  }
  void* memory = m_Resolve(command.m_Return.Value);
  const cl_device_id device = command.m_device.Value;
  if (memory == nullptr || device == nullptr) {
    return;
  }
  // The application need not have looked up the fill, so the layer asks the driver for it.
  cl_platform_id platform = nullptr;
  g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire)(
      device, CL_DEVICE_PLATFORM, sizeof(platform), &platform, nullptr);
  const auto fill = reinterpret_cast<clEnqueueMemFillINTEL_fn>(
      g_DispatchTable.clGetExtensionFunctionAddressForPlatform.load(std::memory_order_acquire)(
          platform, "clEnqueueMemFillINTEL"));
  if (fill == nullptr) {
    Report(command, "the driver has no clEnqueueMemFillINTEL");
    return;
  }
  const size_t size = static_cast<size_t>(command.m_size.Value);
  const std::string error = OnOwnQueue(command.m_context.Value, device, [&](cl_command_queue q) {
    const uint8_t zero = 0;
    return fill(q, memory, &zero, sizeof(zero), size, 0, nullptr, nullptr);
  });
  Report(command, error);
}

void MemoryZeroingLayer::ZeroBuffer(const Command& command,
                                    cl_context context,
                                    cl_mem buffer,
                                    uint64_t size) {
  if (buffer == nullptr || size == 0) {
    return;
  }
  const std::string error = OnOwnQueue(context, nullptr, [&](cl_command_queue queue) {
    const uint8_t zero = 0;
    return g_DispatchTable.clEnqueueFillBuffer.load(std::memory_order_acquire)(
        queue, buffer, &zero, sizeof(zero), 0, static_cast<size_t>(size), 0, nullptr, nullptr);
  });
  Report(command, error);
}

void MemoryZeroingLayer::ZeroImage(const Command& command, cl_context context, cl_mem image) {
  if (image == nullptr) {
    return;
  }
  cl_mem_object_type type = 0;
  g_DispatchTable.clGetMemObjectInfo.load(std::memory_order_acquire)(image, CL_MEM_TYPE,
                                                                     sizeof(type), &type, nullptr);
  const size_t width = ImageInfo(image, CL_IMAGE_WIDTH);
  const size_t height = std::max<size_t>(ImageInfo(image, CL_IMAGE_HEIGHT), 1);
  const size_t depth = std::max<size_t>(ImageInfo(image, CL_IMAGE_DEPTH), 1);
  const size_t layers = std::max<size_t>(ImageInfo(image, CL_IMAGE_ARRAY_SIZE), 1);
  size_t region[3] = {width, 1, 1};
  if (type == CL_MEM_OBJECT_IMAGE1D_ARRAY) {
    region[1] = layers;
  } else if (type == CL_MEM_OBJECT_IMAGE2D) {
    region[1] = height;
  } else if (type == CL_MEM_OBJECT_IMAGE2D_ARRAY) {
    region[1] = height;
    region[2] = layers;
  } else if (type == CL_MEM_OBJECT_IMAGE3D) {
    region[1] = height;
    region[2] = depth;
  }
  const std::string error = OnOwnQueue(context, nullptr, [&](cl_command_queue queue) {
    // Zero bits are zero for every channel type.
    const cl_uint4 zero{};
    const size_t origin[3] = {0, 0, 0};
    return g_DispatchTable.clEnqueueFillImage.load(std::memory_order_acquire)(
        queue, image, &zero, origin, region, 0, nullptr, nullptr);
  });
  Report(command, error);
}

void MemoryZeroingLayer::Report(const Command& command, const std::string& error) const {
  if (!error.empty()) {
    LOG_ERROR << m_Option << ": the memory " << command.GetName() << " (command " << command.m_Key
              << ") created is not zeroed: " << error;
  }
}

} // namespace gits::opencl

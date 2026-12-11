// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "replayArguments.h"

#include "log.h"
#include "playerManager.h"
#include "svmService.h"

#include <algorithm>
#include <mutex>
#include <unordered_set>

namespace gits::opencl {

void UpdateHandle(ContextPropertiesArgument& arg) {
  for (size_t i = 1; i < arg.Value.size(); i += 2) {
    if (arg.Value[i - 1] == CL_CONTEXT_PLATFORM) {
      arg.Value[i] = reinterpret_cast<cl_context_properties>(
          HandleMapService::Get().GetHandle<cl_platform_id>(arg.PlatformKey));
    }
  }
}

void UpdateHandle(MemPropertiesArgument& arg) {
  const std::vector<size_t> places = arg.DevicePlaces();
  for (size_t i = 0; i < places.size() && i < arg.DeviceKeys.size(); ++i) {
    arg.Value[places[i]] = reinterpret_cast<cl_mem_properties>(
        HandleMapService::Get().GetHandle<cl_device_id>(arg.DeviceKeys[i]));
  }
}

void UpdateHandle(ImageDescArgument& arg) {
  arg.Value.buffer = HandleMapService::Get().GetHandle<cl_mem>(arg.MemObjectKey);
}

void UpdateHandle(KernelArgValueArgument& arg) {
  void* handle = nullptr;
  switch (arg.ContentType) {
  case KernelArgValueArgument::Content::MemObject:
    handle = HandleMapService::Get().GetHandle<cl_mem>(arg.Key);
    break;
  case KernelArgValueArgument::Content::Sampler:
    handle = HandleMapService::Get().GetHandle<cl_sampler>(arg.Key);
    break;
  default:
    return;
  }
  const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&handle);
  arg.Data.assign(bytes, bytes + sizeof(handle));
}

void* SvmAddress(uint64_t recorded) {
  if (recorded == 0) {
    return nullptr;
  }
  if (void* replayed = SvmService::Get().FindIncludingEnd(recorded)) {
    return replayed;
  }
  static std::mutex warnedMutex;
  static std::unordered_set<uint64_t> warned;
  const std::lock_guard lock(warnedMutex);
  if (warned.insert(recorded).second) {
    LOG_WARNING << "The address " << reinterpret_cast<void*>(recorded)
                << " is in no shared virtual memory that clSVMAlloc allocated in the stream and "
                   "is passed as recorded (logged once per address). GITS does not record "
                   "fine-grained shared virtual memory or memory of the host that a device "
                   "shares.";
  }
  return reinterpret_cast<void*>(recorded);
}

const void** InputPointer(SvmPointerArrayArgument& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  arg.Replayed.clear();
  for (const uint64_t recorded : arg.Value) {
    arg.Replayed.push_back(SvmAddress(recorded));
  }
  return const_cast<const void**>(arg.Replayed.empty() ? detail::EmptyArray<void*>()
                                                       : arg.Replayed.data());
}

void ObjectReleased(GITSKey key) {
  PlayerManager::Get().GetHostMemoryService().Released(key);
}

void WarnNoObjectReturned(const char* command, GITSKey key) {
  LOG_WARNING << command << " returned no object in the place of the object O" << key
              << " of the stream. The commands that use that object fail.";
}

void UpdateInfoQueryOutput(InfoQueryArgument& arg, size_t capacity, const uint64_t* written) {
  if (!arg.HasValue) {
    return;
  }
  arg.Data.resize(written != nullptr ? std::min(capacity, static_cast<size_t>(*written))
                                     : capacity);
  auto& handleMap = HandleMapService::Get();
  switch (arg.ContentType) {
  case InfoQueryArgument::Content::Handles: {
    const std::vector<void*> handles = arg.GetElements<void*>();
    for (size_t i = 0; i < arg.Keys.size() && i < handles.size(); ++i) {
      if (arg.Keys[i] != 0 && handles[i] != nullptr) {
        handleMap.SetHandle(arg.Keys[i], handles[i]);
      }
    }
    break;
  }
  case InfoQueryArgument::Content::ContextProperties: {
    const cl_platform_id platform = arg.GetPlatform();
    if (!arg.Keys.empty() && arg.Keys[0] != 0 && platform != nullptr) {
      handleMap.SetHandle(arg.Keys[0], platform);
    }
    break;
  }
  default:
    break;
  }
}

} // namespace gits::opencl

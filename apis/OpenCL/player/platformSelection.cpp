// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "platformSelection.h"

#include "clDispatchAuto.h"
#include "configurator.h"
#include "handleMapService.h"
#include "log.h"
#include "queryText.h"
#include "replayArguments.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace gits::opencl {

namespace {

std::string Lowercase(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
}

std::string PlatformText(cl_platform_id platform, cl_platform_info name) {
  return QueryText(QueryTextEnd::CutAtNul,
                   g_DispatchTable.clGetPlatformInfo.load(std::memory_order_acquire), platform,
                   name);
}

std::string DeviceText(cl_device_id device, cl_device_info name) {
  return QueryText(QueryTextEnd::CutAtNul,
                   g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire), device, name);
}

std::vector<cl_platform_id> Platforms() {
  const auto getPlatformIds = g_DispatchTable.clGetPlatformIDs.load(std::memory_order_acquire);
  cl_uint count = 0;
  if (getPlatformIds(0, nullptr, &count) != CL_SUCCESS || count == 0) {
    return {};
  }
  std::vector<cl_platform_id> platforms(count);
  if (getPlatformIds(count, platforms.data(), &count) != CL_SUCCESS) {
    return {};
  }
  platforms.resize(count);
  return platforms;
}

std::vector<cl_device_id> Devices(cl_platform_id platform) {
  const auto getDeviceIds = g_DispatchTable.clGetDeviceIDs.load(std::memory_order_acquire);
  cl_uint count = 0;
  if (getDeviceIds(platform, CL_DEVICE_TYPE_ALL, 0, nullptr, &count) != CL_SUCCESS || count == 0) {
    return {};
  }
  std::vector<cl_device_id> devices(count);
  if (getDeviceIds(platform, CL_DEVICE_TYPE_ALL, count, devices.data(), &count) != CL_SUCCESS) {
    return {};
  }
  devices.resize(count);
  return devices;
}

cl_platform_id FindPlatform() {
  const auto& option = Configurator::Get().opencl.player.platformOverride;
  const std::string vendor = Lowercase(option.vendor);
  const std::vector<cl_platform_id> platforms = Platforms();
  std::ostringstream list;
  cl_platform_id selected = nullptr;
  uint32_t matching = 0;
  for (size_t i = 0; i < platforms.size(); ++i) {
    const std::string platformVendor = PlatformText(platforms[i], CL_PLATFORM_VENDOR);
    list << "\n  " << i << ": " << PlatformText(platforms[i], CL_PLATFORM_NAME) << " ("
         << platformVendor << ")";
    if (Lowercase(platformVendor).find(vendor) != std::string::npos && matching++ == option.index) {
      selected = platforms[i];
    }
  }
  const std::string what = "platform " + std::to_string(option.index) +
                           (vendor.empty() ? "" : " of the vendor \"" + option.vendor + "\"");
  if (selected == nullptr) {
    throw std::runtime_error("OpenCL.Player.PlatformOverride: the replay has no " + what +
                             ". Its platforms:" + (platforms.empty() ? " none" : list.str()));
  }
  LOG_INFO << "OpenCL.Player.PlatformOverride: every platform of the stream is " << what << ", "
           << PlatformText(selected, CL_PLATFORM_NAME)
           << ". The platforms of the replay:" << list.str();
  return selected;
}

cl_device_id FindDevice(cl_platform_id platform) {
  const uint32_t index = Configurator::Get().opencl.player.deviceOverride.index;
  const std::vector<cl_device_id> devices = Devices(platform);
  std::ostringstream list;
  for (size_t i = 0; i < devices.size(); ++i) {
    list << "\n  " << i << ": " << DeviceText(devices[i], CL_DEVICE_NAME);
  }
  const std::string what = "device " + std::to_string(index) + " of the platform " +
                           PlatformText(platform, CL_PLATFORM_NAME);
  if (index >= devices.size()) {
    throw std::runtime_error("OpenCL.Player.DeviceOverride: the replay has no " + what +
                             ". Its devices:" + (devices.empty() ? " none" : list.str()));
  }
  LOG_INFO << "OpenCL.Player.DeviceOverride: every device of the stream found on the platform is "
           << what << ", " << DeviceText(devices[index], CL_DEVICE_NAME)
           << ". The devices of the platform:" << list.str();
  return devices[index];
}

cl_platform_id PlatformOfDevices(const char* command,
                                 const HandleArrayArgument<cl_device_id>& arg) {
  const auto getDeviceInfo = g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire);
  for (cl_device_id device : arg.Value) {
    cl_platform_id platform = nullptr;
    if (device != nullptr && getDeviceInfo(device, CL_DEVICE_PLATFORM, sizeof(platform), &platform,
                                           nullptr) == CL_SUCCESS) {
      return platform;
    }
  }
  throw std::runtime_error(std::string("OpenCL.Player.DeviceOverride: ") + command +
                           " returned no device in the replay whose platform it could select "
                           "a device of");
}

// Makes every object of the stream that `arg` has a key for the object `handle`.
template <typename T>
void SetHandleOfEveryKey(const HandleArrayArgument<T>& arg, T handle) {
  for (GITSKey key : arg.Key) {
    if (key != 0) {
      HandleMapService::Get().SetHandle(key, handle);
    }
  }
}

} // namespace

cl_platform_id SelectPlatform() {
  static const cl_platform_id platform = FindPlatform();
  return platform;
}

// The runners run on one thread, so the cache needs no lock.
cl_device_id SelectDevice(cl_platform_id platform) {
  static std::map<cl_platform_id, cl_device_id> selected;
  const auto it = selected.find(platform);
  if (it != selected.end()) {
    return it->second;
  }
  return selected[platform] = FindDevice(platform);
}

void UpdateFoundHandles(const char* command, HandleArrayArgument<cl_platform_id>& arg) {
  if (!Configurator::Get().opencl.player.platformOverride.enabled) {
    UpdateOutputHandles(command, arg);
    return;
  }
  SetHandleOfEveryKey(arg, SelectPlatform());
}

void UpdateFoundHandles(const char* command, HandleArrayArgument<cl_device_id>& arg) {
  if (!Configurator::Get().opencl.player.deviceOverride.enabled) {
    UpdateOutputHandles(command, arg);
    return;
  }
  if (std::all_of(arg.Key.begin(), arg.Key.end(), [](GITSKey key) { return key == 0; })) {
    return;
  }
  SetHandleOfEveryKey(arg, SelectDevice(PlatformOfDevices(command, arg)));
}

} // namespace gits::opencl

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
#include "platformChoice.h"
#include "queryText.h"
#include "replayArguments.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <optional>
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

// The platforms of the replay, and the types of the devices of each, which the player
// enumerates once.
struct ReplayPlatforms {
  std::vector<cl_platform_id> Platforms;
  std::vector<cl_device_type> Types;
  // The platforms with their names, vendors and devices, a line each.
  std::string List;
};

const ReplayPlatforms& GetReplayPlatforms() {
  static const ReplayPlatforms replay = [] {
    const auto getDeviceInfo = g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire);
    ReplayPlatforms platforms;
    platforms.Platforms = Platforms();
    std::ostringstream list;
    for (size_t i = 0; i < platforms.Platforms.size(); ++i) {
      cl_device_type types = 0;
      list << "\n  " << i << ": " << PlatformText(platforms.Platforms[i], CL_PLATFORM_NAME) << " ("
           << PlatformText(platforms.Platforms[i], CL_PLATFORM_VENDOR) << "):";
      for (cl_device_id device : Devices(platforms.Platforms[i])) {
        cl_device_type type = 0;
        if (getDeviceInfo(device, CL_DEVICE_TYPE, sizeof(type), &type, nullptr) == CL_SUCCESS) {
          types |= type;
        }
        list << " " << DeviceText(device, CL_DEVICE_NAME) << ";";
      }
      platforms.Types.push_back(types);
    }
    platforms.List = platforms.Platforms.empty() ? " none" : list.str();
    return platforms;
  }();
  return replay;
}

// Warns once that the platform at `place` of the stream, which the replay lacks, is replayed on
// the platform `replayed` (see DefaultPlatform).
void WarnOfMissingPlatform(size_t place, size_t replayed) {
  static bool warned = false;
  if (warned) {
    return;
  }
  warned = true;
  const ReplayPlatforms& replay = GetReplayPlatforms();
  LOG_WARNING << "clGetPlatformIDs: the replay has no platform at the place " << place
              << " of the stream, which is replayed on the platform " << replayed << ", "
              << PlatformText(replay.Platforms[replayed], CL_PLATFORM_NAME)
              << (PlatformWithDevice(replay.Types, CL_DEVICE_TYPE_GPU) == replayed
                      ? ", the first with a GPU device."
                      : ", the last one.")
              << " Set OpenCL.Player.PlatformOverride to replay on another platform. The "
                 "platforms of the replay:"
              << replay.List;
}

cl_platform_id FindPlatform() {
  const auto& option = Configurator::Get().opencl.player.platformOverride;
  const std::string vendor = Lowercase(option.vendor);
  const ReplayPlatforms& replay = GetReplayPlatforms();
  cl_platform_id selected = nullptr;
  uint32_t matching = 0;
  for (cl_platform_id platform : replay.Platforms) {
    if (Lowercase(PlatformText(platform, CL_PLATFORM_VENDOR)).find(vendor) != std::string::npos &&
        matching++ == option.index) {
      selected = platform;
    }
  }
  const std::string what = "platform " + std::to_string(option.index) +
                           (vendor.empty() ? "" : " of the vendor \"" + option.vendor + "\"");
  if (selected == nullptr) {
    throw std::runtime_error("OpenCL.Player.PlatformOverride: the replay has no " + what +
                             ". Its platforms:" + replay.List);
  }
  LOG_INFO << "OpenCL.Player.PlatformOverride: every platform of the stream is " << what << ", "
           << PlatformText(selected, CL_PLATFORM_NAME)
           << ". The platforms of the replay:" << replay.List;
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
  if (Configurator::Get().opencl.player.platformOverride.enabled) {
    SetHandleOfEveryKey(arg, SelectPlatform());
    return;
  }
  const ReplayPlatforms& replay = GetReplayPlatforms();
  for (size_t i = 0; i < arg.Key.size(); ++i) {
    if (arg.Key[i] == 0) {
      continue;
    }
    const std::optional<size_t> place = DefaultPlatform(replay.Types, i);
    if (!place) {
      WarnNoObjectReturned(command, arg.Key[i]);
      continue;
    }
    HandleMapService::Get().SetHandle(arg.Key[i], replay.Platforms[*place]);
    if (*place != i) {
      WarnOfMissingPlatform(i, *place);
    }
  }
}

PlatformSelectionLayer::PlatformSelectionLayer() : Layer("PlatformSelection") {}

void PlatformSelectionLayer::Pre(clGetPlatformInfoCommand& command) {
  if (command.m_param_name.Value == CL_PLATFORM_NAME) {
    CheckName(command.m_platform.Key, "platform", command.m_param_value, command.m_Return.Value,
              PlatformText(command.m_platform.Value, CL_PLATFORM_NAME));
  }
}

void PlatformSelectionLayer::Pre(clGetDeviceInfoCommand& command) {
  if (command.m_param_name.Value == CL_DEVICE_NAME) {
    CheckName(command.m_device.Key, "device", command.m_param_value, command.m_Return.Value,
              DeviceText(command.m_device.Value, CL_DEVICE_NAME));
  }
}

void PlatformSelectionLayer::CheckName(GITSKey key,
                                       const char* kind,
                                       const InfoQueryArgument& recorded,
                                       cl_int recordedReturn,
                                       const std::string& replayed) {
  if (key == 0 || recordedReturn != CL_SUCCESS || !recorded.HasValue || replayed.empty() ||
      m_Checked.count(key) != 0) {
    return;
  }
  const std::string name(reinterpret_cast<const char*>(recorded.Data.data()),
                         std::find(recorded.Data.begin(), recorded.Data.end(), uint8_t{0}) -
                             recorded.Data.begin());
  if (name.empty()) {
    return;
  }
  m_Checked.insert(key);
  if (name != replayed) {
    LOG_WARNING << "The stream was recorded on the " << kind << " \"" << name
                << "\", but the replay runs its commands on the " << kind << " \"" << replayed
                << "\" (object O" << key
                << "). Set OpenCL.Player.PlatformOverride and OpenCL.Player.DeviceOverride to "
                   "replay on another platform or device.";
  }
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

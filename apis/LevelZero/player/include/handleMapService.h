// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <cstddef>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace gits::levelzero {

// The handles the objects of a stream have in the player, by the keys the stream names them
// by. The recorder gives the objects of all types keys from one counter, so a key names one
// object. The player runs the commands of a stream one after another on one thread, so the
// service takes no lock.
class HandleMapService {
public:
  static HandleMapService& Get();
  HandleMapService(const HandleMapService&) = delete;
  HandleMapService& operator=(const HandleMapService&) = delete;

  // Null for key 0. Throws for a key no command before gave a handle.
  void* GetHandle(GITSKey key) const;
  void SetHandle(GITSKey key, void* handle);
  void RemoveHandle(GITSKey key);

  // Warns once per command that the command found fewer objects in the replay than when
  // the stream was recorded, such as fewer devices.
  void ReportMissingHandles(const char* command);

private:
  HandleMapService() = default;
  ~HandleMapService() = default;

  std::unordered_map<GITSKey, void*> m_Handles;
  std::unordered_set<std::string> m_ReportedCommands;
};

// The object a command returns.
template <typename T>
void RegisterHandle(const HandleArgument<T>& arg) {
  if (arg.Key != 0 && arg.Value != nullptr) {
    HandleMapService::Get().SetHandle(arg.Key, arg.Value);
  }
}

// The objects the command `command` created or found, which it wrote through a pointer. The
// objects of a command that finds them, as zeDeviceGet finds the devices, are in the order
// the driver returns them, so each takes the key of the object at its position in the stream.
template <typename T>
void RegisterHandles(const char* command, const HandleArrayArgument<T>& arg) {
  bool missing = false;
  for (size_t i = 0; i < arg.Key.size(); ++i) {
    const T handle = i < arg.Value.size() ? arg.Value[i] : T{};
    if (arg.Key[i] == 0) {
      continue;
    }
    if (handle == nullptr) {
      missing = true;
      continue;
    }
    HandleMapService::Get().SetHandle(arg.Key[i], handle);
  }
  if (missing) {
    HandleMapService::Get().ReportMissingHandles(command);
  }
}

// The object of a command that destroyed it.
template <typename T>
void ReleaseHandle(const HandleArgument<T>& arg) {
  HandleMapService::Get().RemoveHandle(arg.Key);
}

} // namespace gits::levelzero

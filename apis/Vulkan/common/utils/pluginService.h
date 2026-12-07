// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "IPlugin.h"
#include "dynamic_linker.h"

#include <filesystem>
#include <vector>

namespace gits {
namespace vulkan {

class DispatchTablesHolder;
struct VkDeviceLevelDispatchTable;
struct VkInstanceLevelDispatchTable;

struct PluginInfo {
  std::filesystem::path LibraryPath = {};
  dl::SharedObject Library = nullptr;
  IPlugin* Impl = nullptr;
  std::vector<dl::SharedObject> Dependencies = {};
  DestroyPluginPtr DestroyPlugin = nullptr;

  void Free();
};

class PluginService {
public:
  PluginService() = default;
  ~PluginService();
  PluginService(const PluginService&) = delete;
  PluginService& operator=(const PluginService&) = delete;

  void LoadPlugins();
  void Shutdown();
  void SetDispatchTablesHolder(DispatchTablesHolder* holder);
  void SetVulkanDeviceDispatchTable(VkDeviceLevelDispatchTable* table);
  void SetVulkanInstanceDispatchTable(VkInstanceLevelDispatchTable* table);
  void SetVkDriverRewindPresentCountPtr(std::uint64_t* count);
  const std::vector<PluginInfo>& GetPlugins() const;

private:
  std::vector<PluginInfo> m_Plugins;
  DispatchTablesHolder* m_DispatchTablesHolder = nullptr;
  VkDeviceLevelDispatchTable* m_VulkanDeviceDispatchTable = nullptr;
  VkInstanceLevelDispatchTable* m_VulkanInstanceDispatchTable = nullptr;
  std::uint64_t* m_VkDriverRewindPresentCountPtr = nullptr;
};

} // namespace vulkan
} // namespace gits

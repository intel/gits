// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "vulkanHeader2.h"

#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gits {
namespace vulkan {

class PlayerManager;

// Enables VK_LAYER_KHRONOS_validation and writes its messages to a file next to the stream.
class ValidationLayerService {
public:
  explicit ValidationLayerService(PlayerManager& manager);

  void PrepareInstanceCreate(VkInstanceCreateInfo* createInfo);
  // Restores createInfo, so subcapture does not record the layer, and the environment.
  void FinishInstanceCreate(VkInstanceCreateInfo* createInfo);
  void TrackInstance(VkInstance instance);
  void UntrackInstance(VkInstance instance);

private:
  struct InstanceNames {
    uint32_t LayerCount{};
    const char* const* LayerNames{};
    uint32_t ExtensionCount{};
    const char* const* ExtensionNames{};
  };

  static VKAPI_ATTR VkBool32 VKAPI_CALL
  MessengerCallback(VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
                    VkDebugUtilsMessageTypeFlagsEXT messageTypes,
                    const VkDebugUtilsMessengerCallbackDataEXT* callbackData,
                    void* userData);

  void SetLayerSettingsEnvironment();
  void RestoreEnvironment();
  void CheckLayerAvailable();
  void OpenOutputFile();
  void WriteMessage(VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
                    VkDebugUtilsMessageTypeFlagsEXT messageTypes,
                    const VkDebugUtilsMessengerCallbackDataEXT* callbackData);
  VkDebugUtilsMessengerCreateInfoEXT GetMessengerCreateInfo();

  PlayerManager& m_Manager;
  bool m_Enabled{};
  VkDebugUtilsMessageSeverityFlagsEXT m_SeverityMask{};
  std::once_flag m_SetupFlag;
  std::vector<std::pair<std::string, std::string>> m_LayerSettingsEnvironment;
  std::mutex m_EnvironmentMutex;
  uint32_t m_InstanceCreatesInProgress{};
  std::vector<std::optional<std::string>> m_PreviousEnvironment;
  // Not held across Vulkan calls, as they may report messages.
  std::mutex m_Mutex;
  std::ofstream m_File;
  std::filesystem::path m_FilePath;
  std::unordered_map<VkInstance, VkDebugUtilsMessengerEXT> m_Messengers;

  static thread_local std::vector<const char*> tl_InstanceLayerNames;
  static thread_local std::vector<const char*> tl_InstanceExtensionNames;
  static thread_local VkDebugUtilsMessengerCreateInfoEXT tl_InstanceMessengerCreateInfo;
  static thread_local InstanceNames tl_OriginalInstanceNames;
};

} // namespace vulkan
} // namespace gits

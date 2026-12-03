// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "validationLayerService.h"

#include "configurator.h"
#include "log.h"
#include "playerManager.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

namespace gits {
namespace vulkan {

thread_local std::vector<const char*> ValidationLayerService::tl_InstanceLayerNames;
thread_local std::vector<const char*> ValidationLayerService::tl_InstanceExtensionNames;
thread_local VkDebugUtilsMessengerCreateInfoEXT
    ValidationLayerService::tl_InstanceMessengerCreateInfo;
thread_local ValidationLayerService::InstanceNames ValidationLayerService::tl_OriginalInstanceNames;

namespace {

constexpr const char* VALIDATION_LAYER_NAME = "VK_LAYER_KHRONOS_validation";

// The layer reads booleans case-insensitively.
bool SameValue(const std::string& lhs, const std::string& rhs) {
  return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(), [](char l, char r) {
    return std::tolower(static_cast<unsigned char>(l)) ==
           std::tolower(static_cast<unsigned char>(r));
  });
}

void SetEnvironmentValue(const std::string& name, const std::string& value) {
#ifdef GITS_PLATFORM_WINDOWS
  const bool set = _putenv_s(name.c_str(), value.c_str()) == 0;
#else
  const bool set = setenv(name.c_str(), value.c_str(), 1) == 0;
#endif
  GITS_ASSERT(set, "Vulkan.Player.ValidationLayer: cannot set " + name + ".");
}

void UnsetEnvironmentValue(const std::string& name) {
#ifdef GITS_PLATFORM_WINDOWS
  const bool unset = _putenv_s(name.c_str(), "") == 0;
#else
  const bool unset = unsetenv(name.c_str()) == 0;
#endif
  GITS_ASSERT(unset, "Vulkan.Player.ValidationLayer: cannot unset " + name + ".");
}

using EnvironmentValues = std::vector<std::pair<std::string, std::string>>;

void AddEnvironmentOverride(EnvironmentValues& values,
                            const char* option,
                            const std::string& variable,
                            const std::string& value) {
  const char* current = std::getenv(variable.c_str());
  if (current && !SameValue(current, value)) {
    LOG_WARNING << "Vulkan.Player.ValidationLayer." << option << " overrides " << variable << "="
                << current << " from the environment.";
  }
  values.emplace_back(variable, value);
}

// The environment overrides vkconfig and VK_EXT_layer_settings. VK_LAYER_<KEY> is read first but
// is not validation-specific, so it is only overridden when set.
void AddLayerSetting(EnvironmentValues& values,
                     const char* option,
                     const std::string& upperKey,
                     const std::string& value) {
  const std::string sharedVariable = "VK_LAYER_" + upperKey;
  if (std::getenv(sharedVariable.c_str())) {
    AddEnvironmentOverride(values, option, sharedVariable, value);
  }
  AddEnvironmentOverride(values, option, "VK_KHRONOS_VALIDATION_" + upperKey, value);
}

EnvironmentValues GetLayerSettingsEnvironment() {
  const auto& config = Configurator::Get().vulkan.player.validationLayer;
  EnvironmentValues values;
  AddLayerSetting(values, "Synchronization", "VALIDATE_SYNC",
                  config.synchronization ? "true" : "false");
  AddLayerSetting(values, "GpuAssisted", "GPUAV_ENABLE", config.gpuAssisted ? "true" : "false");
  AddLayerSetting(values, "DuplicateMessageLimit", "DUPLICATE_MESSAGE_LIMIT",
                  std::to_string(config.duplicateMessageLimit));
  return values;
}

// Creates an empty file and fails if it exists, so players sharing a stream directory never pick
// the same file.
bool TryReserveFile(const std::filesystem::path& path) {
#ifdef GITS_PLATFORM_WINDOWS
  std::FILE* file = _wfopen(path.c_str(), L"wx");
#else
  std::FILE* file = std::fopen(path.c_str(), "wx");
#endif
  if (!file) {
    return false;
  }
  std::fclose(file);
  return true;
}

std::string CannotCreateMessage(const std::filesystem::path& path) {
  return "Vulkan.Player.ValidationLayer: cannot create " + path.string() +
         ". Validation output is written next to the stream, so the stream directory must be "
         "writable.";
}

bool ContainsName(uint32_t count, const char* const* names, const char* name) {
  for (uint32_t i = 0; i < count; ++i) {
    if (names[i] && std::strcmp(names[i], name) == 0) {
      return true;
    }
  }
  return false;
}

// Copies first, as `names` may already be `storage.data()`.
void AppendName(uint32_t& count,
                const char* const*& names,
                std::vector<const char*>& storage,
                const char* name) {
  if (ContainsName(count, names, name)) {
    return;
  }
  std::vector<const char*> updated(names, names + count);
  updated.push_back(name);
  storage = std::move(updated);
  count = static_cast<uint32_t>(storage.size());
  names = storage.data();
}

VkDebugUtilsMessageSeverityFlagBitsEXT ToSeverityBit(VulkanValidationSeverity severity) {
  switch (severity) {
  case VulkanValidationSeverity::VERBOSE:
    return VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT;
  case VulkanValidationSeverity::INFO:
    return VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT;
  case VulkanValidationSeverity::WARNING:
    return VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
  case VulkanValidationSeverity::ERR:
    return VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
  }
  return VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
}

const char* SeverityName(VkDebugUtilsMessageSeverityFlagBitsEXT severity) {
  if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
    return "Error";
  }
  if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
    return "Warning";
  }
  if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT) {
    return "Info";
  }
  return "Verbose";
}

const char* TypeName(VkDebugUtilsMessageTypeFlagsEXT types) {
  if (types & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT) {
    return "Validation";
  }
  if (types & VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT) {
    return "Performance";
  }
  return "General";
}

} // namespace

ValidationLayerService::ValidationLayerService(PlayerManager& manager) : m_Manager(manager) {
  const auto& playerConfig = Configurator::Get().vulkan.player;
  m_Enabled = playerConfig.validationLayer.enabled;
  if (!m_Enabled) {
    return;
  }
  for (const auto severity : playerConfig.validationLayer.severity) {
    m_SeverityMask |= ToSeverityBit(severity);
  }
  if (std::find(playerConfig.suppressLayers.begin(), playerConfig.suppressLayers.end(),
                VALIDATION_LAYER_NAME) != playerConfig.suppressLayers.end()) {
    LOG_WARNING << "Vulkan.Player.SuppressLayers lists " << VALIDATION_LAYER_NAME
                << ", but Vulkan.Player.ValidationLayer.Enabled is set - the layer is enabled.";
  }
}

void ValidationLayerService::PrepareInstanceCreate(VkInstanceCreateInfo* createInfo) {
  if (!m_Enabled || !createInfo) {
    return;
  }
  std::call_once(m_SetupFlag, [this] {
    GITS_ASSERT(m_SeverityMask != 0, "Vulkan.Player.ValidationLayer.Enabled is set, but "
                                     "Vulkan.Player.ValidationLayer.Severity is empty.");
    CheckLayerAvailable();
    m_LayerSettingsEnvironment = GetLayerSettingsEnvironment();
    OpenOutputFile();
  });
  SetLayerSettingsEnvironment();

  tl_OriginalInstanceNames = {createInfo->enabledLayerCount, createInfo->ppEnabledLayerNames,
                              createInfo->enabledExtensionCount,
                              createInfo->ppEnabledExtensionNames};
  AppendName(createInfo->enabledLayerCount, createInfo->ppEnabledLayerNames, tl_InstanceLayerNames,
             VALIDATION_LAYER_NAME);
  AppendName(createInfo->enabledExtensionCount, createInfo->ppEnabledExtensionNames,
             tl_InstanceExtensionNames, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

  // Covers vkCreateInstance and vkDestroyInstance.
  tl_InstanceMessengerCreateInfo = GetMessengerCreateInfo();
  tl_InstanceMessengerCreateInfo.pNext = createInfo->pNext;
  createInfo->pNext = &tl_InstanceMessengerCreateInfo;
}

void ValidationLayerService::FinishInstanceCreate(VkInstanceCreateInfo* createInfo) {
  if (!m_Enabled || !createInfo) {
    return;
  }
  createInfo->enabledLayerCount = tl_OriginalInstanceNames.LayerCount;
  createInfo->ppEnabledLayerNames = tl_OriginalInstanceNames.LayerNames;
  createInfo->enabledExtensionCount = tl_OriginalInstanceNames.ExtensionCount;
  createInfo->ppEnabledExtensionNames = tl_OriginalInstanceNames.ExtensionNames;
  RestoreEnvironment();
}

// The layer reads its settings only in vkCreateInstance. Changing the environment races with
// getenv on other threads, which is acceptable this early in replay.
void ValidationLayerService::SetLayerSettingsEnvironment() {
  std::lock_guard<std::mutex> lock(m_EnvironmentMutex);
  if (m_InstanceCreatesInProgress++ > 0) {
    return;
  }
  m_PreviousEnvironment.clear();
  for (const auto& [name, value] : m_LayerSettingsEnvironment) {
    const char* previous = std::getenv(name.c_str());
    m_PreviousEnvironment.push_back(previous ? std::optional<std::string>(previous) : std::nullopt);
    SetEnvironmentValue(name, value);
  }
}

void ValidationLayerService::RestoreEnvironment() {
  std::lock_guard<std::mutex> lock(m_EnvironmentMutex);
  if (--m_InstanceCreatesInProgress > 0) {
    return;
  }
  for (size_t i = 0; i < m_LayerSettingsEnvironment.size(); ++i) {
    const auto& name = m_LayerSettingsEnvironment[i].first;
    if (m_PreviousEnvironment[i]) {
      SetEnvironmentValue(name, *m_PreviousEnvironment[i]);
    } else {
      UnsetEnvironmentValue(name);
    }
  }
}

void ValidationLayerService::TrackInstance(VkInstance instance) {
  if (!m_Enabled || instance == VK_NULL_HANDLE) {
    return;
  }
  auto& dispatchTable = m_Manager.GetInstanceDispatchTable(instance);
  GITS_ASSERT(
      dispatchTable.vkCreateDebugUtilsMessengerEXT != nullptr,
      "Vulkan.Player.ValidationLayer: vkCreateDebugUtilsMessengerEXT is not available "
      "although VK_EXT_debug_utils was enabled, so validation messages cannot be collected.");

  const VkDebugUtilsMessengerCreateInfoEXT createInfo = GetMessengerCreateInfo();
  VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
  const VkResult result =
      dispatchTable.vkCreateDebugUtilsMessengerEXT(instance, &createInfo, nullptr, &messenger);
  GITS_ASSERT(result == VK_SUCCESS,
              "Vulkan.Player.ValidationLayer: vkCreateDebugUtilsMessengerEXT failed with " +
                  std::to_string(result) + ", so validation messages cannot be collected.");

  std::lock_guard<std::mutex> lock(m_Mutex);
  m_Messengers[instance] = messenger;
}

void ValidationLayerService::UntrackInstance(VkInstance instance) {
  if (!m_Enabled || instance == VK_NULL_HANDLE) {
    return;
  }
  VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    auto it = m_Messengers.find(instance);
    if (it == m_Messengers.end()) {
      return;
    }
    messenger = it->second;
    m_Messengers.erase(it);
  }
  m_Manager.GetInstanceDispatchTable(instance).vkDestroyDebugUtilsMessengerEXT(instance, messenger,
                                                                               nullptr);
}

VKAPI_ATTR VkBool32 VKAPI_CALL
ValidationLayerService::MessengerCallback(VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
                                          VkDebugUtilsMessageTypeFlagsEXT messageTypes,
                                          const VkDebugUtilsMessengerCallbackDataEXT* callbackData,
                                          void* userData) {
  static_cast<ValidationLayerService*>(userData)->WriteMessage(messageSeverity, messageTypes,
                                                               callbackData);
  return VK_FALSE;
}

void ValidationLayerService::CheckLayerAvailable() {
  auto enumerateLayers = m_Manager.GetGlobalDispatchTable().vkEnumerateInstanceLayerProperties;
  GITS_ASSERT(enumerateLayers != nullptr, "Vulkan.Player.ValidationLayer: the Vulkan loader does "
                                          "not provide vkEnumerateInstanceLayerProperties.");
  uint32_t count = 0;
  VkResult result = enumerateLayers(&count, nullptr);
  std::vector<VkLayerProperties> layers(count);
  if (result == VK_SUCCESS && count > 0) {
    result = enumerateLayers(&count, layers.data());
    layers.resize(count);
  }
  GITS_ASSERT(result == VK_SUCCESS || result == VK_INCOMPLETE,
              "Vulkan.Player.ValidationLayer: vkEnumerateInstanceLayerProperties failed with " +
                  std::to_string(result) + ".");
  const bool available =
      std::any_of(layers.begin(), layers.end(), [](const VkLayerProperties& layer) {
        return std::strcmp(layer.layerName, VALIDATION_LAYER_NAME) == 0;
      });
  GITS_ASSERT(available, std::string("Vulkan.Player.ValidationLayer.Enabled is set, but ") +
                             VALIDATION_LAYER_NAME +
                             " is not registered on this machine. Install the Vulkan SDK or "
                             "register the layer.");
}

void ValidationLayerService::OpenOutputFile() {
  const auto& streamDir = Configurator::Get().common.player.streamDir;
  for (uint32_t i = 0;; ++i) {
    const std::string suffix = (i == 0) ? std::string() : std::to_string(i);
    std::filesystem::path candidate = streamDir / ("vk_validation" + suffix + ".txt");
    if (TryReserveFile(candidate)) {
      m_FilePath = std::move(candidate);
      break;
    }
    const bool nameTaken = errno == EEXIST;
    GITS_ASSERT(nameTaken, CannotCreateMessage(candidate));
  }

  m_File.open(m_FilePath);
  GITS_ASSERT(m_File.is_open(), CannotCreateMessage(m_FilePath));
  LOG_INFO << "Vulkan validation layer output is written to " << m_FilePath.string();
}

void ValidationLayerService::WriteMessage(
    VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
    VkDebugUtilsMessageTypeFlagsEXT messageTypes,
    const VkDebugUtilsMessengerCallbackDataEXT* callbackData) {
  const char* message = (callbackData && callbackData->pMessage) ? callbackData->pMessage : "";
  std::lock_guard<std::mutex> lock(m_Mutex);
  m_File << "[" << SeverityName(messageSeverity) << "][" << TypeName(messageTypes) << "]";
  if (callbackData && callbackData->pMessageIdName) {
    m_File << "[" << callbackData->pMessageIdName << "]";
  }
  // Flushed so the output survives a crash.
  m_File << " " << message << std::endl;
}

VkDebugUtilsMessengerCreateInfoEXT ValidationLayerService::GetMessengerCreateInfo() {
  VkDebugUtilsMessengerCreateInfoEXT createInfo{};
  createInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
  createInfo.messageSeverity = m_SeverityMask;
  createInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
  createInfo.pfnUserCallback = MessengerCallback;
  createInfo.pUserData = this;
  return createInfo;
}

} // namespace vulkan
} // namespace gits

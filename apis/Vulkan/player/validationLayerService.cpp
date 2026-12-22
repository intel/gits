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
#include "messageBus.h"
#include "playerManager.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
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
  GITS_ASSERT(set, "Common.Shared.Validation: cannot set " + name + ".");
}

void UnsetEnvironmentValue(const std::string& name) {
#ifdef GITS_PLATFORM_WINDOWS
  const bool unset = _putenv_s(name.c_str(), "") == 0;
#else
  const bool unset = unsetenv(name.c_str()) == 0;
#endif
  GITS_ASSERT(unset, "Common.Shared.Validation: cannot unset " + name + ".");
}

using EnvironmentValues = std::vector<std::pair<std::string, std::string>>;

void AddEnvironmentOverride(EnvironmentValues& values,
                            const char* option,
                            const std::string& variable,
                            const std::string& value) {
  const char* current = std::getenv(variable.c_str());
  if (current && !SameValue(current, value)) {
    LOG_WARNING << "Common.Shared.Validation." << option << " overrides " << variable << "="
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
  const auto& config = Configurator::Get().common.shared.validation;
  EnvironmentValues values;
  AddLayerSetting(values, "Synchronization", "VALIDATE_SYNC",
                  config.synchronization ? "true" : "false");
  AddLayerSetting(values, "GpuValidation", "GPUAV_ENABLE", config.gpuValidation ? "true" : "false");
  return values;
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

LogLevel ToLogLevel(VkDebugUtilsMessageSeverityFlagBitsEXT severity) {
  if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
    return LogLevel::ERR;
  }
  if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
    return LogLevel::WARN;
  }
  if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT) {
    return LogLevel::INFO;
  }
  return LogLevel::TRACE;
}

} // namespace

ValidationLayerService::ValidationLayerService(PlayerManager& manager) : m_Manager(manager) {
  const auto& cfg = Configurator::Get();
  const auto& validation = cfg.common.shared.validation;
  m_Enabled = validation.enabled && cfg.common.player.execute;
  if (!m_Enabled) {
    return;
  }
  m_ValidationLog =
      std::make_unique<ValidationLog>(ApiBool::VK, validation.severity, validation.log);
  // Ask the layer only for the messages that are logged.
  constexpr std::pair<LogLevel, VkDebugUtilsMessageSeverityFlagBitsEXT> severityBits[] = {
      {LogLevel::TRACE, VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT},
      {LogLevel::INFO, VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT},
      {LogLevel::WARN, VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT},
      {LogLevel::ERR, VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT},
  };
  for (const auto& [level, bit] : severityBits) {
    if (m_ValidationLog->IsLogged(level)) {
      m_SeverityMask |= bit;
    }
  }
  if (cfg.common.shared.trace.enabled) {
    // The trace layers write TOPIC_LOG messages next to the API call that produced them.
    m_ValidationLog->AddListener([](LogLevel, const std::string& line) {
      MessageBus::get().publish({PUBLISHER_PLAYER, TOPIC_LOG},
                                std::make_shared<LogMessage>(LogLevel::TRACE, line));
    });
  }
  const auto& suppressLayers = cfg.vulkan.player.suppressLayers;
  if (std::find(suppressLayers.begin(), suppressLayers.end(), VALIDATION_LAYER_NAME) !=
      suppressLayers.end()) {
    LOG_WARNING << "Vulkan.Player.SuppressLayers lists " << VALIDATION_LAYER_NAME
                << ", but Common.Shared.Validation.Enabled is set - the layer is enabled.";
  }
}

void ValidationLayerService::PrepareInstanceCreate(VkInstanceCreateInfo* createInfo) {
  if (!m_Enabled || !createInfo) {
    return;
  }
  std::call_once(m_SetupFlag, [this] {
    CheckLayerAvailable();
    m_LayerSettingsEnvironment = GetLayerSettingsEnvironment();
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
      "Common.Shared.Validation: vkCreateDebugUtilsMessengerEXT is not available "
      "although VK_EXT_debug_utils was enabled, so validation messages cannot be collected.");

  const VkDebugUtilsMessengerCreateInfoEXT createInfo = GetMessengerCreateInfo();
  VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
  const VkResult result =
      dispatchTable.vkCreateDebugUtilsMessengerEXT(instance, &createInfo, nullptr, &messenger);
  GITS_ASSERT(result == VK_SUCCESS,
              "Common.Shared.Validation: vkCreateDebugUtilsMessengerEXT failed with " +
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
                                          VkDebugUtilsMessageTypeFlagsEXT /*messageTypes*/,
                                          const VkDebugUtilsMessengerCallbackDataEXT* callbackData,
                                          void* userData) {
  static_cast<ValidationLayerService*>(userData)->WriteMessage(messageSeverity, callbackData);
  return VK_FALSE;
}

void ValidationLayerService::CheckLayerAvailable() {
  auto enumerateLayers = m_Manager.GetGlobalDispatchTable().vkEnumerateInstanceLayerProperties;
  GITS_ASSERT(enumerateLayers != nullptr, "Common.Shared.Validation: the Vulkan loader does "
                                          "not provide vkEnumerateInstanceLayerProperties.");
  uint32_t count = 0;
  VkResult result = enumerateLayers(&count, nullptr);
  std::vector<VkLayerProperties> layers(count);
  if (result == VK_SUCCESS && count > 0) {
    result = enumerateLayers(&count, layers.data());
    layers.resize(count);
  }
  GITS_ASSERT(result == VK_SUCCESS || result == VK_INCOMPLETE,
              "Common.Shared.Validation: vkEnumerateInstanceLayerProperties failed with " +
                  std::to_string(result) + ".");
  const bool available =
      std::any_of(layers.begin(), layers.end(), [](const VkLayerProperties& layer) {
        return std::strcmp(layer.layerName, VALIDATION_LAYER_NAME) == 0;
      });
  GITS_ASSERT(available, std::string("Common.Shared.Validation.Enabled is set, but ") +
                             VALIDATION_LAYER_NAME +
                             " is not registered on this machine. Install the Vulkan SDK or "
                             "register the layer.");
}

void ValidationLayerService::WriteMessage(
    VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
    const VkDebugUtilsMessengerCallbackDataEXT* callbackData) {
  const char* message = (callbackData && callbackData->pMessage) ? callbackData->pMessage : "";
  const LogLevel severity = ToLogLevel(messageSeverity);
  if (callbackData && callbackData->pMessageIdName) {
    m_ValidationLog->Log(severity, callbackData->pMessageIdName, message);
  } else {
    m_ValidationLog->Log(
        severity, callbackData ? std::to_string(callbackData->messageIdNumber) : "", message);
  }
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

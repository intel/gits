// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "captureManager.h"
#include "configurator.h"
#include "gits.h"
#include "log.h"
#include "wrappersAuto.h"

#include <cstring>
#include <string_view>

namespace gits {
namespace vulkan {

CaptureManager* CaptureManager::m_Instance = nullptr;

thread_local unsigned CaptureManager::m_RecursionDepth = 0;

CaptureManager& CaptureManager::Get() {
  if (!m_Instance) {
    m_Instance = new CaptureManager();
  }
  return *m_Instance;
}

void CaptureManager::Cleanup() {
  if (m_Instance) {
    stream::OrderingRecorder* recorder = m_Instance->m_Recorder;
    delete m_Instance;
    m_Instance = nullptr;
    if (recorder != nullptr) {
      recorder->Close();
    }
  }
}

CaptureManager::CaptureManager() {
  if (Configurator::Get().common.recorder.enabled) {
    stream::RecordingSession& session = stream::RecordingSession::Get();
    m_Recorder = &session.GetOrderingRecorder();
    m_MapTrackingService = std::make_unique<MapTrackingService>(*this, *m_Recorder);
    session.SetHostWritePublisher([this] { m_MapTrackingService->SnapshotExportedMapped(); });
  }

  m_DispatchTablesHolder = std::make_unique<DispatchTablesHolder>(
      m_GlobalDispatchTable, m_InstanceDispatchTable, m_DeviceDispatchTable, m_DispatchTablesMutex);

  m_PluginService.SetDispatchTablesHolder(m_DispatchTablesHolder.get());
  m_PluginService.LoadPlugins();
  m_LayerManager.LoadLayers(*this, m_Recorder, m_PluginService);
  if (!WrapsCalls()) {
    LOG_INFO << "No stream is recorded. Vulkan device calls go directly to the driver.";
  } else if (m_Recorder == nullptr) {
    const bool handleKeys = MapsHandles();
    const bool commandKeys = m_LayerManager.CreatesCommandKeys();
    const char* keysNotNeeded = ".";
    if (!handleKeys && !commandKeys) {
      keysNotNeeded = ", which need neither handle nor command keys.";
    } else if (!handleKeys) {
      keysNotNeeded = ", which do not need handle keys.";
    } else if (!commandKeys) {
      keysNotNeeded = ", which do not need command keys.";
    }
    LOG_INFO << "No stream is recorded. Vulkan calls run only the enabled recorder layers"
             << keysNotNeeded;
  }
  MessageBus::get().subscribe({PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT},
                              [](Topic, const MessagePtr&) {
                                if (m_Instance != nullptr) {
                                  m_Instance->Shutdown();
                                }
                              });
}

CaptureManager::~CaptureManager() {
  if (m_Recorder != nullptr) {
    stream::RecordingSession::Get().SetHostWritePublisher({});
  }
  Shutdown();
}

void CaptureManager::Shutdown() {
  if (m_Shutdown.exchange(true)) {
    return;
  }
  m_LayerManager.Shutdown();
  m_PluginService.Shutdown();
}

void CaptureManager::LoadGlobalFunctions(PFN_vkGetInstanceProcAddr getProcAddr) {
  LoadGlobalLevelFunctions(getProcAddr, m_GlobalDispatchTable);
}

void CaptureManager::LoadInstanceFunctions(PFN_vkGetInstanceProcAddr getProcAddr,
                                           VkInstance instance) {
  void* dispatchKey = *reinterpret_cast<void**>(instance);
  std::unique_lock lock(m_DispatchTablesMutex);
  auto& dispatchTable = m_InstanceDispatchTable[dispatchKey];
  LoadInstanceLevelFunctions(getProcAddr, instance, dispatchTable);
  m_PluginService.SetVulkanInstanceDispatchTable(&dispatchTable);
}

void CaptureManager::LoadDeviceFunctions(PFN_vkGetDeviceProcAddr getProcAddr, VkDevice device) {
  void* dispatchKey = *reinterpret_cast<void**>(device);
  std::unique_lock lock(m_DispatchTablesMutex);
  auto& dispatchTable = m_LoadedDeviceDispatchTables.emplace_back();
  LoadDeviceLevelFunctions(getProcAddr, device, dispatchTable);
  m_DeviceDispatchTable[dispatchKey] = &dispatchTable;
  m_DeviceDispatchTableCache.Invalidate();
  m_PluginService.SetVulkanDeviceDispatchTable(&dispatchTable);
}

void CaptureManager::LoadDeviceFunctions(void* dispatchKey, VkDevice device) {
  std::unique_lock lock(m_DispatchTablesMutex);
  auto& instanceTable = m_InstanceDispatchTable[dispatchKey];
  PFN_vkGetDeviceProcAddr getDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
      instanceTable.vkGetInstanceProcAddr(instanceTable.instance, "vkGetDeviceProcAddr"));
  void* deviceDispatchKey = *reinterpret_cast<void**>(device);
  auto& dispatchTable = m_LoadedDeviceDispatchTables.emplace_back();
  LoadDeviceLevelFunctions(getDeviceProcAddr, device, dispatchTable);
  m_DeviceDispatchTable[deviceDispatchKey] = &dispatchTable;
  m_DeviceDispatchTableCache.Invalidate();
  m_PluginService.SetVulkanDeviceDispatchTable(&dispatchTable);
  m_PluginService.SetVulkanInstanceDispatchTable(&instanceTable);
}

PFN_vkVoidFunction CaptureManager::GetFunctionWrapper(const char* name) {
  auto it = g_FunctionWrappers.find(name);
  if (it != g_FunctionWrappers.end()) {
    return it->second;
  }
  return nullptr;
}

bool CaptureManager::WrapsCommand(const char* name) const {
  // vkDestroyDevice removes the device that the instance-level vkCreateDevice registered.
  if (WrapsCalls() || std::strcmp(name, "vkDestroyDevice") == 0) {
    return true;
  }
  const std::string_view command(name);
  bool deviceLevel = g_DeviceDispatchFunctions.contains(command);
  return !deviceLevel;
}

PFN_vkVoidFunction CaptureManager::GetDeviceDispatchFunction(const char* name) const {
  auto it = g_DeviceDispatchFunctions.find(name);
  return it != g_DeviceDispatchFunctions.end() ? it->second : nullptr;
}

} // namespace vulkan
} // namespace gits

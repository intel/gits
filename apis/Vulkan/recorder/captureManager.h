// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "gits.h"
#include "log.h"

#include "vulkanHeader2.h"
#include "pluginService.h"
#include "captureLayerManager.h"
#include "dispatchTableAuto.h"
#include "dispatchTableCache.h"
#include "dispatchTablesHolder.h"
#include "mapTrackingService.h"
#include "recordingSession.h"

#include <atomic>
#include <deque>
#include <shared_mutex>
#include <unordered_set>

namespace gits {
namespace vulkan {

class CaptureManager : public gits::noncopyable {
public:
  static CaptureManager& Get();
  static void Cleanup();
  void Shutdown();

  // While recording is disabled, the keys of the commands that only the layers see come from a
  // separate counter, as stream::RecordingSession opens the stream when it is constructed. When no
  // layer reads them either, the keys are 0.
  GITSKey CreateCommandKey() {
    if (m_Recorder == nullptr) {
      if (!m_LayerManager.CreatesCommandKeys()) {
        return 0;
      }
      return m_LayerCommandKey.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    return stream::RecordingSession::Get().CreateCommandKey();
  }

  GITSKey CreateHandleKey() {
    return m_HandleUniqueKey.fetch_add(1, std::memory_order_relaxed) + 1;
  }

  VkGlobalLevelDispatchTable& GetGlobalDispatchTable() {
    return m_GlobalDispatchTable;
  }

  template <typename Handle>
  VkInstanceLevelDispatchTable& GetInstanceDispatchTable(Handle handle) {
    void* dispatchKey = *reinterpret_cast<void**>(handle);
    std::shared_lock lock(m_DispatchTablesMutex);
    auto it = m_InstanceDispatchTable.find(dispatchKey);
    if (it == m_InstanceDispatchTable.end()) {
      // A miss here means this handle's first qword (the loader/ICD dispatch key) does not
      // match any VkInstance/VkPhysicalDevice registered via LoadInstanceFunctions. Calling
      // through a table for a key that was never registered would previously fall through to
      // operator[]'s silent default-insertion, handing back a zero-filled table whose function
      // pointers are all nullptr -- the caller then jumps to address 0 on the very next call.
      // Fail loudly and diagnosably instead (see HandleMapService::GetKeyLocked for the same
      // "log then GITS_ASSERT" convention used for the analogous handle-map miss).
      LOG_ERROR << "CaptureManager::GetInstanceDispatchTable: handle=0x" << std::hex
                << reinterpret_cast<uint64_t>(handle) << " dispatchKey=0x"
                << reinterpret_cast<uint64_t>(dispatchKey) << std::dec
                << " has no registered instance dispatch table. Either this is a "
                   "foreign/wrapped handle from another layer, or the object's loader dispatch "
                   "data was never stamped for this handle.";
      GITS_ASSERT(it != m_InstanceDispatchTable.end());
      static VkInstanceLevelDispatchTable emptyInstanceDispatchTable{};
      return emptyInstanceDispatchTable;
    }
    return it->second;
  }

  template <typename Handle>
  VkDeviceLevelDispatchTable& GetDeviceDispatchTable(Handle handle) {
    void* dispatchKey = *reinterpret_cast<void**>(handle);
    if (VkDeviceLevelDispatchTable* table = m_DeviceDispatchTableCache.Find(dispatchKey)) {
      return *table;
    }
    std::shared_lock lock(m_DispatchTablesMutex);
    auto it = m_DeviceDispatchTable.find(dispatchKey);
    if (it == m_DeviceDispatchTable.end()) {
      // Same class of bug as GetInstanceDispatchTable above: a genuine, non-recoverable
      // "no dispatch table for this handle" miss must fail loudly, not silently insert a
      // zero-filled table via operator[] (which is also unsafe to call while only holding the
      // shared/reader lock taken above -- unordered_map::operator[] mutates on insertion, so a
      // concurrent miss on another thread would be a data race on top of the null-table crash).
      // Known causes: a queue/command buffer whose loader dispatch data was never associated
      // with a device this recorder intercepted (e.g. a handle created through a non-standard,
      // driver-internal path rather than vkGetDeviceQueue/vkAllocateCommandBuffers), or a
      // genuinely foreign/wrapped handle from another layer in the chain.
      LOG_ERROR << "CaptureManager::GetDeviceDispatchTable: handle=0x" << std::hex
                << reinterpret_cast<uint64_t>(handle) << " dispatchKey=0x"
                << reinterpret_cast<uint64_t>(dispatchKey) << std::dec
                << " has no registered device dispatch table. Either this is a "
                   "foreign/wrapped handle from another layer, or the object's loader dispatch "
                   "data does not match any VkDevice this recorder intercepted via "
                   "LoadDeviceFunctions.";
      GITS_ASSERT(it != m_DeviceDispatchTable.end());
      static VkDeviceLevelDispatchTable emptyDeviceDispatchTable{};
      return emptyDeviceDispatchTable;
    }
    VkDeviceLevelDispatchTable& table = *it->second;
    m_DeviceDispatchTableCache.Store(dispatchKey, table);
    return table;
  }

  // An instance/device created inside another Vulkan call belongs to the driver (e.g. one behind
  // its present path). Its children share its dispatch key, so later calls on any of
  // them pass through unrecorded instead of asserting on a never-registered handle.
  template <typename Handle>
  void MarkDriverInternal(Handle handle) {
    void* dispatchKey = *reinterpret_cast<void**>(handle);
    std::unique_lock lock(m_DispatchTablesMutex);
    if (m_DriverInternalDispatchKeys.insert(dispatchKey).second) {
      m_DriverInternalCount.fetch_add(1, std::memory_order_release);
      LOG_INFO << "Vulkan handle 0x" << std::hex << reinterpret_cast<uint64_t>(handle) << std::dec
               << " was created inside another Vulkan call - treating it as driver-internal, "
                  "its calls are not recorded";
    }
  }

  template <typename Handle>
  void UnmarkDriverInternal(Handle handle) {
    if (m_DriverInternalCount.load(std::memory_order_acquire) == 0 || handle == VK_NULL_HANDLE) {
      return;
    }
    void* dispatchKey = *reinterpret_cast<void**>(handle);
    std::unique_lock lock(m_DispatchTablesMutex);
    if (m_DriverInternalDispatchKeys.erase(dispatchKey) != 0) {
      m_DriverInternalCount.fetch_sub(1, std::memory_order_release);
    }
  }

  template <typename Handle>
  bool IsDriverInternal(Handle handle) {
    if (m_DriverInternalCount.load(std::memory_order_acquire) == 0 || handle == VK_NULL_HANDLE) {
      return false;
    }
    void* dispatchKey = *reinterpret_cast<void**>(handle);
    std::shared_lock lock(m_DispatchTablesMutex);
    return m_DriverInternalDispatchKeys.count(dispatchKey) != 0;
  }

  DispatchTablesHolder& GetDispatchTablesHolder() {
    return *m_DispatchTablesHolder;
  }

  std::vector<Layer*>& GetPreLayers() {
    return m_LayerManager.GetPreLayers();
  }

  std::vector<Layer*>& GetPostLayers() {
    return m_LayerManager.GetPostLayers();
  }

  bool WrapsCalls() const {
    return m_LayerManager.WrapsCalls();
  }

  bool MapsHandles() const {
    return m_LayerManager.MapsHandles();
  }

  uint32_t IncrementRecursionDepth() {
    return ++m_RecursionDepth;
  }

  void DecrementRecursionDepth() {
    --m_RecursionDepth;
  }

  void LoadGlobalFunctions(PFN_vkGetInstanceProcAddr getProcAddr);
  void LoadInstanceFunctions(PFN_vkGetInstanceProcAddr getProcAddr, VkInstance instance);
  void LoadDeviceFunctions(PFN_vkGetDeviceProcAddr getProcAddr, VkDevice device);
  void LoadDeviceFunctions(void* dispatchKey, VkDevice device);

  PFN_vkVoidFunction GetFunctionWrapper(const char* name);
  // Whether the application gets the wrapper of the command instead of the driver function: always
  // while a layer needs the calls, otherwise only for the instance-level commands.
  bool WrapsCommand(const char* name) const;
  // Calls the driver through the dispatch table of the device that owns the first parameter,
  // without recording. Null if the command is not device-level.
  PFN_vkVoidFunction GetDeviceDispatchFunction(const char* name) const;

  // Only while recording.
  MapTrackingService& GetMapTrackingService() {
    GITS_ASSERT(m_MapTrackingService != nullptr);
    return *m_MapTrackingService;
  }

private:
  CaptureManager();
  ~CaptureManager();

private:
  static CaptureManager* m_Instance;
  // Null while recording is disabled.
  stream::OrderingRecorder* m_Recorder{};
  alignas(64) std::atomic<GITSKey> m_LayerCommandKey{0};
  CaptureLayerManager m_LayerManager;

  //std::atomic<uint32_t> m_RecursionDepth{0};
  static thread_local uint32_t m_RecursionDepth;
  std::atomic<GITSKey> m_HandleUniqueKey{0};
  std::atomic<bool> m_Shutdown{false};
  VkGlobalLevelDispatchTable m_GlobalDispatchTable{};
  std::shared_mutex m_DispatchTablesMutex;
  std::unordered_map<void*, VkInstanceLevelDispatchTable> m_InstanceDispatchTable{};
  std::unordered_map<void*, VkDeviceLevelDispatchTable*> m_DeviceDispatchTable{};
  // A table is never changed or freed once published: other threads may still call through it
  // after a new device with the same dispatch key got its own table.
  std::deque<VkDeviceLevelDispatchTable> m_LoadedDeviceDispatchTables{};
  DispatchTableCache<VkDeviceLevelDispatchTable> m_DeviceDispatchTableCache;
  std::unordered_set<void*> m_DriverInternalDispatchKeys{};
  std::atomic<uint32_t> m_DriverInternalCount{0};
  std::unique_ptr<DispatchTablesHolder> m_DispatchTablesHolder;
  PluginService m_PluginService;

  std::unique_ptr<MapTrackingService> m_MapTrackingService;
};

class RecursionGuard : public gits::noncopyable {
public:
  RecursionGuard() = default;
  RecursionGuard(const RecursionGuard&) = delete;
  RecursionGuard& operator=(const RecursionGuard&) = delete;
  ~RecursionGuard() {
    try {
      auto& manager = CaptureManager::Get();
      manager.DecrementRecursionDepth();
    } catch (...) {
      topmost_exception_handler("RecursionGuard::~RecursionGuard()");
    }
  }

  operator bool() {
    auto& manager = CaptureManager::Get();
    uint32_t depth = manager.IncrementRecursionDepth();
    return depth == 1;
  }
};

} // namespace vulkan
} // namespace gits

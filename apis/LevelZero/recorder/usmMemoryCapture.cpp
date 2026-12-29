// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "usmMemoryCapture.h"

#include "captureManager.h"
#include "commandsCustom.h"
#include "handleKeyService.h"
#include "imageService.h"
#include "zeDispatchAuto.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gits::levelzero {

namespace {

uint64_t AddressOf(const void* pointer) {
  return reinterpret_cast<uintptr_t>(pointer);
}

template <typename T>
uint64_t TimelineOf(T handle) {
  return reinterpret_cast<uintptr_t>(handle);
}

// A marker of the recorder (see usmMemoryCapture.h): an event that a barrier of an immediate
// command list signals, or a command list without commands and the fence its execution on a
// command queue signals. Owner is the context of the event or the queue of the fence.
struct MarkerObject {
  void* Owner{};
  ze_event_handle_t Event{};
  ze_command_list_handle_t CommandList{};
  ze_fence_handle_t Fence{};
  // Whether UsmMemoryService holds the marker.
  bool InUse{};
  // Whether the recorder destroyed its driver objects in preparation for destroying its
  // owner, which the application may do only after the commands before the marker ended.
  bool Destroyed{};
};

// The markers of an owner. Retiring are those UsmMemoryService released before they completed,
// which the driver may still signal.
struct MarkerObjects {
  std::vector<MarkerObject*> All;
  std::vector<MarkerObject*> Free;
  std::vector<MarkerObject*> Retiring;
};

// The events of the markers of a context, created EVENTS_PER_POOL at a time.
struct ContextMarkers {
  std::vector<ze_event_pool_handle_t> Pools;
  MarkerObjects Markers;
};

struct QueueInfo {
  uint64_t Id{};
  ze_context_handle_t Context{};
  ze_device_handle_t Device{};
  uint32_t Ordinal{};
  ze_command_queue_mode_t Mode{ZE_COMMAND_QUEUE_MODE_DEFAULT};
  MarkerObjects Markers;
};

// What the commands appended to a command list that is not immediate reach, as addresses,
// whether they access host or shared memory indirectly, and whether they reach the memory
// resident when the list is executed.
struct ListReach {
  std::unordered_set<uint64_t> Addresses;
  std::set<std::pair<uint64_t, uint64_t>> Ranges;
  bool IndirectHost{};
  bool IndirectShared{};
  bool Resident{};

  void Add(const Reach& reach) {
    Addresses.insert(reach.Addresses.begin(), reach.Addresses.end());
    Ranges.insert(reach.Ranges.begin(), reach.Ranges.end());
    IndirectHost = IndirectHost || reach.IndirectHost;
    IndirectShared = IndirectShared || reach.IndirectShared;
    Resident = Resident || reach.Resident;
  }
  void Merge(const ListReach& other) {
    Addresses.insert(other.Addresses.begin(), other.Addresses.end());
    Ranges.insert(other.Ranges.begin(), other.Ranges.end());
    IndirectHost = IndirectHost || other.IndirectHost;
    IndirectShared = IndirectShared || other.IndirectShared;
    Resident = Resident || other.Resident;
  }
  bool Empty() const {
    return Addresses.empty() && Ranges.empty() && !IndirectHost && !IndirectShared && !Resident;
  }
  void AddTo(Reach& reach) const {
    reach.Addresses.insert(reach.Addresses.end(), Addresses.begin(), Addresses.end());
    reach.Ranges.insert(reach.Ranges.end(), Ranges.begin(), Ranges.end());
    reach.IndirectHost = reach.IndirectHost || IndirectHost;
    reach.IndirectShared = reach.IndirectShared || IndirectShared;
    reach.Resident = reach.Resident || Resident;
  }
};

struct CommandListInfo {
  uint64_t Id{};
  ze_context_handle_t Context{};
  ze_device_handle_t Device{};
  std::optional<ze_command_queue_mode_t> ImmediateMode;
  ListReach Reads;
  ListReach Writes;
  std::map<uint64_t, ListReach> EventWrites;
  std::map<uint64_t, std::set<uint64_t>> EventCovers;
};

// A barrier that signals `event` ends after all commands before it on the list, so waiting for
// the event also tells that what they write ended: the unsignaled writes move to it, and the
// events of the others are covered by it.
void BarrierSignaled(CommandListInfo& info, uint64_t event) {
  std::set<uint64_t> covered;
  for (const auto& [other, writes] : info.EventWrites) {
    covered.insert(other);
  }
  for (const auto& [other, events] : info.EventCovers) {
    covered.insert(other);
    covered.insert(events.begin(), events.end());
  }
  covered.erase(event);
  if (!covered.empty()) {
    info.EventCovers[event].insert(covered.begin(), covered.end());
  }
  if (!info.Writes.Empty()) {
    info.EventWrites[event].Merge(info.Writes);
    info.Writes = {};
  }
}

constexpr uint32_t EVENTS_PER_POOL = 64;

std::mutex g_Mutex;
std::unordered_map<ze_context_handle_t, ContextMarkers> g_Contexts;
std::unordered_map<ze_command_queue_handle_t, QueueInfo> g_Queues;
std::unordered_map<ze_command_list_handle_t, CommandListInfo> g_CommandLists;
UsmGraphMemory g_GraphMemory;
std::atomic<size_t> g_GraphCaptures{};
// A common sequence lets a context destroy remember which queues and lists it covers.
uint64_t g_LastQueueOrListId{};

// Host, shared and device memory the stream allocated, and the global variables of modules, by
// their start, with the context and the device of host and shared memory.
struct Range {
  size_t Size{};
  uint64_t Id{};
  ze_context_handle_t Context{};
  ze_device_handle_t Device{};
};
std::mutex g_RangesMutex;
std::map<uint64_t, Range> g_Ranges;
uint64_t g_LastRangeId{};

// Each module's globals and functions, with their range identities at placement. Another
// module or allocation may get the same address before the module's destroy returns.
std::mutex g_GlobalsMutex;
std::unordered_map<GITSKey, std::unordered_map<const void*, uint64_t>> g_Globals;

uint64_t KeepRange(const void* allocated,
                   size_t size,
                   ze_context_handle_t context = nullptr,
                   ze_device_handle_t device = nullptr) {
  const std::lock_guard lock(g_RangesMutex);
  g_Ranges[AddressOf(allocated)] = {size, ++g_LastRangeId, context, device};
  return g_LastRangeId;
}

// The identity of the range that starts at `address`, or 0 if none does.
uint64_t RangeAt(const void* address) {
  const std::lock_guard lock(g_RangesMutex);
  const auto it = g_Ranges.find(AddressOf(address));
  return it != g_Ranges.end() ? it->second.Id : 0;
}

// No-op if another range than `id` starts at `address` now.
void ForgetRange(const void* address, uint64_t id) {
  const std::lock_guard lock(g_RangesMutex);
  const auto it = g_Ranges.find(AddressOf(address));
  if (it != g_Ranges.end() && it->second.Id == id) {
    g_Ranges.erase(it);
  }
}

// Whether `value` is the address of a byte of memory the stream allocated, or of its end if
// `orEnd`.
bool IsAddressInRange(uint64_t value, bool orEnd = true) {
  const std::lock_guard lock(g_RangesMutex);
  auto it = g_Ranges.upper_bound(value);
  if (it == g_Ranges.begin()) {
    return false;
  }
  --it;
  return orEnd ? value - it->first <= it->second.Size : value - it->first < it->second.Size;
}

[[noreturn]] void RefuseMarker(const char* command) {
  throw std::runtime_error(
      std::string("The Level Zero driver refused the marker the recorder adds after ") + command +
      " to learn when commands that may write host or shared memory ended. Record the stream "
      "on a system with more resources.");
}

// The info of `commandList`, which the driver is asked for if the recorder did not see the
// command list created. Takes g_Mutex. A null handle has no command list for the driver to be
// asked about, and the call the application made with it reports the error: it gets an empty
// info that is not kept.
CommandListInfo& CommandListInfoLocked(ze_command_list_handle_t commandList) {
  if (commandList == nullptr) {
    static CommandListInfo none;
    none = {};
    return none;
  }
  const auto it = g_CommandLists.find(commandList);
  if (it != g_CommandLists.end()) {
    return it->second;
  }
  CommandListInfo info;
  info.Id = ++g_LastQueueOrListId;
  ze_bool_t immediate = false;
  g_DispatchTable.zeCommandListIsImmediate.load(std::memory_order_acquire)(commandList, &immediate);
  g_DispatchTable.zeCommandListGetContextHandle.load(std::memory_order_acquire)(commandList,
                                                                                &info.Context);
  if (immediate) {
    g_DispatchTable.zeCommandListGetDeviceHandle.load(std::memory_order_acquire)(commandList,
                                                                                 &info.Device);
    ze_command_queue_mode_t mode = ZE_COMMAND_QUEUE_MODE_DEFAULT;
    g_DispatchTable.zeCommandListImmediateGetMode.load(std::memory_order_acquire)(commandList,
                                                                                  &mode);
    info.ImmediateMode = mode;
  }
  return g_CommandLists.emplace(commandList, std::move(info)).first->second;
}

// The last free marker of `markers`, which has one, taken for UsmMemoryService.
MarkerObject* TakeFreeLocked(MarkerObjects& markers) {
  MarkerObject* marker = markers.Free.back();
  markers.Free.pop_back();
  marker->InUse = true;
  return marker;
}

// Adds the new `marker` to `markers` as a free one.
void AddFreeLocked(MarkerObjects& markers, MarkerObject* marker) {
  markers.All.push_back(marker);
  markers.Free.push_back(marker);
}

// Whether the driver signaled the event or the fence of `marker`.
bool CompletedLocked(const MarkerObject& marker) {
  if (marker.Event != nullptr) {
    return g_DispatchTable.zeEventQueryStatus.load(std::memory_order_acquire)(marker.Event) ==
           ZE_RESULT_SUCCESS;
  }
  return g_DispatchTable.zeFenceQueryStatus.load(std::memory_order_acquire)(marker.Fence) ==
         ZE_RESULT_SUCCESS;
}

void ResetLocked(const MarkerObject& marker) {
  if (marker.Event != nullptr) {
    g_DispatchTable.zeEventHostReset.load(std::memory_order_acquire)(marker.Event);
  } else {
    g_DispatchTable.zeFenceReset.load(std::memory_order_acquire)(marker.Fence);
  }
}

// Whether `markers` has a free marker, after moving those of the retiring ones that completed to
// the free ones, reset, if it had none.
bool HasFreeLocked(MarkerObjects& markers) {
  if (markers.Free.empty()) {
    std::erase_if(markers.Retiring, [&](MarkerObject* marker) {
      if (!CompletedLocked(*marker)) {
        return false;
      }
      ResetLocked(*marker);
      markers.Free.push_back(marker);
      return true;
    });
  }
  return !markers.Free.empty();
}

// An event of a marker of `context`; null if the driver refuses one. Takes g_Mutex.
MarkerObject* TakeEventLocked(ze_context_handle_t context) {
  ContextMarkers& contextMarkers = g_Contexts[context];
  MarkerObjects& markers = contextMarkers.Markers;
  if (!HasFreeLocked(markers)) {
    ze_event_pool_desc_t poolDesc{ZE_STRUCTURE_TYPE_EVENT_POOL_DESC, nullptr,
                                  ZE_EVENT_POOL_FLAG_HOST_VISIBLE, EVENTS_PER_POOL};
    ze_event_pool_handle_t pool = nullptr;
    if (g_DispatchTable.zeEventPoolCreate.load(std::memory_order_acquire)(
            context, &poolDesc, 0, nullptr, &pool) != ZE_RESULT_SUCCESS) {
      return nullptr;
    }
    contextMarkers.Pools.push_back(pool);
    for (uint32_t index = 0; index < EVENTS_PER_POOL; ++index) {
      ze_event_desc_t eventDesc{ZE_STRUCTURE_TYPE_EVENT_DESC, nullptr, index,
                                ZE_EVENT_SCOPE_FLAG_HOST, 0};
      ze_event_handle_t event = nullptr;
      if (g_DispatchTable.zeEventCreate.load(std::memory_order_acquire)(pool, &eventDesc, &event) !=
          ZE_RESULT_SUCCESS) {
        break;
      }
      AddFreeLocked(markers, new MarkerObject{context, event});
    }
    if (markers.Free.empty()) {
      return nullptr;
    }
  }
  return TakeFreeLocked(markers);
}

// A command list and a fence of a marker of `queue`; null if the driver refuses them. Takes
// g_Mutex.
MarkerObject* TakeFenceLocked(ze_command_queue_handle_t queue, QueueInfo& info) {
  if (!HasFreeLocked(info.Markers)) {
    ze_command_list_desc_t listDesc{ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC, nullptr, info.Ordinal, 0};
    ze_command_list_handle_t commandList = nullptr;
    if (g_DispatchTable.zeCommandListCreate.load(std::memory_order_acquire)(
            info.Context, info.Device, &listDesc, &commandList) != ZE_RESULT_SUCCESS) {
      return nullptr;
    }
    ze_fence_desc_t fenceDesc{ZE_STRUCTURE_TYPE_FENCE_DESC, nullptr, 0};
    ze_fence_handle_t fence = nullptr;
    if (g_DispatchTable.zeCommandListClose.load(std::memory_order_acquire)(commandList) !=
            ZE_RESULT_SUCCESS ||
        g_DispatchTable.zeFenceCreate.load(std::memory_order_acquire)(queue, &fenceDesc, &fence) !=
            ZE_RESULT_SUCCESS) {
      g_DispatchTable.zeCommandListDestroy.load(std::memory_order_acquire)(commandList);
      return nullptr;
    }
    AddFreeLocked(info.Markers, new MarkerObject{queue, nullptr, commandList, fence});
  }
  return TakeFreeLocked(info.Markers);
}

// Gives `marker` back to its owner, from whose free markers it was taken, among the retiring ones
// if `retiring`.
void ReturnLocked(MarkerObject* marker, bool retiring = false) {
  marker->InUse = false;
  MarkerObjects* markers = nullptr;
  if (marker->Event != nullptr) {
    markers = &g_Contexts[static_cast<ze_context_handle_t>(marker->Owner)].Markers;
  } else if (const auto queue =
                 g_Queues.find(static_cast<ze_command_queue_handle_t>(marker->Owner));
             queue != g_Queues.end()) {
    markers = &queue->second.Markers;
  }
  if (markers != nullptr) {
    (retiring ? markers->Retiring : markers->Free).push_back(marker);
  }
}

Marker AddMarker(Timeline timeline) {
  std::unique_lock lock(g_Mutex);
  const auto commandList = reinterpret_cast<ze_command_list_handle_t>(timeline);
  const auto listIt = g_CommandLists.find(commandList);
  if (listIt != g_CommandLists.end()) {
    MarkerObject* marker = TakeEventLocked(listIt->second.Context);
    lock.unlock();
    if (marker == nullptr) {
      return nullptr;
    }
    if (g_DispatchTable.zeCommandListAppendBarrier.load(std::memory_order_acquire)(
            commandList, marker->Event, 0, nullptr) != ZE_RESULT_SUCCESS) {
      lock.lock();
      ReturnLocked(marker);
      return nullptr;
    }
    return marker;
  }
  const auto queue = reinterpret_cast<ze_command_queue_handle_t>(timeline);
  const auto queueIt = g_Queues.find(queue);
  if (queueIt == g_Queues.end()) {
    return nullptr;
  }
  MarkerObject* marker = TakeFenceLocked(queue, queueIt->second);
  lock.unlock();
  if (marker == nullptr) {
    return nullptr;
  }
  if (g_DispatchTable.zeCommandQueueExecuteCommandLists.load(std::memory_order_acquire)(
          queue, 1, &marker->CommandList, marker->Fence) != ZE_RESULT_SUCCESS) {
    lock.lock();
    ReturnLocked(marker);
    return nullptr;
  }
  return marker;
}

bool MarkerEnded(Marker handle) {
  const std::lock_guard lock(g_Mutex);
  const auto* marker = static_cast<const MarkerObject*>(handle);
  return marker->Destroyed || CompletedLocked(*marker);
}

void ReleaseMarker(Marker handle) {
  const std::lock_guard lock(g_Mutex);
  auto* marker = static_cast<MarkerObject*>(handle);
  if (marker->Destroyed) {
    delete marker;
    return;
  }
  if (!CompletedLocked(*marker)) {
    ReturnLocked(marker, true);
    return;
  }
  ResetLocked(*marker);
  ReturnLocked(marker);
}

// Destroys the driver objects of `markers` and forgets them. A marker the service holds stays
// until it releases it, found ended from now on.
void DestroyMarkersLocked(MarkerObjects& markers) {
  for (MarkerObject* marker : markers.All) {
    if (marker->Event != nullptr) {
      g_DispatchTable.zeEventDestroy.load(std::memory_order_acquire)(marker->Event);
    } else {
      g_DispatchTable.zeFenceDestroy.load(std::memory_order_acquire)(marker->Fence);
      g_DispatchTable.zeCommandListDestroy.load(std::memory_order_acquire)(marker->CommandList);
    }
    if (marker->InUse) {
      marker->Destroyed = true;
    } else {
      delete marker;
    }
  }
  markers = {};
}

bool Readable(uint64_t address, size_t size) {
  constexpr DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                             PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
  const auto* begin = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(address));
  const uint8_t* end = begin + size;
  for (const uint8_t* at = begin; at < end;) {
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(at, &info, sizeof(info)) == 0 || info.State != MEM_COMMIT ||
        (info.Protect & readable) == 0 || (info.Protect & PAGE_GUARD) != 0) {
      return false;
    }
    at = static_cast<const uint8_t*>(info.BaseAddress) + info.RegionSize;
  }
  return true;
}

// The immediate command list on which the recorder copies shared memory of a device that the
// driver moved to it (UsmDriver::ReadThroughDevice), and the event of the copy. A broken reader
// has no command list.
//
// The list is of the first group of queues. Do not use a copy engine here: a copy from shared
// memory on one can deadlock with a fault of the host on that memory.
struct DeviceReader {
  ze_command_list_handle_t CommandList{};
  ze_event_pool_handle_t Pool{};
  ze_event_handle_t Event{};
  // Host memory of the context the copies write.
  void* Staging{};
  size_t StagingSize{};
};

std::mutex g_DeviceReadersMutex;
std::map<std::pair<ze_context_handle_t, ze_device_handle_t>, DeviceReader> g_DeviceReaders;

// The reader of `device` in `context`, created at the first read; null if the driver refuses
// it. Takes g_DeviceReadersMutex.
DeviceReader* DeviceReaderLocked(ze_context_handle_t context, ze_device_handle_t device) {
  const auto key = std::make_pair(context, device);
  if (const auto it = g_DeviceReaders.find(key); it != g_DeviceReaders.end()) {
    return it->second.CommandList != nullptr ? &it->second : nullptr;
  }
  DeviceReader& reader = g_DeviceReaders[key];
  const ze_command_queue_desc_t queueDesc{
      ZE_STRUCTURE_TYPE_COMMAND_QUEUE_DESC, nullptr, 0, 0, 0, ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS,
      ZE_COMMAND_QUEUE_PRIORITY_NORMAL};
  ze_event_pool_desc_t poolDesc{ZE_STRUCTURE_TYPE_EVENT_POOL_DESC, nullptr,
                                ZE_EVENT_POOL_FLAG_HOST_VISIBLE, 1};
  const ze_event_desc_t eventDesc{ZE_STRUCTURE_TYPE_EVENT_DESC, nullptr, 0,
                                  ZE_EVENT_SCOPE_FLAG_HOST, 0};
  ze_command_list_handle_t commandList = nullptr;
  if (g_DispatchTable.zeEventPoolCreate.load(std::memory_order_acquire)(
          context, &poolDesc, 0, nullptr, &reader.Pool) != ZE_RESULT_SUCCESS ||
      g_DispatchTable.zeEventCreate.load(std::memory_order_acquire)(
          reader.Pool, &eventDesc, &reader.Event) != ZE_RESULT_SUCCESS ||
      g_DispatchTable.zeCommandListCreateImmediate.load(std::memory_order_acquire)(
          context, device, &queueDesc, &commandList) != ZE_RESULT_SUCCESS) {
    return nullptr;
  }
  reader.CommandList = commandList;
  return &reader;
}

// A device of `context` for shared memory allocated for none: one a queue of the context is of.
// Takes g_Mutex.
ze_device_handle_t DeviceOfContext(ze_context_handle_t context) {
  const std::lock_guard lock(g_Mutex);
  for (const auto& [queue, info] : g_Queues) {
    if (info.Context == context && info.Device != nullptr) {
      return info.Device;
    }
  }
  return nullptr;
}

bool ReadThroughDevice(uint64_t address, uint8_t* destination, size_t size) {
  // A copy the application's commands hold back longer is a failure, rather than a recording
  // that waits for the host forever.
  constexpr uint64_t TIMEOUT_NS = 60'000'000'000;
  ze_context_handle_t context = nullptr;
  ze_device_handle_t device = nullptr;
  {
    const std::lock_guard lock(g_RangesMutex);
    const auto it = g_Ranges.find(address);
    if (it == g_Ranges.end()) {
      return false;
    }
    context = it->second.Context;
    device = it->second.Device;
  }
  if (context == nullptr) {
    return false;
  }
  if (device == nullptr) {
    device = DeviceOfContext(context);
    if (device == nullptr) {
      return false;
    }
  }
  const std::lock_guard lock(g_DeviceReadersMutex);
  DeviceReader* reader = DeviceReaderLocked(context, device);
  if (reader == nullptr) {
    return false;
  }
  if (reader->StagingSize < size) {
    if (reader->Staging != nullptr) {
      g_DispatchTable.zeMemFree.load(std::memory_order_acquire)(context, reader->Staging);
      reader->Staging = nullptr;
      reader->StagingSize = 0;
    }
    const ze_host_mem_alloc_desc_t hostDesc{ZE_STRUCTURE_TYPE_HOST_MEM_ALLOC_DESC, nullptr, 0};
    if (g_DispatchTable.zeMemAllocHost.load(std::memory_order_acquire)(
            context, &hostDesc, size, 0, &reader->Staging) != ZE_RESULT_SUCCESS) {
      reader->Staging = nullptr;
      return false;
    }
    reader->StagingSize = size;
  }
  const void* source = reinterpret_cast<const void*>(static_cast<uintptr_t>(address));
  if (g_DispatchTable.zeCommandListAppendMemoryCopy.load(std::memory_order_acquire)(
          reader->CommandList, reader->Staging, source, size, reader->Event, 0, nullptr) !=
      ZE_RESULT_SUCCESS) {
    return false;
  }
  if (g_DispatchTable.zeEventHostSynchronize.load(std::memory_order_acquire)(
          reader->Event, TIMEOUT_NS) != ZE_RESULT_SUCCESS) {
    // The copy may still write the staging memory, which is not freed.
    reader->CommandList = nullptr;
    reader->Staging = nullptr;
    return false;
  }
  g_DispatchTable.zeEventHostReset.load(std::memory_order_acquire)(reader->Event);
  std::memcpy(destination, reader->Staging, size);
  return true;
}

// Destroys the readers of `context`. Takes g_DeviceReadersMutex.
void DestroyDeviceReaders(ze_context_handle_t context) {
  const std::lock_guard lock(g_DeviceReadersMutex);
  for (auto it = g_DeviceReaders.begin(); it != g_DeviceReaders.end();) {
    if (it->first.first != context) {
      ++it;
      continue;
    }
    DeviceReader& reader = it->second;
    if (reader.CommandList != nullptr) {
      g_DispatchTable.zeCommandListDestroy.load(std::memory_order_acquire)(reader.CommandList);
    }
    if (reader.Event != nullptr) {
      g_DispatchTable.zeEventDestroy.load(std::memory_order_acquire)(reader.Event);
    }
    if (reader.Pool != nullptr) {
      g_DispatchTable.zeEventPoolDestroy.load(std::memory_order_acquire)(reader.Pool);
    }
    if (reader.Staging != nullptr) {
      g_DispatchTable.zeMemFree.load(std::memory_order_acquire)(context, reader.Staging);
    }
    it = g_DeviceReaders.erase(it);
  }
}

// The service, which calls the driver from the first call that asks for it on.
UsmMemoryService& Service() {
  static std::once_flag once;
  std::call_once(once, [] {
    UsmDriver driver;
    driver.CreateCommandKey = [] { return CaptureManager::Get().CreateCommandKey(); };
    driver.AddMarker = AddMarker;
    driver.Ended = MarkerEnded;
    driver.ReleaseMarker = ReleaseMarker;
    driver.Readable = Readable;
    driver.ReadThroughDevice = ReadThroughDevice;
    driver.IsAddress = [](uint64_t value) { return IsAddressInRange(value); };
    auto& service = UsmMemoryService::Get();
    service.SetDriver(std::move(driver));
    // Copies take at most half the physical memory of the system.
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    service.SetCopyLimit(GlobalMemoryStatusEx(&memory) != 0
                             ? static_cast<size_t>(memory.ullTotalPhys / 2)
                             : SIZE_MAX);
  });
  return UsmMemoryService::Get();
}

// Gives the layers a MemoryUpdateCommand for each of `updates`, at the key it took. A stream
// being recorded stops before updates that may hold what a device wrote
// (UsmMemoryService::Failure).
void Record(std::vector<UsmMemoryService::Update> updates) {
  if (const auto failure = Service().Failure()) {
    throw std::runtime_error(*failure + " The recording stops here.");
  }
  CaptureManager& manager = CaptureManager::Get();
  for (auto& update : updates) {
    MemoryUpdateCommand command(CurrentThreadId());
    command.m_Key = update.Key;
    command.m_Address = update.Address;
    for (auto& region : update.Regions) {
      command.m_Regions.push_back({region.Offset, std::move(region.Data)});
    }
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  }
}

// Resolve writers before reading the memory, then reserve them before submission.
UsmCaptured Capture(const UsmUse& use, const void* signal) {
  auto& service = Service();
  if (!service.HasAllocations()) {
    return {};
  }
  UsmMemoryService::Captured captured;
  if (!use.Writes.Empty() || !use.EventWrites.empty()) {
    captured = service.Resolve(use.Writes, use.EventWrites, use.EventCovers);
  }
  Reach reach = use.Reads;
  reach.Add(use.Writes);
  for (const auto& [event, writes] : use.EventWrites) {
    reach.Add(writes);
  }
  if (!reach.Empty()) {
    Record(service.Capture(reach));
  }
  service.Reserve(captured, AddressOf(signal));
  return UsmCaptured(std::move(captured));
}

// A wait can bring an immediate list into a graph without an explicit begin. Ask the
// driver only while a capture exists, outside g_Mutex, so forks and pauses follow it too.
bool CapturingGraph(ze_command_list_handle_t list) {
  if (g_GraphCaptures == 0) {
    return false;
  }
  const auto result =
      g_DispatchTable.zeCommandListIsGraphCaptureEnabledExt.load(std::memory_order_acquire)(list);
  if (result != ZE_RESULT_QUERY_TRUE && result != ZE_RESULT_QUERY_FALSE) {
    throw std::runtime_error("Level Zero: cannot determine whether a command list is capturing "
                             "a graph. The recorder cannot track its host memory.");
  }
  return result == ZE_RESULT_QUERY_TRUE;
}

// What the `count` command lists reach.
UsmUse ReachOfLists(uint32_t count, const ze_command_list_handle_t* commandLists) {
  const std::lock_guard lock(g_Mutex);
  UsmUse use;
  for (uint32_t i = 0; i < count; ++i) {
    const CommandListInfo& info = CommandListInfoLocked(commandLists[i]);
    info.Reads.AddTo(use.Reads);
    info.Writes.AddTo(use.Writes);
    for (const auto& [event, writes] : info.EventWrites) {
      writes.AddTo(use.EventWrites[event]);
    }
    for (const auto& [event, covered] : info.EventCovers) {
      use.EventCovers[event].insert(use.EventCovers[event].end(), covered.begin(), covered.end());
    }
  }
  return use;
}

// Runs after the handler of the driver made memory readable that the host touched (see
// UsmMemoryService), before the access that faulted.
LONG CALLBACK UsmAccessContinued(EXCEPTION_POINTERS* exception) {
  const EXCEPTION_RECORD* record = exception->ExceptionRecord;
  if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2) {
    UsmMemoryService::Get().Faulted(record->ExceptionInformation[1]);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

// The handler runs first among those of the continue phase, which another one that ends the
// phase would otherwise hide. The recorder changes no protection of memory: the faults are
// those of the driver.
void WatchUsmAccesses() {
  static std::once_flag once;
  std::call_once(once, [] {
    if (AddVectoredContinueHandler(1, UsmAccessContinued) == nullptr) {
      throw std::runtime_error(
          "The Level Zero recorder could not register a handler of the faults of accesses to "
          "shared memory, through which it learns that the driver moved the memory back to the "
          "host.");
    }
  });
}

} // namespace

UsmRange UsmRegionRange(const void* address,
                        const ze_copy_region_t* region,
                        uint32_t pitch,
                        uint32_t slicePitch) {
  if (address == nullptr || region == nullptr) {
    return {address, USM_UNKNOWN_SIZE};
  }
  const auto [offset, size] = CopyRegionHostBytes(*region, pitch, slicePitch);
  return {static_cast<const uint8_t*>(address) + offset, static_cast<size_t>(size)};
}

UsmRange UsmImageRange(const void* address,
                       ze_image_handle_t image,
                       const ze_image_region_t* region,
                       uint32_t rowPitch,
                       uint32_t slicePitch) {
  const size_t size = ImageService::Get().HostBytes(image, region, rowPitch, slicePitch);
  return {address, size == UNKNOWN_IMAGE_BYTES ? USM_UNKNOWN_SIZE : size};
}

namespace {

// Adds the memory of `range` to `reach`.
void AddRange(UsmMemoryService& service, Reach& reach, const UsmRange& range) {
  if (range.Address == nullptr) {
    return;
  }
  const uint64_t address = AddressOf(range.Address);
  if (range.Size == 0 || IsAddressInRange(address, false)) {
    reach.Addresses.push_back(address);
    return;
  }
  if (range.Size == USM_UNKNOWN_SIZE) {
    throw std::runtime_error(
        "The command uses host memory the application did not allocate through Level Zero, and "
        "the Level Zero recorder cannot tell how many bytes of it, so it cannot record what the "
        "host wrote to it.");
  }
  service.PlainUsed(address, range.Size);
  reach.Ranges.emplace_back(address, address + range.Size);
}

} // namespace

UsmUse UsmUseOf(std::initializer_list<UsmRange> reads,
                std::initializer_list<UsmRange> writes,
                std::span<const ze_kernel_handle_t> kernels) {
  auto& service = Service();
  UsmUse use;
  for (const UsmRange& range : reads) {
    AddRange(service, use.Reads, range);
  }
  for (const UsmRange& range : writes) {
    AddRange(service, use.Writes, range);
  }
  for (const ze_kernel_handle_t kernel : kernels) {
    // Before the wrapper fills in the command arguments. A kernel without a key has not
    // had any arguments or indirect access set through the recorder.
    const GITSKey key = HandleKeyService::Get().TryGetKey(typeid(ze_kernel_handle_t), kernel);
    use.Writes.Add(service.KernelReach(key));
    use.Writes.Resident = true;
  }
  return use;
}

UsmUse UsmUseOfBarrier() {
  UsmUse use;
  use.Barrier = true;
  return use;
}

UsmUse UsmUseOfGraph(ze_executable_graph_handle_t graph) {
  const GITSKey key =
      HandleKeyService::Get().TryGetKey(typeid(ze_executable_graph_handle_t), graph);
  const std::lock_guard lock(g_Mutex);
  return g_GraphMemory.Use(key);
}

UsmCaptured CaptureUsmBeforeAppend(std::optional<ze_command_queue_mode_t> submissionMode,
                                   const UsmUse& use,
                                   ze_event_handle_t signal) {
  return submissionMode ? Capture(use, signal) : UsmCaptured{};
}

void UsmAppended(ze_command_list_handle_t commandList,
                 const UsmUse& use,
                 UsmCaptured& captured,
                 ze_event_handle_t signal) {
  bool synchronous = false;
  {
    const std::lock_guard lock(g_Mutex);
    CommandListInfo& info = CommandListInfoLocked(commandList);
    if (!info.ImmediateMode) {
      if (use.Barrier) {
        if (signal) {
          BarrierSignaled(info, AddressOf(signal));
        }
        return;
      }
      info.Reads.Add(use.Reads);
      if (signal && !use.Writes.Empty()) {
        info.EventWrites[AddressOf(signal)].Add(use.Writes);
      } else {
        info.Writes.Add(use.Writes);
      }
      return;
    }
    synchronous = info.ImmediateMode == ZE_COMMAND_QUEUE_MODE_SYNCHRONOUS;
  }
  // This very append may have forked the capture. Do not add a marker to the graph.
  if (CapturingGraph(commandList)) {
    ze_graph_handle_t graph = nullptr;
    if (g_DispatchTable.zeCommandListGetGraphExt.load(std::memory_order_acquire)(
            commandList, &graph) != ZE_RESULT_SUCCESS ||
        graph == nullptr) {
      throw std::runtime_error("Level Zero: cannot identify the graph capturing a command "
                               "list. The recorder cannot track its host memory.");
    }
    const std::lock_guard lock(g_Mutex);
    g_GraphMemory.Append(graph, use);
    return;
  }
  if (!captured.Written(TimelineOf(commandList), true, synchronous)) {
    RefuseMarker("an append to an immediate command list");
  }
}

UsmCaptured CaptureUsmBeforeExecute(uint32_t count,
                                    const ze_command_list_handle_t* commandLists,
                                    ze_fence_handle_t fence) {
  if (!Service().HasAllocations() || commandLists == nullptr) {
    return {};
  }
  return Capture(ReachOfLists(count, commandLists), fence);
}

void UsmExecuted(ze_command_queue_handle_t queue, UsmCaptured& captured) {
  if (captured.Empty()) {
    return;
  }
  bool synchronous = false;
  {
    const std::lock_guard lock(g_Mutex);
    const auto it = g_Queues.find(queue);
    if (it == g_Queues.end()) {
      throw std::runtime_error(
          "zeCommandQueueExecuteCommandLists executes command lists that may write host or "
          "shared memory on a command queue whose creation the Level Zero recorder did not "
          "see, so it cannot add the marker by which it learns when they ended.");
    }
    synchronous = it->second.Mode == ZE_COMMAND_QUEUE_MODE_SYNCHRONOUS;
  }
  if (!captured.Written(TimelineOf(queue), false, synchronous)) {
    RefuseMarker("zeCommandQueueExecuteCommandLists");
  }
}

UsmUse UsmUseOfLists(uint32_t count, const ze_command_list_handle_t* commandLists) {
  if (!Service().HasAllocations() || commandLists == nullptr) {
    return {};
  }
  return ReachOfLists(count, commandLists);
}

UsmScope UsmScopeOf(ze_command_queue_handle_t queue) {
  const std::lock_guard lock(g_Mutex);
  const auto it = g_Queues.find(queue);
  return it == g_Queues.end() ? UsmScope{} : UsmScope{it->second.Id, AddressOf(it->second.Device)};
}

UsmScope UsmScopeOf(ze_command_list_handle_t commandList) {
  const std::lock_guard lock(g_Mutex);
  const auto it = g_CommandLists.find(commandList);
  return it == g_CommandLists.end() ? UsmScope{}
                                    : UsmScope{it->second.Id, AddressOf(it->second.Device)};
}

UsmWait UsmBeforeWait(UsmScope scope) {
  return Service().BeforeWait(scope);
}

UsmWait UsmBeforeWait(ze_device_handle_t device) {
  return Service().BeforeWait({0, AddressOf(device)});
}

void UsmWaited(UsmWait wait) {
  Service().Waited(0, wait);
}

void UsmWaited(const void* signal) {
  auto& service = Service();
  if (service.HasAllocations()) {
    service.Waited(AddressOf(signal));
  }
}

void UsmSignalReset(const void* signal) {
  Service().SignalReset(AddressOf(signal));
}

bool UsmCaptured::Written(Timeline timeline, bool supersedes, bool synchronous) {
  if (Empty()) {
    return true;
  }
  const bool success = Service().Written(m_Captured, timeline, supersedes, synchronous);
  m_Captured = {};
  return success;
}

void UsmAllocated(void* allocated,
                  size_t size,
                  bool shared,
                  ze_context_handle_t context,
                  ze_device_handle_t device) {
  if (shared) {
    CheckUsmSharedAccess(
        device, g_DispatchTable.zeDeviceGetMemoryAccessProperties.load(std::memory_order_acquire));
    WatchUsmAccesses();
  }
  KeepRange(allocated, size, context, device);
  Service().Allocated(AddressOf(allocated), size, shared);
}

void UsmPlaced(const void* allocated, size_t size) {
  KeepRange(allocated, size);
  Service().Placed(AddressOf(allocated), size);
}

void UsmIpcOpened(ze_context_handle_t context, const void* opened) {
  ze_memory_allocation_properties_t properties{ZE_STRUCTURE_TYPE_MEMORY_ALLOCATION_PROPERTIES};
  void* base = nullptr;
  size_t size = 0;
  if (g_DispatchTable.zeMemGetAllocProperties.load(std::memory_order_acquire)(
          context, opened, &properties, nullptr) != ZE_RESULT_SUCCESS ||
      g_DispatchTable.zeMemGetAddressRange.load(std::memory_order_acquire)(
          context, opened, &base, &size) != ZE_RESULT_SUCCESS ||
      base == nullptr) {
    throw std::runtime_error("Could not get the type and size of memory the application opened "
                             "through a Level Zero IPC handle.");
  }
  if (properties.type != ZE_MEMORY_TYPE_DEVICE) {
    throw std::runtime_error("Level Zero: the application opens host or shared memory through "
                             "an IPC handle, which GITS does not capture yet.");
  }
  UsmPlaced(opened, size - (AddressOf(opened) - AddressOf(base)));
}

namespace {

// The `size` bytes at `pointer`, which `module` holds until it is destroyed, once.
void PlacedInModule(GITSKey module, const void* pointer, size_t size) {
  {
    const std::lock_guard lock(g_GlobalsMutex);
    auto& globals = g_Globals[module];
    if (globals.contains(pointer)) {
      return;
    }
    globals.emplace(pointer, KeepRange(pointer, size));
  }
  Service().Placed(AddressOf(pointer), size);
}

} // namespace

void UsmGlobalPlaced(ze_module_handle_t module, GITSKey key, const char* name) {
  size_t size = 0;
  void* pointer = nullptr;
  const ze_result_t result = g_DispatchTable.zeModuleGetGlobalPointer.load(
      std::memory_order_acquire)(module, name, &size, &pointer);
  if (result != ZE_RESULT_SUCCESS || pointer == nullptr) {
    throw std::runtime_error(std::string("Could not get the address and size of the global "
                                         "variable ") +
                             name + " of a Level Zero module.");
  }
  PlacedInModule(key, pointer, size);
}

void UsmFunctionPlaced(GITSKey module, const void* function) {
  if (function != nullptr) {
    PlacedInModule(module, function, 0);
  }
}

void UsmModuleDestroyed(GITSKey module) {
  std::unordered_map<const void*, uint64_t> globals;
  {
    const std::lock_guard lock(g_GlobalsMutex);
    const auto it = g_Globals.find(module);
    if (it == g_Globals.end()) {
      return;
    }
    globals = std::move(it->second);
    g_Globals.erase(it);
  }
  for (const auto& [global, id] : globals) {
    ForgetRange(global, id);
  }
}

UsmAllocation UsmAllocationAt(const void* address) {
  const uint64_t start = AddressOf(address);
  return UsmAllocation(start, Service().Freeing(start), RangeAt(address));
}

void UsmFreed(const void* address, UsmAllocation& allocation) {
  ForgetRange(address, allocation.m_Range);
  Service().Freed(AddressOf(address), std::exchange(allocation.m_Id, 0));
}

void UsmKernelArgSet(GITSKey kernel, uint32_t index, size_t size, const void* value) {
  auto& service = Service();
  if (size == sizeof(uint64_t) && value != nullptr) {
    uint64_t address{};
    std::memcpy(&address, value, sizeof(address));
    service.SetKernelArg(kernel, index, address);
  } else {
    service.ClearKernelArg(kernel, index);
  }
}

void UsmKernelIndirectAccess(GITSKey kernel, ze_kernel_indirect_access_flags_t flags) {
  Service().SetIndirectAccess(kernel, (flags & ZE_KERNEL_INDIRECT_ACCESS_FLAG_HOST) != 0,
                              (flags & ZE_KERNEL_INDIRECT_ACCESS_FLAG_SHARED) != 0);
}

void UsmKernelDestroyed(GITSKey kernel) {
  Service().RemoveKernel(kernel);
}

void UsmMadeResident(const void* address, size_t size) {
  Service().MadeResident(AddressOf(address), size);
}

void UsmEvicted(const void* address, size_t size) {
  Service().Evicted(AddressOf(address), size);
}

void UsmImageCreated(ze_image_handle_t image, const ze_image_desc_t* desc, GITSKey key) {
  if (desc != nullptr) {
    ImageService::Get().Created(image, *desc, key);
  }
}

void UsmImageDestroyed(ze_image_handle_t image, GITSKey key) {
  ImageService::Get().Destroyed(image, key);
}

void CheckUsmPhysicalMemory(const ze_physical_mem_desc_t* desc) {
  if (desc != nullptr && (desc->flags & ZE_PHYSICAL_MEM_FLAG_ALLOCATE_ON_HOST) != 0) {
    throw std::runtime_error("Level Zero: the application creates physical host memory, which "
                             "GITS does not capture yet. The CPU writes to it through the virtual "
                             "memory it is mapped to would be missing from the stream.");
  }
}

void CheckUsmDevice(ze_device_handle_t device) {
  static std::mutex mutex;
  static std::unordered_set<ze_device_handle_t> checked;
  {
    const std::lock_guard lock(mutex);
    if (device == nullptr || checked.contains(device)) {
      return;
    }
  }
  ze_device_memory_access_properties_t properties{
      ZE_STRUCTURE_TYPE_DEVICE_MEMORY_ACCESS_PROPERTIES};
  const ze_result_t result = g_DispatchTable.zeDeviceGetMemoryAccessProperties.load(
      std::memory_order_acquire)(device, &properties);
  if (result != ZE_RESULT_SUCCESS) {
    throw std::runtime_error("The Level Zero driver did not tell the recorder whether kernels of "
                             "the device may access host memory the application did not allocate "
                             "through Level Zero.");
  }
  if (properties.sharedSystemAllocCapabilities != 0) {
    throw std::runtime_error(
        "Kernels of the device may access host memory the application did not allocate through "
        "Level Zero, such as that of malloc (sharedSystemAllocCapabilities), which the Level Zero "
        "recorder cannot follow. Record the stream on a device without that capability.");
  }
  const std::lock_guard lock(mutex);
  checked.insert(device);
}

void UsmCommandListCreated(ze_command_list_handle_t commandList,
                           ze_context_handle_t context,
                           ze_device_handle_t device,
                           std::optional<ze_command_queue_mode_t> mode) {
  const std::lock_guard lock(g_Mutex);
  CommandListInfo info;
  info.Id = ++g_LastQueueOrListId;
  info.Context = context;
  info.Device = device;
  info.ImmediateMode = mode;
  g_CommandLists[commandList] = std::move(info);
}

void UsmCommandListCloned(ze_command_list_handle_t commandList, ze_command_list_handle_t clone) {
  const std::lock_guard lock(g_Mutex);
  CommandListInfo info = CommandListInfoLocked(commandList);
  info.Id = ++g_LastQueueOrListId;
  g_CommandLists[clone] = std::move(info);
}

void UsmCommandListReset(ze_command_list_handle_t commandList) {
  const std::lock_guard lock(g_Mutex);
  CommandListInfo& info = CommandListInfoLocked(commandList);
  info.Reads = {};
  info.Writes = {};
  info.EventWrites.clear();
  info.EventCovers.clear();
}

void UsmCommandListMutated(ze_command_list_handle_t commandList) {
  const std::lock_guard lock(g_Mutex);
  CommandListInfo& info = CommandListInfoLocked(commandList);
  info.Writes.IndirectHost = true;
  info.Writes.IndirectShared = true;
}

void UsmGraphCaptureStarted() {
  ++g_GraphCaptures;
}

void UsmGraphCaptureEnded(ze_graph_handle_t graph, GITSKey key) {
  // An end without its begin leaves the count at zero instead of wrapping it around.
  size_t captures = g_GraphCaptures;
  while (captures != 0 && !g_GraphCaptures.compare_exchange_weak(captures, captures - 1)) {
  }
  const std::lock_guard lock(g_Mutex);
  g_GraphMemory.End(graph, key);
}

void UsmGraphInstantiated(GITSKey graph, GITSKey executable) {
  const std::lock_guard lock(g_Mutex);
  g_GraphMemory.Instantiate(graph, executable);
}

void UsmGraphDestroyed(GITSKey key) {
  const std::lock_guard lock(g_Mutex);
  g_GraphMemory.Destroy(key);
}

uint64_t UsmCommandListId(ze_command_list_handle_t commandList) {
  const std::lock_guard lock(g_Mutex);
  const auto it = g_CommandLists.find(commandList);
  return it == g_CommandLists.end() ? 0 : it->second.Id;
}

void UsmCommandListDestroyed(ze_command_list_handle_t commandList, uint64_t id) {
  const std::lock_guard lock(g_Mutex);
  const auto it = g_CommandLists.find(commandList);
  if (it != g_CommandLists.end() && it->second.Id == id) {
    g_CommandLists.erase(it);
  }
}

void UsmQueueCreated(ze_command_queue_handle_t queue,
                     ze_context_handle_t context,
                     ze_device_handle_t device,
                     uint32_t ordinal,
                     ze_command_queue_mode_t mode) {
  const std::lock_guard lock(g_Mutex);
  QueueInfo& info = g_Queues[queue];
  DestroyMarkersLocked(info.Markers);
  info.Id = ++g_LastQueueOrListId;
  info.Context = context;
  info.Device = device;
  info.Ordinal = ordinal;
  info.Mode = mode;
}

uint64_t UsmBeforeQueueDestroy(ze_command_queue_handle_t queue) {
  const std::lock_guard lock(g_Mutex);
  const auto it = g_Queues.find(queue);
  if (it == g_Queues.end()) {
    return 0;
  }
  DestroyMarkersLocked(it->second.Markers);
  return it->second.Id;
}

void UsmQueueDestroyed(ze_command_queue_handle_t queue, uint64_t id) {
  const std::lock_guard lock(g_Mutex);
  const auto it = g_Queues.find(queue);
  if (it != g_Queues.end() && it->second.Id == id) {
    g_Queues.erase(it);
  }
}

std::optional<ze_command_queue_mode_t> UsmSubmissionMode(ze_command_queue_handle_t queue) {
  const std::lock_guard lock(g_Mutex);
  const auto it = g_Queues.find(queue);
  if (it == g_Queues.end()) {
    return std::nullopt;
  }
  return it->second.Mode;
}

std::optional<ze_command_queue_mode_t> UsmSubmissionMode(ze_command_list_handle_t commandList) {
  std::optional<ze_command_queue_mode_t> mode;
  {
    const std::lock_guard lock(g_Mutex);
    mode = CommandListInfoLocked(commandList).ImmediateMode;
  }
  return mode && CapturingGraph(commandList) ? std::nullopt : mode;
}

uint64_t UsmBeforeContextDestroy(ze_context_handle_t context) {
  DestroyDeviceReaders(context);
  const std::lock_guard lock(g_Mutex);
  for (auto& [queue, info] : g_Queues) {
    if (info.Context == context) {
      DestroyMarkersLocked(info.Markers);
    }
  }
  const auto it = g_Contexts.find(context);
  if (it != g_Contexts.end()) {
    DestroyMarkersLocked(it->second.Markers);
    for (const ze_event_pool_handle_t pool : it->second.Pools) {
      g_DispatchTable.zeEventPoolDestroy.load(std::memory_order_acquire)(pool);
    }
    g_Contexts.erase(it);
  }
  return g_LastQueueOrListId;
}

void UsmContextDestroyed(ze_context_handle_t context, uint64_t lastId) {
  const std::lock_guard lock(g_Mutex);
  const auto destroyed = [context, lastId](const auto& entry) {
    return entry.second.Context == context && entry.second.Id <= lastId;
  };
  std::erase_if(g_Queues, destroyed);
  std::erase_if(g_CommandLists, destroyed);
}

} // namespace gits::levelzero

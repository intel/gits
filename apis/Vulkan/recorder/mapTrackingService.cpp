// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "mapTrackingService.h"
#include "captureManager.h"
#include "commandSerializersCustom.h"
#include "helper.h"
#include "vulkanHelpers.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#ifdef GITS_PLATFORM_LINUX
#include <atomic>
#include <cerrno>
#include <csignal>
#include <pthread.h>
#include <sys/mman.h>

namespace {
struct sigaction g_PreviousSigsegv = {};
bool g_PreviousSigsegvValid = false;
// Cleared on teardown, after which every fault goes to the previous handler.
std::atomic<gits::vulkan::MapTrackingService*> g_MapTrackingService{nullptr};

void SigsegvHandler(int sig, siginfo_t* si, void* context);

bool IsWriteFault(void* context) {
#if defined(__x86_64__)
  // Bit 1 of the x86_64 page fault error code is set for write accesses.
  const auto* ucontext = static_cast<const ucontext_t*>(context);
  return (ucontext->uc_mcontext.gregs[REG_ERR] & 0x2) != 0;
#else
  return true;
#endif
}

void FallBackToDefaultAction(int sig, siginfo_t* si) {
  struct sigaction dfl = {};
  dfl.sa_handler = SIG_DFL;
  sigemptyset(&dfl.sa_mask);
  sigaction(SIGSEGV, &dfl, nullptr);
  // A kernel-generated fault re-triggers when the faulting instruction is re-executed after
  // return, so the default action reports the original context. A sent signal must be re-raised.
  if (si->si_code <= 0) {
    raise(sig);
  }
}

void ForwardToPreviousHandler(int sig, siginfo_t* si, void* context) {
  const struct sigaction& previous = g_PreviousSigsegv;
  if ((previous.sa_flags & SA_SIGINFO) != 0) {
    if (previous.sa_sigaction != nullptr && previous.sa_sigaction != SigsegvHandler) {
      sigset_t oldMask;
      pthread_sigmask(SIG_BLOCK, &previous.sa_mask, &oldMask);
      previous.sa_sigaction(sig, si, context);
      pthread_sigmask(SIG_SETMASK, &oldMask, nullptr);
      return;
    }
  } else if (previous.sa_handler == SIG_IGN) {
    // Only a sent signal can be ignored; ignoring a kernel-generated fault would re-execute the
    // faulting instruction forever.
    if (si->si_code <= 0) {
      return;
    }
  } else if (previous.sa_handler != SIG_DFL) {
    sigset_t oldMask;
    pthread_sigmask(SIG_BLOCK, &previous.sa_mask, &oldMask);
    previous.sa_handler(sig);
    pthread_sigmask(SIG_SETMASK, &oldMask, nullptr);
    return;
  }

  LOG_ERROR << "MapTrackingService signal handler caught unhandled signal:"
            << " code: " << si->si_code << " errno: " << si->si_errno
            << " at address: " << si->si_addr;
  FallBackToDefaultAction(sig, si);
}

void SigsegvHandler(int sig, siginfo_t* si, void* context) {
  const int savedErrno = errno;
  // Shadowed map pages are PROT_NONE or PROT_READ, so tracked accesses always fault with
  // SEGV_ACCERR. Anything else (including SIGSEGV sent by kill) belongs to the previous handler.
  gits::vulkan::MapTrackingService* service = g_MapTrackingService.load(std::memory_order_acquire);
  if (si->si_code != SEGV_ACCERR || service == nullptr ||
      !service->HandleAddress(si->si_addr, IsWriteFault(context))) {
    ForwardToPreviousHandler(sig, si, context);
  }
  errno = savedErrno;
}

void InstallSigsegvHandler() {
  struct sigaction sa = {};
  // SA_ONSTACK keeps stack overflow detection working for runtimes relying on sigaltstack.
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sa.sa_sigaction = SigsegvHandler;
  sigemptyset(&sa.sa_mask);
  // Keep the first non-GITS handler; only capture it on the initial install.
  struct sigaction previous = {};
  int ret = sigaction(SIGSEGV, &sa, g_PreviousSigsegvValid ? nullptr : &previous);
  GITS_ASSERT(ret != -1, "Sigaction setup for SIGSEGV failed.");
  if (!g_PreviousSigsegvValid) {
    g_PreviousSigsegv = previous;
    g_PreviousSigsegvValid = true;
  }
}

bool IsSigsegvHandlerInstalled() {
  struct sigaction current = {};
  int ret = sigaction(SIGSEGV, nullptr, &current);
  GITS_ASSERT(ret != -1, "Sigaction query for SIGSEGV failed.");
  return (current.sa_flags & SA_SIGINFO) != 0 && current.sa_sigaction == SigsegvHandler;
}

void RestoreSigsegvHandler() {
  // A handler installed after GITS may chain to it, so only the GITS handler itself is replaced.
  if (!IsSigsegvHandlerInstalled()) {
    return;
  }
  int ret = sigaction(SIGSEGV, &g_PreviousSigsegv, nullptr);
  GITS_ASSERT(ret != -1, "Sigaction restore for SIGSEGV failed.");
  g_PreviousSigsegvValid = false;
}

template <typename State, typename Matches, typename OnRun>
void ForEachPageRun(
    const std::vector<State>& pageStates, size_t begin, size_t end, Matches matches, OnRun onRun) {
  size_t first = begin;
  while (first < end) {
    if (!matches(pageStates[first])) {
      ++first;
      continue;
    }
    size_t last = first + 1;
    while (last < end && matches(pageStates[last])) {
      ++last;
    }
    onRun(first, last - first);
    first = last;
  }
}
} // namespace

#else
#include <atomic>

namespace {
// Cleared on teardown, after which every access violation goes to the next handler.
std::atomic<gits::vulkan::MapTrackingService*> g_MapTrackingService{nullptr};
PVOID g_ExceptionHandler = nullptr;
// Set while GuardedMemcpy runs under m_Mutex, so its faults reach its own __except.
thread_local bool g_InGuardedMemcpy = false;

LONG CALLBACK MapTrackingExceptionHandler(EXCEPTION_POINTERS* exceptionInfo) {
  const EXCEPTION_RECORD& record = *exceptionInfo->ExceptionRecord;
  // Stale shadow pages are PAGE_NOACCESS, so tracked accesses always raise an access violation.
  gits::vulkan::MapTrackingService* service = g_MapTrackingService.load(std::memory_order_acquire);
  if (record.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record.NumberParameters < 2 ||
      g_InGuardedMemcpy || service == nullptr) {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  void* address = reinterpret_cast<void*>(record.ExceptionInformation[1]);
  return service->HandleAddress(address) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}

// Replaces the value at `shadow` with `desired` unless it no longer equals `expected`, which
// means the application wrote it. Returns whether a replacement was attempted.
template <typename T>
bool ReplaceUnwritten(char* shadow, const char* expected, const char* desired) {
  T expectedValue{};
  T desiredValue{};
  std::memcpy(&expectedValue, expected, sizeof(T));
  std::memcpy(&desiredValue, desired, sizeof(T));
  if (expectedValue == desiredValue) {
    return false;
  }
  std::atomic_ref<T>(*reinterpret_cast<T*>(shadow))
      .compare_exchange_strong(expectedValue, desiredValue);
  return true;
}

// Applies ReplaceUnwritten to every value of [first, last), with `expected` and `desired` holding
// the values of the range.
bool ReplaceUnwrittenRange(char* first, char* last, const char* expected, const char* desired) {
  auto replace = [&](auto value, char* address) {
    const size_t index = address - first;
    return ReplaceUnwritten<decltype(value)>(address, expected + index, desired + index);
  };
  bool replaced = false;
  char* address = first;
  for (; address < last && reinterpret_cast<uintptr_t>(address) % sizeof(uint64_t) != 0;
       ++address) {
    replaced |= replace(uint8_t{}, address);
  }
  for (; address + sizeof(uint64_t) <= last; address += sizeof(uint64_t)) {
    replaced |= replace(uint64_t{}, address);
  }
  for (; address < last; ++address) {
    replaced |= replace(uint8_t{}, address);
  }
  return replaced;
}

// Whether [address, address + size) is committed memory that can be read.
bool IsReadable(const void* address, size_t size) {
  MEMORY_BASIC_INFORMATION region{};
  if (VirtualQuery(address, &region, sizeof(region)) == 0 || region.State != MEM_COMMIT ||
      (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
    return false;
  }
  return static_cast<const char*>(region.BaseAddress) + region.RegionSize >=
         static_cast<const char*>(address) + size;
}

// Commits the reserved pages of the VirtualAlloc allocation at `allocationBase`.
void CommitReservedPages(void* allocationBase) {
  MEMORY_BASIC_INFORMATION region{};
  const char* address = static_cast<const char*>(allocationBase);
  while (VirtualQuery(address, &region, sizeof(region)) != 0 &&
         region.AllocationBase == allocationBase) {
    if (region.State == MEM_RESERVE) {
      void* committed =
          VirtualAlloc(region.BaseAddress, region.RegionSize, MEM_COMMIT, PAGE_READWRITE);
      GITS_ASSERT(committed != nullptr);
    }
    address = static_cast<const char*>(region.BaseAddress) + region.RegionSize;
  }
}

// Isolated from StoreData because a function containing a __try block cannot also contain C++
// objects that require unwinding (StoreData holds a std::lock_guard). Returns false instead of
// crashing when the driver's mapped pointer is not actually readable yet - observed on
// externally owned memory, where vkMapMemory can return a pointer whose backing isn't resident the
// instant the call returns.
bool GuardedMemcpy(void* dst, const void* src, size_t size) {
  g_InGuardedMemcpy = true;
  __try {
    memcpy(dst, src, size);
    g_InGuardedMemcpy = false;
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    g_InGuardedMemcpy = false;
    return false;
  }
}
} // namespace

#endif

namespace gits {
namespace vulkan {

MapTrackingService::MapTrackingService(CaptureManager& manager, stream::OrderingRecorder& recorder)
    : m_Manager(manager), m_Recorder(recorder) {
#ifdef GITS_PLATFORM_WINDOWS
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  m_PageSize = si.dwPageSize;
  m_AllocationGranularity = si.dwAllocationGranularity;
  m_PageSnapshot.resize(m_PageSize);
  m_PageDeviceData.resize(m_PageSize);
  g_ExceptionHandler = AddVectoredExceptionHandler(1, MapTrackingExceptionHandler);
  GITS_ASSERT(g_ExceptionHandler != nullptr, "Adding the mapped memory exception handler failed.");
  g_MapTrackingService.store(this, std::memory_order_release);
#else
  m_PageSize = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
  InstallSigsegvHandler();
  g_MapTrackingService.store(this, std::memory_order_release);
#endif
}

MapTrackingService::~MapTrackingService() {
#ifdef GITS_PLATFORM_LINUX
  g_MapTrackingService.store(nullptr, std::memory_order_release);
  std::lock_guard<std::mutex> lock(m_Mutex);
  // The app may keep using its mapped pointers after recording ends, so tracked mappings are made
  // accessible again and shadows are not released.
  for (auto& [address, allocationInfo] : m_TrackedMappings) {
    const size_t size = allocationInfo->Tracking == MemoryTracking::InPlace
                            ? DriverPageCount(*allocationInfo) * m_PageSize
                            : static_cast<size_t>(allocationInfo->MapSize);
    int ret = mprotect(reinterpret_cast<void*>(address), size, PROT_READ | PROT_WRITE);
    GITS_ASSERT(ret != -1);
  }
  m_TrackedMappings.clear();
  RestoreSigsegvHandler();
#else
  std::lock_guard<std::mutex> lock(m_Mutex);
  // The app may keep using its mapped pointers after recording ends, so stale shadow pages are
  // made accessible instead of being released, before the handler stops refreshing them, and the
  // pages past the end of mapped memory are committed.
  for (auto& entry : m_ExternalAllocations) {
    CommitReservedPages(entry.second->ExternalMemory);
  }
  m_ExternalAllocations.clear();
  for (auto& entry : m_TrackedMappings) {
    AllocationInfo* allocationInfo = entry.second;
    CommitReservedPages(allocationInfo->ShadowAllocation);
    char* pageBase = ShadowPageBase(*allocationInfo);
    for (size_t page = 0; page < allocationInfo->PageStates.size(); ++page) {
      if (allocationInfo->PageStates[page] == PageState::Protected) {
        DWORD oldProtect{};
        BOOL ret =
            VirtualProtect(pageBase + page * m_PageSize, m_PageSize, PAGE_READWRITE, &oldProtect);
        GITS_ASSERT(ret != 0);
        allocationInfo->PageStates[page] = PageState::Read;
      }
    }
  }
  m_TrackedMappings.clear();
  g_MapTrackingService.store(nullptr, std::memory_order_release);
  RemoveVectoredExceptionHandler(g_ExceptionHandler);
  g_ExceptionHandler = nullptr;
#endif
}

void MapTrackingService::StoreInstanceApiVersion(GITSKey instanceKey, uint32_t apiVersion) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  m_InstanceApiVersions[instanceKey] = apiVersion;
}

void MapTrackingService::StorePhysicalDeviceInstance(GITSKey physicalDeviceKey,
                                                     GITSKey instanceKey) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  m_PhysicalDeviceToInstance[physicalDeviceKey] = instanceKey;
}

std::optional<VkDeviceSize> MapTrackingService::QueryHostPointerImport(
    HandleArgument<VkPhysicalDevice>& physicalDevice,
    const std::vector<const char*>& enabledExtensions) {
  auto isEnabled = [&enabledExtensions](const char* name) {
    return std::any_of(enabledExtensions.begin(), enabledExtensions.end(),
                       [name](const char* extension) { return std::strcmp(extension, name) == 0; });
  };

  uint32_t instanceApiVersion = VK_API_VERSION_1_0;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    auto instanceIt = m_PhysicalDeviceToInstance.find(physicalDevice.Key);
    if (instanceIt != m_PhysicalDeviceToInstance.end()) {
      auto versionIt = m_InstanceApiVersions.find(instanceIt->second);
      if (versionIt != m_InstanceApiVersions.end()) {
        instanceApiVersion = versionIt->second;
      }
    }
  }

  const auto& dt = m_Manager.GetInstanceDispatchTable(physicalDevice.Value);
  VkPhysicalDeviceProperties deviceProperties{};
  dt.vkGetPhysicalDeviceProperties(physicalDevice.Value, &deviceProperties);
  const uint32_t deviceApiVersion = std::min(instanceApiVersion, deviceProperties.apiVersion);
  // VK_EXT_external_memory_host depends on VK_KHR_external_memory, which is core in 1.1.
  if (deviceApiVersion < VK_API_VERSION_1_1 && !isEnabled(VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME)) {
    return std::nullopt;
  }

  uint32_t extensionCount = 0;
  if (dt.vkEnumerateDeviceExtensionProperties(physicalDevice.Value, nullptr, &extensionCount,
                                              nullptr) != VK_SUCCESS) {
    return std::nullopt;
  }
  std::vector<VkExtensionProperties> extensions(extensionCount);
  if (dt.vkEnumerateDeviceExtensionProperties(physicalDevice.Value, nullptr, &extensionCount,
                                              extensions.data()) != VK_SUCCESS) {
    return std::nullopt;
  }
  if (std::none_of(extensions.begin(), extensions.end(), [](const VkExtensionProperties& ext) {
        return std::strcmp(ext.extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME) == 0;
      })) {
    return std::nullopt;
  }

  auto vkGetPhysicalDeviceProperties2Unified = dt.vkGetPhysicalDeviceProperties2
                                                   ? dt.vkGetPhysicalDeviceProperties2
                                                   : dt.vkGetPhysicalDeviceProperties2KHR;
  if (!vkGetPhysicalDeviceProperties2Unified) {
    return std::nullopt;
  }
  VkPhysicalDeviceExternalMemoryHostPropertiesEXT hostProperties{};
  hostProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT;
  VkPhysicalDeviceProperties2 properties{};
  properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
  properties.pNext = &hostProperties;
  vkGetPhysicalDeviceProperties2Unified(physicalDevice.Value, &properties);
  if (hostProperties.minImportedHostPointerAlignment == 0) {
    return std::nullopt;
  }
  return hostProperties.minImportedHostPointerAlignment;
}

void MapTrackingService::StoreHostPointerImport(GITSKey deviceKey, VkDeviceSize alignment) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  m_HostPointerImportAlignments[deviceKey] = alignment;
}

void MapTrackingService::StoreDevice(GITSKey deviceKey,
                                     HandleArgument<VkPhysicalDevice>& physicalDevice,
                                     uint32_t deviceGroupSize) {
  VkPhysicalDeviceProperties properties{};
  m_Manager.GetInstanceDispatchTable(physicalDevice.Value)
      .vkGetPhysicalDeviceProperties(physicalDevice.Value, &properties);
  const bool isIntegrated = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
  std::lock_guard<std::mutex> lock(m_Mutex);
  m_Devices[deviceKey] = DeviceInfo{physicalDevice.Key, deviceGroupSize, isIntegrated};
}

void MapTrackingService::StorePhysicalDeviceMemoryProperties(
    GITSKey physicalDeviceKey, const VkPhysicalDeviceMemoryProperties& memoryProperties) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  m_PhysicalDeviceMemoryProperties[physicalDeviceKey] = memoryProperties;
}

bool MapTrackingService::IsMemoryMappable(GITSKey deviceKey, uint32_t memoryTypeIndex) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  auto deviceIt = m_Devices.find(deviceKey);
  GITS_ASSERT(deviceIt != m_Devices.end());
  GITSKey physicalDeviceKey = deviceIt->second.PhysicalDeviceKey;
  auto it = m_PhysicalDeviceMemoryProperties.find(physicalDeviceKey);
  GITS_ASSERT(it != m_PhysicalDeviceMemoryProperties.end());
  VkPhysicalDeviceMemoryProperties& memoryProperties = it->second;
  return (memoryProperties.memoryTypes[memoryTypeIndex].propertyFlags &
          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
}

// Caller holds m_Mutex.
VkMemoryPropertyFlags MapTrackingService::MemoryTypePropertyFlags(GITSKey deviceKey,
                                                                  uint32_t memoryTypeIndex) const {
  auto deviceIt = m_Devices.find(deviceKey);
  if (deviceIt == m_Devices.end()) {
    return 0;
  }
  auto it = m_PhysicalDeviceMemoryProperties.find(deviceIt->second.PhysicalDeviceKey);
  if (it == m_PhysicalDeviceMemoryProperties.end()) {
    return 0;
  }
  return it->second.memoryTypes[memoryTypeIndex].propertyFlags;
}

void* MapTrackingService::EnableExternalMemory(
    GITSKey deviceKey,
    VkDevice device,
    VkMemoryAllocateInfo* allocationInfo,
    std::optional<VkImportMemoryHostPointerInfoEXT>& hostPointerInfo) {
#ifdef GITS_PLATFORM_WINDOWS
  VkDeviceSize alignment{};
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    auto it = m_HostPointerImportAlignments.find(deviceKey);
    if (it == m_HostPointerImportAlignments.end()) {
      return nullptr;
    }
    alignment = it->second;
  }
  // Memory can have only one external source, and exported memory must stay driver-owned so other
  // APIs and processes can import it.
  if (IsMemoryImport(allocationInfo->pNext) || IsMemoryExport(allocationInfo->pNext)) {
    return nullptr;
  }
  // Host pointer imports can't be dedicated allocations.
  auto* dedicatedInfo = static_cast<const VkMemoryDedicatedAllocateInfo*>(
      getPNextStructure(allocationInfo->pNext, VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO));
  if (dedicatedInfo &&
      (dedicatedInfo->image != VK_NULL_HANDLE || dedicatedInfo->buffer != VK_NULL_HANDLE)) {
    return nullptr;
  }

  // The imported size must be a multiple of the import alignment, so the allocation is made larger,
  // as drivers do. The rest of the allocation granule stays reserved for CommitPastEnd.
  const SIZE_T importSize =
      static_cast<SIZE_T>((allocationInfo->allocationSize + alignment - 1) / alignment * alignment);
  const SIZE_T reservedSize = (importSize + m_AllocationGranularity - 1) / m_AllocationGranularity *
                              m_AllocationGranularity;
  void* hostPtr =
      VirtualAlloc(nullptr, reservedSize, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE);
  GITS_ASSERT(hostPtr != nullptr);
  void* committed = VirtualAlloc(hostPtr, importSize, MEM_COMMIT, PAGE_READWRITE);
  GITS_ASSERT(committed != nullptr);
  VkMemoryHostPointerPropertiesEXT hostPointerProperties{};
  hostPointerProperties.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT;
  const auto& dt = m_Manager.GetDeviceDispatchTable(device);
  if (dt.vkGetMemoryHostPointerPropertiesEXT(device,
                                             VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                             hostPtr, &hostPointerProperties) != VK_SUCCESS ||
      (hostPointerProperties.memoryTypeBits & (1u << allocationInfo->memoryTypeIndex)) == 0) {
    VirtualFree(hostPtr, 0, MEM_RELEASE);
    return nullptr;
  }
  hostPointerInfo = VkImportMemoryHostPointerInfoEXT{};
  hostPointerInfo->sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT;
  hostPointerInfo->pNext = allocationInfo->pNext;
  hostPointerInfo->handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
  hostPointerInfo->pHostPointer = hostPtr;
  allocationInfo->pNext = &hostPointerInfo.value();
  allocationInfo->allocationSize = importSize;
  return hostPtr;
#else
  return nullptr;
#endif
}

// Undo the EnableExternalMemory injection once the driver call is done. The import must never reach
// the stream - pHostPointer is a capture-process address, and a replay that honours the struct gets
// a NULL import instead of the allocation the app asked for.
void MapTrackingService::UnlinkExternalMemory(
    VkMemoryAllocateInfo* allocationInfo,
    std::optional<VkImportMemoryHostPointerInfoEXT>& hostPointerInfo,
    VkDeviceSize allocationSize) {
  if (!hostPointerInfo.has_value()) {
    return;
  }
  GITS_ASSERT(allocationInfo->pNext == &hostPointerInfo.value(),
              "pNext head changed after the write-watch import was injected.");
  allocationInfo->pNext = hostPointerInfo->pNext;
  allocationInfo->allocationSize = allocationSize;
  hostPointerInfo.reset();
}

void MapTrackingService::ReleaseExternalMemory(void* externalPtr) {
#ifdef GITS_PLATFORM_WINDOWS
  if (externalPtr) {
    VirtualFree(externalPtr, 0, MEM_RELEASE);
  }
#endif
}

void MapTrackingService::StoreAllocationInfo(GITSKey deviceKey,
                                             GITSKey deviceMemoryKey,
                                             VkDeviceMemory memory,
                                             const VkMemoryAllocateInfo& allocateInfo,
                                             void* externalPtr,
                                             MemoryTracking tracking) {
  std::lock_guard<std::mutex> lock(m_Mutex);
#ifdef GITS_PLATFORM_LINUX
  if (tracking == MemoryTracking::Default) {
    tracking = SelectTracking(deviceKey, allocateInfo.memoryTypeIndex, allocateInfo);
  }
#endif
  AllocationInfo allocationInfo{};
  allocationInfo.DeviceKey = deviceKey;
  allocationInfo.Memory = memory;
  allocationInfo.AllocationSize = allocateInfo.allocationSize;
  allocationInfo.MemoryTypeIndex = allocateInfo.memoryTypeIndex;
  allocationInfo.ExternalMemory = externalPtr;
  allocationInfo.Tracking = tracking;
  allocationInfo.IsExported = IsMemoryExport(allocateInfo.pNext);
  auto deviceIt = m_Devices.find(deviceKey);
  if (deviceIt != m_Devices.end()) {
    auto propertiesIt = m_PhysicalDeviceMemoryProperties.find(deviceIt->second.PhysicalDeviceKey);
    if (propertiesIt != m_PhysicalDeviceMemoryProperties.end()) {
      const VkMemoryPropertyFlags propertyFlags =
          propertiesIt->second.memoryTypes[allocateInfo.memoryTypeIndex].propertyFlags;
      allocationInfo.IsCoherent = isBitSet(propertyFlags, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      allocationInfo.IsCached = isBitSet(propertyFlags, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    }
  }
  m_Allocations[deviceMemoryKey] = std::move(allocationInfo);
#ifdef GITS_PLATFORM_WINDOWS
  if (externalPtr) {
    m_ExternalAllocations[reinterpret_cast<uintptr_t>(externalPtr)] =
        &m_Allocations[deviceMemoryKey];
  }
#endif
}

void MapTrackingService::ClearMemory(VkDevice device,
                                     GITSKey deviceMemoryKey,
                                     const VkMemoryAllocateInfo& allocateInfo) {
  VkDeviceMemory memory{};
  VkMemoryPropertyFlags propertyFlags{};
  [[maybe_unused]] MemoryTracking tracking{};
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    auto it = m_Allocations.find(deviceMemoryKey);
    GITS_ASSERT(it != m_Allocations.end());
    const AllocationInfo& allocationInfo = it->second;
    if (allocationInfo.ExternalMemory) {
      return;
    }
    const DeviceInfo& deviceInfo = m_Devices.at(allocationInfo.DeviceKey);
    const VkPhysicalDeviceMemoryProperties& memoryProperties =
        m_PhysicalDeviceMemoryProperties.at(deviceInfo.PhysicalDeviceKey);
    // The application cannot map memory with multiple instances either.
    if (HasMultipleInstances(allocateInfo, memoryProperties, deviceInfo.DeviceGroupSize)) {
      return;
    }
    memory = allocationInfo.Memory;
    propertyFlags = memoryProperties.memoryTypes[allocationInfo.MemoryTypeIndex].propertyFlags;
    tracking = allocationInfo.Tracking;
  }

  VkDeviceLevelDispatchTable& dispatchTable = m_Manager.GetDeviceDispatchTable(device);
  void* data{};
  const auto errorMessage = [&](const char* operation, VkResult result) {
    std::ostringstream message;
    message << "Cannot record memory (key " << deviceMemoryKey << ", "
            << allocateInfo.allocationSize << " bytes): " << operation
            << " the whole allocation to zero it failed with " << result
            << ". The player starts from zeroed memory, so pages the application reads before "
               "writing them would differ in the replay. Record on a system with more free host "
               "memory.";
    return message.str();
  };
  VkResult result = dispatchTable.vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &data);
  if (result != VK_SUCCESS) {
    GITS_ASSERT(false, errorMessage("mapping", result));
    return;
  }
  const VkDeviceSize size = allocateInfo.allocationSize;
#ifdef GITS_PLATFORM_WINDOWS
  if (tracking != MemoryTracking::Default) {
    // An externally owned heap commits only the pages of its resource, the tail stays reserved.
    for (const auto& range : AccessibleRanges(data, size, true)) {
      std::memset(static_cast<char*>(data) + range.Offset, 0, static_cast<size_t>(range.Size));
    }
  } else {
    std::memset(data, 0, static_cast<size_t>(size));
  }
#else
  std::memset(data, 0, static_cast<size_t>(size));
#endif
  if (!(propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, memory, 0,
                              VK_WHOLE_SIZE};
    result = dispatchTable.vkFlushMappedMemoryRanges(device, 1, &range);
  }
  dispatchTable.vkUnmapMemory(device, memory);
  if (result != VK_SUCCESS) {
    GITS_ASSERT(false, errorMessage("flushing", result));
  }
}

void MapTrackingService::RemoveAllocationInfo(GITSKey deviceMemoryKey) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  auto it = m_Allocations.find(deviceMemoryKey);
  if (it == m_Allocations.end()) {
    return;
  }
#ifdef GITS_PLATFORM_WINDOWS
  if (it->second.ExternalMemory) {
    m_ExternalAllocations.erase(reinterpret_cast<uintptr_t>(it->second.ExternalMemory));
    VirtualFree(it->second.ExternalMemory, 0, MEM_RELEASE);
  }
#endif
  // vkFreeMemory implicitly unmaps the memory. Writes since the last submit can never reach the
  // GPU, so the shadow is dropped without touching the already freed mapping.
  ReleaseShadowMemory(it->second);
  if (it->second.IsMapped && it->second.IsExported) {
    m_MappedExportedCount.fetch_sub(1, std::memory_order_release);
  }
  m_Allocations.erase(it);
}

void MapTrackingService::StoreData(GITSKey deviceMemoryKey,
                                   VkDeviceSize offset,
                                   VkDeviceSize size,
                                   void** ppData) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  auto it = m_Allocations.find(deviceMemoryKey);
  GITS_ASSERT(it != m_Allocations.end());
  auto& allocationInfo = it->second;
  if (allocationInfo.IsExported && !allocationInfo.IsMapped) {
    m_MappedExportedCount.fetch_add(1, std::memory_order_release);
  }
  allocationInfo.IsMapped = true;
  allocationInfo.MapOffset = offset;
  allocationInfo.MapSize = (size == VK_WHOLE_SIZE) ? allocationInfo.AllocationSize - offset : size;
  allocationInfo.MappedData = *ppData;
#ifdef GITS_PLATFORM_WINDOWS
  const SIZE_T mapSize = static_cast<SIZE_T>(allocationInfo.MapSize);
  if (allocationInfo.Tracking == MemoryTracking::ShadowWriteWatch) {
    // A shadow kept by the previous unmap is reused when the range matches, so the application gets
    // the same pointer back - as it would from the driver.
    if (allocationInfo.ShadowMemory != nullptr && allocationInfo.ShadowSize != mapSize) {
      VirtualFree(allocationInfo.ShadowMemory, 0, MEM_RELEASE);
      allocationInfo.ShadowMemory = nullptr;
      allocationInfo.ShadowSize = 0;
    }
    const bool shadowReused = allocationInfo.ShadowMemory != nullptr;
    if (!shadowReused) {
      allocationInfo.ShadowMemory = VirtualAlloc(
          nullptr, mapSize, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
      GITS_ASSERT(allocationInfo.ShadowMemory != nullptr,
                  "Allocating a " + std::to_string(allocationInfo.MapSize) +
                      " byte shadow for memory key=" + std::to_string(deviceMemoryKey) +
                      " failed. Record on a system with more memory.");
      allocationInfo.ShadowSize = mapSize;
    }
    // A reused shadow matches the driver's memory as of the last unmap flush. An external owner can
    // map a whole heap for every small write, and reading uncached device memory costs ~35 ms per
    // MiB. Only cached memory, where the GPU writes what the CPU reads back, is read again.
    const VkMemoryPropertyFlags propertyFlags =
        MemoryTypePropertyFlags(allocationInfo.DeviceKey, allocationInfo.MemoryTypeIndex);
    if (shadowReused && allocationInfo.ShadowOffset == allocationInfo.MapOffset &&
        !(propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) {
      ResetWriteWatch(allocationInfo.ShadowMemory, mapSize);
      *ppData = allocationInfo.ShadowMemory;
      return;
    }
    // The one slow read of the driver's mapping. It is write-combined, so reading it is an order of
    // magnitude slower than writing, and doing it per flush is what made FullRange unusable.
    // Needed once because a page is copied back whole, including bytes the application never wrote.
    // Uncommitted pages of the mapping stay zero in the shadow. A reused shadow still holds the
    // previous contents there, so its gaps are cleared explicitly.
    char* shadow = static_cast<char*>(allocationInfo.ShadowMemory);
    uint64_t committedSize = 0;
    uint64_t snapshotEnd = 0;
    bool snapshotted = true;
    for (const auto& range :
         AccessibleRanges(allocationInfo.MappedData, allocationInfo.MapSize, false)) {
      if (shadowReused && range.Offset > snapshotEnd) {
        std::memset(shadow + snapshotEnd, 0, static_cast<size_t>(range.Offset - snapshotEnd));
      }
      snapshotted =
          snapshotted &&
          GuardedMemcpy(shadow + range.Offset,
                        static_cast<const char*>(allocationInfo.MappedData) + range.Offset,
                        static_cast<size_t>(range.Size));
      committedSize += range.Size;
      snapshotEnd = range.Offset + range.Size;
    }
    if (shadowReused && snapshotEnd < mapSize) {
      std::memset(shadow + snapshotEnd, 0, static_cast<size_t>(mapSize - snapshotEnd));
    }
    if (!snapshotted) {
      std::ostringstream message;
      message << "Initial shadow snapshot faulted reading the driver's mapping key="
              << deviceMemoryKey << " memoryType=" << allocationInfo.MemoryTypeIndex
              << " ptr=" << allocationInfo.MappedData << " size=" << mapSize;
      GITS_ASSERT(snapshotted, message.str());
    }
    allocationInfo.ShadowOffset = allocationInfo.MapOffset;
    ResetWriteWatch(allocationInfo.ShadowMemory, mapSize);
    *ppData = allocationInfo.ShadowMemory;
    LOG_INFO << "Shadowing memory key=" << deviceMemoryKey
             << " memoryType=" << allocationInfo.MemoryTypeIndex << " propertyFlags=0x" << std::hex
             << propertyFlags << std::dec << " size=" << allocationInfo.MapSize
             << " committed=" << committedSize;
    return;
  }
  if (allocationInfo.Tracking == MemoryTracking::FullRange ||
      allocationInfo.Tracking == MemoryTracking::Off) {
    return;
  }
  if (allocationInfo.ExternalMemory) {
    ResetWriteWatch(allocationInfo.MappedData, mapSize);
    return;
  }
  // Write watch works only on GITS-allocated memory, so the app writes to a shadow that is copied
  // to the driver mapping on every update.
  // The rest of the allocation granule stays reserved for CommitPastEnd.
  const SIZE_T residue =
      static_cast<SIZE_T>(reinterpret_cast<uintptr_t>(*ppData) % m_AllocationGranularity);
  const SIZE_T reservedSize = (residue + mapSize + m_AllocationGranularity - 1) /
                              m_AllocationGranularity * m_AllocationGranularity;
  allocationInfo.ShadowAllocation =
      VirtualAlloc(nullptr, reservedSize, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE);
  GITS_ASSERT(allocationInfo.ShadowAllocation != nullptr);
  void* committed =
      VirtualAlloc(allocationInfo.ShadowAllocation, residue + mapSize, MEM_COMMIT, PAGE_READWRITE);
  GITS_ASSERT(committed != nullptr);
  allocationInfo.ShadowMemory = static_cast<char*>(allocationInfo.ShadowAllocation) + residue;
  std::memcpy(allocationInfo.ShadowMemory, *ppData, mapSize);
  ResetWriteWatch(allocationInfo.ShadowMemory, mapSize);
  allocationInfo.PageStates.assign((residue % m_PageSize + mapSize + m_PageSize - 1) / m_PageSize,
                                   PageState::Read);
  m_TrackedMappings[reinterpret_cast<uintptr_t>(allocationInfo.ShadowMemory)] = &allocationInfo;
  *ppData = allocationInfo.ShadowMemory;
#else
  if (!m_SigsegvHandlerReplacedLogged && !IsSigsegvHandlerInstalled()) {
    LOG_WARNING << "MapTrackingService SIGSEGV handler was replaced. Accessing mapped memory may "
                   "crash unless the new handler forwards to the previous one.";
    m_SigsegvHandlerReplacedLogged = true;
  }
  CheckPageSharing(deviceMemoryKey, allocationInfo);
  // A shadow goes stale, so reads fault too and refresh it. InPlace reads see the mapped memory.
  char* protectedBase = nullptr;
  size_t protectedSize = 0;
  int protection = PROT_READ;
  PageState pageState = PageState::Read;
  if (allocationInfo.Tracking == MemoryTracking::InPlace) {
    protectedBase = DriverPageBase(allocationInfo);
    protectedSize = DriverPageCount(allocationInfo) * m_PageSize;
  } else {
    protectedSize = static_cast<size_t>(allocationInfo.MapSize);
    allocationInfo.ShadowMemory =
        mmap(nullptr, protectedSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    GITS_ASSERT(allocationInfo.ShadowMemory != MAP_FAILED);
    std::memcpy(allocationInfo.ShadowMemory, *ppData, protectedSize);
    protectedBase = static_cast<char*>(allocationInfo.ShadowMemory);
    protection = PROT_NONE;
    pageState = PageState::Protected;
    *ppData = allocationInfo.ShadowMemory;
  }
  if (mprotect(protectedBase, protectedSize, protection) == -1) {
    const int error = errno;
    std::ostringstream message;
    message << "Protecting the mapping of memory key=" << deviceMemoryKey
            << " memoryType=" << allocationInfo.MemoryTypeIndex
            << " ptr=" << allocationInfo.MappedData << " size=" << allocationInfo.MapSize
            << " failed: " << std::strerror(error) << ".";
    GITS_ASSERT(false, message.str());
  }
  allocationInfo.PageStates.assign((protectedSize + m_PageSize - 1) / m_PageSize, pageState);
  allocationInfo.AccessedBegin = 0;
  allocationInfo.AccessedEnd = 0;
  m_TrackedMappings[reinterpret_cast<uintptr_t>(protectedBase)] = &allocationInfo;
#endif
}

void MapTrackingService::RemoveData(GITSKey deviceMemoryKey) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  auto it = m_Allocations.find(deviceMemoryKey);
  GITS_ASSERT(it != m_Allocations.end());
  if (it->second.IsMapped) {
    ScheduleMemoryUpdate(deviceMemoryKey);
    if (it->second.IsExported) {
      m_MappedExportedCount.fetch_sub(1, std::memory_order_release);
    }
  }
#ifdef GITS_PLATFORM_WINDOWS
  // A ShadowWriteWatch shadow is not freed here: a driver extension library can read the driver's
  // reply through the pointer returned by Map after Unmap, relying on it staying valid as long as
  // the resource lives. The shadow is reused on the next map or released in RemoveAllocationInfo.
  // Writes after the flush above are not carried into the driver's mapping, which is gone.
  if (it->second.Tracking == MemoryTracking::ShadowWriteWatch && it->second.ShadowMemory) {
    ResetWriteWatch(it->second.ShadowMemory, static_cast<SIZE_T>(it->second.ShadowSize));
  } else {
    ReleaseShadowMemory(it->second);
  }
#else
  ReleaseMapping(it->second);
#endif
  it->second.IsMapped = false;
  it->second.MapOffset = 0;
  it->second.MapSize = 0;
  it->second.MappedData = nullptr;
}

#ifdef GITS_PLATFORM_LINUX
void MapTrackingService::RemoveFreedMapping(GITSKey deviceMemoryKey) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  auto it = m_Allocations.find(deviceMemoryKey);
  if (it != m_Allocations.end()) {
    ReleaseFreedMapping(it->second);
  }
}

void MapTrackingService::RemoveDeviceAllocations(GITSKey deviceKey) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  for (auto it = m_Allocations.begin(); it != m_Allocations.end();) {
    if (it->second.DeviceKey != deviceKey) {
      ++it;
      continue;
    }
    ReleaseFreedMapping(it->second);
    it = m_Allocations.erase(it);
  }
}

void MapTrackingService::ReleaseFreedMapping(AllocationInfo& allocationInfo) {
  if (!allocationInfo.IsMapped) {
    return;
  }
  if (allocationInfo.IsExported) {
    m_MappedExportedCount.fetch_sub(1, std::memory_order_release);
  }
  ReleaseMapping(allocationInfo);
  allocationInfo.IsMapped = false;
  allocationInfo.MapOffset = 0;
  allocationInfo.MapSize = 0;
  allocationInfo.MappedData = nullptr;
}

void MapTrackingService::ReleaseMapping(AllocationInfo& allocationInfo) {
  if (allocationInfo.Tracking == MemoryTracking::InPlace && allocationInfo.IsMapped) {
    int ret = mprotect(DriverPageBase(allocationInfo), DriverPageCount(allocationInfo) * m_PageSize,
                       PROT_READ | PROT_WRITE);
    GITS_ASSERT(ret != -1);
  }
  ReleaseShadowMemory(allocationInfo);
}
#endif

void MapTrackingService::ReleaseShadowMemory(AllocationInfo& allocationInfo) {
#ifdef GITS_PLATFORM_WINDOWS
  if (allocationInfo.ShadowAllocation) {
    m_TrackedMappings.erase(reinterpret_cast<uintptr_t>(allocationInfo.ShadowMemory));
    VirtualFree(allocationInfo.ShadowAllocation, 0, MEM_RELEASE);
    allocationInfo.ShadowAllocation = nullptr;
    allocationInfo.ShadowMemory = nullptr;
  } else if (allocationInfo.ShadowMemory) {
    // A ShadowWriteWatch shadow, which is not in m_TrackedMappings.
    VirtualFree(allocationInfo.ShadowMemory, 0, MEM_RELEASE);
    allocationInfo.ShadowMemory = nullptr;
    allocationInfo.ShadowSize = 0;
  }
  allocationInfo.RefreshedWrittenPages.clear();
  allocationInfo.PageStates = {};
#else
  if (allocationInfo.ShadowMemory) {
    m_TrackedMappings.erase(reinterpret_cast<uintptr_t>(allocationInfo.ShadowMemory));
    int ret = munmap(allocationInfo.ShadowMemory, static_cast<size_t>(allocationInfo.MapSize));
    GITS_ASSERT(ret != -1);
    allocationInfo.ShadowMemory = nullptr;
  } else if (allocationInfo.Tracking == MemoryTracking::InPlace && allocationInfo.IsMapped) {
    m_TrackedMappings.erase(reinterpret_cast<uintptr_t>(DriverPageBase(allocationInfo)));
  }
  allocationInfo.PageStates = {};
  allocationInfo.AccessedBegin = 0;
  allocationInfo.AccessedEnd = 0;
#endif
}

void MapTrackingService::SnapshotAllMapped() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  for (const auto& [deviceMemoryKey, allocationInfo] : m_Allocations) {
    if (allocationInfo.IsMapped) {
      ScheduleMemoryUpdate(deviceMemoryKey);
    }
  }
}

bool MapTrackingService::FindMappedAddress(const void* address,
                                           GITSKey& deviceMemoryKey,
                                           VkDeviceSize& offset) {
  const auto target = reinterpret_cast<uintptr_t>(address);
  std::lock_guard<std::mutex> lock(m_Mutex);
  for (const auto& [key, allocationInfo] : m_Allocations) {
    if (!allocationInfo.IsMapped) {
      continue;
    }
    const void* appData =
        allocationInfo.ShadowMemory ? allocationInfo.ShadowMemory : allocationInfo.MappedData;
    const auto begin = reinterpret_cast<uintptr_t>(appData);
    if (target >= begin && target < begin + allocationInfo.MapSize) {
      deviceMemoryKey = key;
      offset = allocationInfo.MapOffset + (target - begin);
      return true;
    }
  }
  return false;
}

void MapTrackingService::StopRecordingUpdates(GITSKey deviceMemoryKey) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  auto it = m_Allocations.find(deviceMemoryKey);
  if (it != m_Allocations.end()) {
    it->second.RecordUpdates = false;
  }
}

void MapTrackingService::SnapshotExportedMapped() {
  if (m_MappedExportedCount.load(std::memory_order_acquire) == 0) {
    return;
  }
  std::lock_guard<std::mutex> lock(m_Mutex);
  for (const auto& [deviceMemoryKey, allocationInfo] : m_Allocations) {
    if (allocationInfo.IsMapped && allocationInfo.IsExported) {
      ScheduleMemoryUpdate(deviceMemoryKey);
    }
  }
}

void MapTrackingService::SnapshotMapped(GITSKey deviceMemoryKey) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  auto it = m_Allocations.find(deviceMemoryKey);
  if (it != m_Allocations.end() && it->second.IsMapped) {
    ScheduleMemoryUpdate(deviceMemoryKey);
  }
}

void MapTrackingService::RefreshMapped(GITSKey deviceMemoryKey,
                                       VkDeviceSize offset,
                                       VkDeviceSize size) {
#ifdef GITS_PLATFORM_WINDOWS
  std::lock_guard<std::mutex> lock(m_Mutex);
  auto it = m_Allocations.find(deviceMemoryKey);
  if (it == m_Allocations.end()) {
    return;
  }
  AllocationInfo& allocationInfo = it->second;
  const bool shadowWriteWatch = allocationInfo.Tracking == MemoryTracking::ShadowWriteWatch &&
                                allocationInfo.IsMapped && allocationInfo.ShadowMemory &&
                                allocationInfo.IsCached;
  if (!shadowWriteWatch && !allocationInfo.ShadowAllocation) {
    return;
  }
  const VkDeviceSize mapEnd = allocationInfo.MapOffset + allocationInfo.MapSize;
  const VkDeviceSize begin = std::max(offset, allocationInfo.MapOffset);
  const VkDeviceSize end = (size == VK_WHOLE_SIZE) ? mapEnd : std::min(offset + size, mapEnd);
  if (begin >= end) {
    return;
  }
  if (shadowWriteWatch) {
    RefreshShadowWriteWatchRange(allocationInfo, begin - allocationInfo.MapOffset,
                                 end - allocationInfo.MapOffset);
    LogShadowWriteWatchRefresh();
  } else {
    InvalidateShadowMemory(allocationInfo, begin - allocationInfo.MapOffset,
                           end - allocationInfo.MapOffset);
  }
#endif
}

#ifdef GITS_PLATFORM_WINDOWS
void MapTrackingService::RefreshShadowWriteWatchMapped() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  bool refreshed = false;
  for (auto& [key, allocationInfo] : m_Allocations) {
    if (allocationInfo.Tracking == MemoryTracking::ShadowWriteWatch && allocationInfo.IsMapped &&
        allocationInfo.ShadowMemory && allocationInfo.IsCached) {
      RefreshShadowWriteWatchRange(allocationInfo, 0, allocationInfo.MapSize);
      refreshed = true;
    }
  }
  if (refreshed) {
    LogShadowWriteWatchRefresh();
  }
}

// Pages are read eagerly because host-cached memory reads fast, so no page faults are needed. A
// page written since the last update keeps its content. Each value is replaced only if it still
// matches the snapshot taken before the dirty query, so concurrent application writes win.
void MapTrackingService::RefreshShadowWriteWatchRange(AllocationInfo& allocationInfo,
                                                      VkDeviceSize begin,
                                                      VkDeviceSize end) {
  const auto start = std::chrono::steady_clock::now();
  constexpr size_t chunkPages = 256;
  const size_t chunkSize = chunkPages * m_PageSize;
  if (m_RefreshSnapshot.size() < chunkSize) {
    m_RefreshSnapshot.resize(chunkSize);
    m_RefreshDeviceData.resize(chunkSize);
  }
  char* const shadow = static_cast<char*>(allocationInfo.ShadowMemory);
  const char* const mapped = static_cast<const char*>(allocationInfo.MappedData);
  const VkDeviceSize rangeBegin = begin - begin % m_PageSize;
  const std::vector<MappedRange> accessible =
      AccessibleRanges(mapped + rangeBegin, end - rangeBegin, false);

  for (VkDeviceSize chunk = rangeBegin; chunk < end; chunk += chunkSize) {
    const size_t size = static_cast<size_t>(std::min<VkDeviceSize>(chunkSize, end - chunk));
    char* const snapshot = m_RefreshSnapshot.data();
    char* const device = m_RefreshDeviceData.data();
    std::memcpy(snapshot, shadow + chunk, size);
    std::memcpy(device, snapshot, size);
    bool readDevice = false;
    for (const auto& range : accessible) {
      const VkDeviceSize first = std::max(rangeBegin + range.Offset, chunk);
      const VkDeviceSize last = std::min(rangeBegin + range.Offset + range.Size, chunk + size);
      if (first >= last) {
        continue;
      }
      if (!GuardedMemcpy(device + (first - chunk), mapped + first,
                         static_cast<size_t>(last - first))) {
        static bool logged = false;
        if (!logged) {
          LOG_ERROR << "Shadow refresh faulted reading the driver's mapping ptr=" << mapped
                    << " offset=" << first << " size=" << (last - first);
          logged = true;
        }
        return;
      }
      m_ShadowRefreshStats.ReadBytes += last - first;
      readDevice = true;
    }
    if (!readDevice) {
      continue;
    }

    const size_t pageCount = (size + m_PageSize - 1) / m_PageSize;
    std::vector<void*> written(pageCount);
    ULONG_PTR writtenCount = pageCount;
    DWORD granularity{};
    if (GetWriteWatch(0, shadow + chunk, size, written.data(), &writtenCount, &granularity) != 0) {
      static bool logged = false;
      if (!logged) {
        LOG_ERROR << "GetWriteWatch failed on a shadow buffer";
        logged = true;
      }
      return;
    }
    ULONG_PTR nextWritten = 0;
    for (size_t page = 0; page < pageCount; ++page) {
      char* const address = shadow + chunk + page * m_PageSize;
      if (nextWritten < writtenCount && written[nextWritten] == address) {
        ++nextWritten;
        continue;
      }
      if (allocationInfo.RefreshedWrittenPages.count(address) != 0) {
        continue;
      }
      const size_t pageOffset = page * m_PageSize;
      const size_t pageSize = std::min<size_t>(m_PageSize, size - pageOffset);
      if (std::memcmp(snapshot + pageOffset, device + pageOffset, pageSize) == 0) {
        continue;
      }
      ReplaceUnwrittenRange(address, address + pageSize, snapshot + pageOffset,
                            device + pageOffset);
      // The replacement set the write watch, which must keep reporting only application writes.
      // A page that differs afterwards was written by the application meanwhile.
      ResetWriteWatch(address, m_PageSize);
      if (std::memcmp(address, device + pageOffset, pageSize) != 0) {
        allocationInfo.RefreshedWrittenPages.insert(address);
      }
      m_ShadowRefreshStats.UpdatedBytes += pageSize;
    }
  }
  m_ShadowRefreshStats.Milliseconds +=
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void MapTrackingService::LogShadowWriteWatchRefresh() {
  ShadowRefreshStats& stats = m_ShadowRefreshStats;
  ++stats.Refreshes;
  if (stats.Refreshes == 1 || stats.Refreshes % 1000 == 0) {
    constexpr double mib = 1024.0 * 1024.0;
    LOG_INFO << "Host-cached shadow refresh: " << stats.Refreshes << " refreshes, "
             << stats.ReadBytes / mib << " MiB read, " << stats.UpdatedBytes / mib
             << " MiB updated, " << stats.Milliseconds << " ms";
  }
}
#endif

void MapTrackingService::RefreshCoherentMapped() {
#ifdef GITS_PLATFORM_WINDOWS
  std::lock_guard<std::mutex> lock(m_Mutex);
  for (auto& entry : m_TrackedMappings) {
    AllocationInfo& allocationInfo = *entry.second;
    if (allocationInfo.IsCoherent) {
      InvalidateShadowMemory(allocationInfo, 0, allocationInfo.MapSize);
    }
  }
#endif
}

#ifdef GITS_PLATFORM_WINDOWS
char* MapTrackingService::ShadowPageBase(const AllocationInfo& allocationInfo) const {
  char* shadow = static_cast<char*>(allocationInfo.ShadowMemory);
  return shadow - reinterpret_cast<uintptr_t>(shadow) % m_PageSize;
}

// Protects the shadow pages of [begin, end) the application has not written since the last
// update, so that each is refreshed from the mapped memory on its next access. Only the pages the
// application accesses are read from the mapped memory, which is often uncached.
void MapTrackingService::InvalidateShadowMemory(AllocationInfo& allocationInfo,
                                                VkDeviceSize begin,
                                                VkDeviceSize end) {
  char* const shadow = static_cast<char*>(allocationInfo.ShadowMemory);
  char* const pageBase = ShadowPageBase(allocationInfo);
  const size_t firstPage = (shadow + begin - pageBase) / m_PageSize;
  const size_t lastPage = (shadow + end - 1 - pageBase) / m_PageSize + 1;
  const size_t pageCount = lastPage - firstPage;

  std::vector<void*> writtenPages(pageCount);
  ULONG_PTR writtenCount = pageCount;
  DWORD granularity{};
  UINT returnValue = GetWriteWatch(0, pageBase + firstPage * m_PageSize, pageCount * m_PageSize,
                                   writtenPages.data(), &writtenCount, &granularity);
  if (returnValue != 0) {
    static bool logged = false;
    if (!logged) {
      LOG_ERROR << "GetWriteWatch failed " << returnValue;
      logged = true;
    }
    return;
  }

  std::vector<PageState>& pageStates = allocationInfo.PageStates;
  size_t runBegin = firstPage;
  auto protectRun = [&](size_t runEnd) {
    if (runBegin < runEnd) {
      DWORD oldProtect{};
      BOOL ret = VirtualProtect(pageBase + runBegin * m_PageSize, (runEnd - runBegin) * m_PageSize,
                                PAGE_NOACCESS, &oldProtect);
      GITS_ASSERT(ret != 0);
      std::fill(pageStates.begin() + runBegin, pageStates.begin() + runEnd, PageState::Protected);
    }
  };
  ULONG_PTR written = 0;
  for (size_t page = firstPage; page < lastPage; ++page) {
    char* const address = pageBase + page * m_PageSize;
    bool isWritten = false;
    if (written < writtenCount && writtenPages[written] == address) {
      ++written;
      isWritten = true;
    }
    if (isWritten || allocationInfo.RefreshedWrittenPages.count(address) != 0) {
      protectRun(page);
      runBegin = page + 1;
    }
  }
  protectRun(lastPage);
}

// Copies device writes from the mapped memory to a protected shadow page. Values are replaced only
// if they still match a snapshot taken while the page was read-only, so concurrent application
// writes are kept, and a page written meanwhile is copied to the mapped memory on the next update.
void MapTrackingService::RefreshShadowPage(AllocationInfo& allocationInfo, size_t pageIndex) {
  char* const shadow = static_cast<char*>(allocationInfo.ShadowMemory);
  char* const page = ShadowPageBase(allocationInfo) + pageIndex * m_PageSize;
  char* const first = std::max(page, shadow);
  char* const last = std::min(page + m_PageSize, shadow + allocationInfo.MapSize);
  const size_t size = last - first;

  // A page the application wrote between the write watch query and its protection keeps its
  // content.
  void* writtenPage{};
  ULONG_PTR writtenCount = 1;
  DWORD granularity{};
  const bool isWritten =
      GetWriteWatch(0, page, m_PageSize, &writtenPage, &writtenCount, &granularity) != 0 ||
      writtenCount != 0;

  DWORD oldProtect{};
  BOOL ret{};
  if (!isWritten) {
    ret = VirtualProtect(page, m_PageSize, PAGE_READONLY, &oldProtect);
    GITS_ASSERT(ret != 0);
    std::memcpy(m_PageSnapshot.data(), first, size);
    std::memcpy(m_PageDeviceData.data(),
                static_cast<const char*>(allocationInfo.MappedData) + (first - shadow), size);
  }
  ret = VirtualProtect(page, m_PageSize, PAGE_READWRITE, &oldProtect);
  GITS_ASSERT(ret != 0);
  allocationInfo.PageStates[pageIndex] = PageState::Read;
  if (isWritten ||
      !ReplaceUnwrittenRange(first, last, m_PageSnapshot.data(), m_PageDeviceData.data())) {
    return;
  }
  ResetWriteWatch(page, m_PageSize);
  if (std::memcmp(first, m_PageDeviceData.data(), size) != 0) {
    allocationInfo.RefreshedWrittenPages.insert(page);
  }
}

// Applications read past the end of mapped memory where the driver mapping lets them, which can
// extend to the end of its allocation granule. The host memory GITS maps instead keeps the rest of
// its granule reserved and commits a page of it on its first access: zeroed for imported memory,
// and with the content of the driver mapping for a shadow, if the driver mapping is readable there.
// Accesses past the end are not recorded.
bool MapTrackingService::CommitPastEnd(void* address) {
  MEMORY_BASIC_INFORMATION region{};
  if (VirtualQuery(address, &region, sizeof(region)) == 0 || region.State != MEM_RESERVE) {
    return false;
  }
  const uintptr_t addr = reinterpret_cast<uintptr_t>(address);
  char* const page = reinterpret_cast<char*>(addr - addr % m_PageSize);
  const char* source = nullptr;
  if (m_ExternalAllocations.count(reinterpret_cast<uintptr_t>(region.AllocationBase)) == 0) {
    auto it = m_TrackedMappings.upper_bound(addr);
    if (it == m_TrackedMappings.begin()) {
      return false;
    }
    --it;
    const AllocationInfo& allocationInfo = *it->second;
    if (allocationInfo.ShadowAllocation != region.AllocationBase) {
      return false;
    }
    // The shadow keeps the offset of the driver mapping within a page.
    source = static_cast<const char*>(allocationInfo.MappedData) +
             (page - static_cast<const char*>(allocationInfo.ShadowMemory));
    if (!IsReadable(source, m_PageSize)) {
      return false;
    }
  }
  if (VirtualAlloc(page, m_PageSize, MEM_COMMIT, PAGE_READWRITE) == nullptr) {
    return false;
  }
  if (source) {
    std::memcpy(page, source, m_PageSize);
  }
  m_PastEndAccessed = true;
  return true;
}

bool MapTrackingService::HandleAddress(void* address) {
  const uintptr_t addr = reinterpret_cast<uintptr_t>(address);
  std::lock_guard<std::mutex> lock(m_Mutex);
  // The last shadow starting at or below the address is the only one that can contain it.
  auto it = m_TrackedMappings.upper_bound(addr);
  if (it != m_TrackedMappings.begin()) {
    --it;
    AllocationInfo& allocationInfo = *it->second;
    // The last page also holds the bytes past the end of the mapping.
    const size_t pageIndex =
        (addr - reinterpret_cast<uintptr_t>(ShadowPageBase(allocationInfo))) / m_PageSize;
    if (pageIndex < allocationInfo.PageStates.size()) {
      // Another thread may have refreshed the page while this one waited for the lock.
      if (allocationInfo.PageStates[pageIndex] == PageState::Protected) {
        RefreshShadowPage(allocationInfo, pageIndex);
      }
      return true;
    }
  }
  return CommitPastEnd(address);
}
#endif

void MapTrackingService::ScheduleMemoryUpdate(GITSKey deviceMemoryKey) {
  auto it = m_Allocations.find(deviceMemoryKey);
  GITS_ASSERT(it != m_Allocations.end());
  AllocationInfo& allocationInfo = it->second;

#ifdef GITS_PLATFORM_WINDOWS
  // Only a shadow has to keep running - the driver reads the pages copied out of it.
  if (!allocationInfo.RecordUpdates && !allocationInfo.ShadowMemory) {
    return;
  }
  switch (allocationInfo.Tracking) {
  case MemoryTracking::ShadowWriteWatch:
    ScheduleShadowWriteWatchUpdate(deviceMemoryKey, allocationInfo);
    return;
  case MemoryTracking::FullRange:
    ScheduleFullRangeUpdate(deviceMemoryKey, allocationInfo);
    return;
  case MemoryTracking::Off:
    return;
  default:
    break;
  }
  // Logged here as the exception handler must not allocate.
  if (m_PastEndAccessed && !m_PastEndAccessLogged) {
    LOG_WARNING << "MapTrackingService: the application accessed memory past the end of mapped "
                   "Vulkan memory. The access is allowed, as on driver memory, but not recorded.";
    m_PastEndAccessLogged = true;
  }
  char* baseAddress = static_cast<char*>(allocationInfo.ShadowMemory ? allocationInfo.ShadowMemory
                                                                     : allocationInfo.MappedData);
  uint64_t totalSize =
      allocationInfo.MapSize + (reinterpret_cast<uint64_t>(baseAddress) % m_PageSize);
  uint64_t pageCount = totalSize / m_PageSize + ((totalSize % m_PageSize) ? 1 : 0);
  std::vector<void*> touchedPages(pageCount);
  DWORD granularity{};
  UINT returnValue = GetWriteWatch(WRITE_WATCH_FLAG_RESET, baseAddress, allocationInfo.MapSize,
                                   touchedPages.data(), &pageCount, &granularity);
  if (returnValue != 0) {
    static bool logged = false;
    if (!logged) {
      LOG_ERROR << "GetWriteWatch failed " << returnValue;
      logged = true;
    }
    return;
  }

  touchedPages.resize(pageCount);
  if (!allocationInfo.RefreshedWrittenPages.empty()) {
    touchedPages.insert(touchedPages.end(), allocationInfo.RefreshedWrittenPages.begin(),
                        allocationInfo.RefreshedWrittenPages.end());
    allocationInfo.RefreshedWrittenPages.clear();
    std::sort(touchedPages.begin(), touchedPages.end());
    touchedPages.erase(std::unique(touchedPages.begin(), touchedPages.end()), touchedPages.end());
  }
  if (touchedPages.empty()) {
    return;
  }

  std::vector<MemoryRegions::Region> regions;

  uint64_t currentSize = m_PageSize;
  char* currentPage = static_cast<char*>(touchedPages[0]);
  if (currentPage < baseAddress) {
    currentSize -= (baseAddress - currentPage);
    currentPage = baseAddress;
  }

  for (size_t i = 1; i < touchedPages.size(); ++i) {
    if (currentPage + currentSize == static_cast<char*>(touchedPages[i])) {
      currentSize += m_PageSize;
    } else {
      uint64_t offset = currentPage - baseAddress;
      regions.push_back({offset, currentSize, currentPage});
      currentPage = static_cast<char*>(touchedPages[i]);
      currentSize = m_PageSize;
    }
  }

  uint64_t offset = currentPage - baseAddress;
  if (offset + currentSize > allocationInfo.MapSize) {
    currentSize = allocationInfo.MapSize - offset;
  }
  regions.push_back({offset, currentSize, currentPage});
  if (allocationInfo.ShadowMemory) {
    for (const auto& region : regions) {
      std::memcpy(static_cast<char*>(allocationInfo.MappedData) + region.Offset, region.Data,
                  region.Size);
    }
  }
  if (allocationInfo.RecordUpdates) {
    RecordMappedDataMetaCommand(allocationInfo.DeviceKey, deviceMemoryKey, regions);
  }
#else
  const size_t accessedBegin = allocationInfo.AccessedBegin;
  const size_t accessedEnd = allocationInfo.AccessedEnd;
  if (accessedBegin == accessedEnd) {
    return;
  }

  const bool inPlace = allocationInfo.Tracking == MemoryTracking::InPlace;
  char* const pageBase =
      inPlace ? DriverPageBase(allocationInfo) : static_cast<char*>(allocationInfo.ShadowMemory);
  // Mapped range relative to pageBase; an InPlace mapping may start inside its first page.
  const size_t mapBegin = inPlace ? static_cast<char*>(allocationInfo.MappedData) - pageBase : 0;
  const size_t mapEnd = mapBegin + static_cast<size_t>(allocationInfo.MapSize);
  std::vector<PageState>& pageStates = allocationInfo.PageStates;

  auto isWritten = [](PageState state) { return state == PageState::Written; };
  auto isAccessed = [](PageState state) { return state != PageState::Protected; };

  // Written pages are made read-only before copying so concurrent writes fault and wait for the
  // lock instead of being lost.
  std::vector<MemoryRegions::Region> regions;
  ForEachPageRun(pageStates, accessedBegin, accessedEnd, isWritten,
                 [&](size_t firstPage, size_t pageCount) {
                   const size_t runBegin = firstPage * m_PageSize;
                   const size_t runSize = pageCount * m_PageSize;
                   int ret = mprotect(pageBase + runBegin, runSize, PROT_READ);
                   GITS_ASSERT(ret != -1);
                   const size_t begin = std::max(runBegin, mapBegin);
                   const size_t end = std::min(runBegin + runSize, mapEnd);
                   if (!inPlace) {
                     std::memcpy(static_cast<char*>(allocationInfo.MappedData) + begin,
                                 pageBase + begin, end - begin);
                   }
                   regions.push_back({begin - mapBegin, end - begin, pageBase + begin});
                 });

  if (!regions.empty() && allocationInfo.RecordUpdates) {
    RecordMappedDataMetaCommand(allocationInfo.DeviceKey, deviceMemoryKey, regions);
  }

  if (inPlace) {
    std::replace(pageStates.begin() + accessedBegin, pageStates.begin() + accessedEnd,
                 PageState::Written, PageState::Read);
  } else {
    ForEachPageRun(pageStates, accessedBegin, accessedEnd, isAccessed,
                   [&](size_t firstPage, size_t pageCount) {
                     int ret = mprotect(pageBase + firstPage * m_PageSize, pageCount * m_PageSize,
                                        PROT_NONE);
                     GITS_ASSERT(ret != -1);
                   });
    std::fill(pageStates.begin() + accessedBegin, pageStates.begin() + accessedEnd,
              PageState::Protected);
  }
  allocationInfo.AccessedBegin = 0;
  allocationInfo.AccessedEnd = 0;
#endif
}

#ifdef GITS_PLATFORM_WINDOWS
std::unordered_set<uintptr_t> MapTrackingService::CollectWrittenPages(void* buffer, uint64_t size) {
  std::unordered_set<uintptr_t> pages;
  if (buffer == nullptr || size == 0) {
    return pages;
  }
  ULONG_PTR pageCount = size / m_PageSize + ((size % m_PageSize) ? 1 : 0);
  std::vector<void*> addresses(pageCount);
  DWORD granularity{};
  if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, buffer, static_cast<SIZE_T>(size), addresses.data(),
                    &pageCount, &granularity) != 0) {
    static bool logged = false;
    if (!logged) {
      LOG_ERROR << "GetWriteWatch failed on a shadow buffer";
      logged = true;
    }
    return pages;
  }
  for (ULONG_PTR i = 0; i < pageCount; ++i) {
    pages.insert(reinterpret_cast<uintptr_t>(addresses[i]));
  }
  return pages;
}

// Pages arrive unordered from a hash set, so sort once and merge runs of adjacent pages. Regions
// are clamped to the mapped range because a partial first or last page reaches outside it.
std::vector<MemoryRegions::Region> MapTrackingService::CoalescePages(
    const std::unordered_set<uintptr_t>& pages, char* baseAddress, uint64_t mapSize) const {
  std::vector<MemoryRegions::Region> regions;
  if (pages.empty()) {
    return regions;
  }

  std::vector<uintptr_t> sortedPages(pages.begin(), pages.end());
  std::sort(sortedPages.begin(), sortedPages.end());

  const uintptr_t mapStart = reinterpret_cast<uintptr_t>(baseAddress);
  const uintptr_t mapEnd = mapStart + mapSize;

  auto flushRegion = [&](uintptr_t start, uintptr_t end) {
    if (start < mapStart) {
      start = mapStart;
    }
    if (end > mapEnd) {
      end = mapEnd;
    }
    if (end > start) {
      regions.push_back({start - mapStart, end - start, reinterpret_cast<char*>(start)});
    }
  };

  uintptr_t regionStart = sortedPages[0];
  uintptr_t regionEnd = regionStart + m_PageSize;
  for (size_t i = 1; i < sortedPages.size(); ++i) {
    if (sortedPages[i] == regionEnd) {
      regionEnd += m_PageSize;
    } else {
      flushRegion(regionStart, regionEnd);
      regionStart = sortedPages[i];
      regionEnd = regionStart + m_PageSize;
    }
  }
  flushRegion(regionStart, regionEnd);
  return regions;
}

// The application wrote into the shadow, so the dirty pages have to reach the driver's mapping as
// well as the stream. Copying forward is cheap - it is a write to write-combined memory, which is
// exactly what that memory is optimised for - while the serializer reads from the shadow, which is
// ordinary cached memory.
void MapTrackingService::ScheduleShadowWriteWatchUpdate(GITSKey deviceMemoryKey,
                                                        AllocationInfo& allocationInfo) {
  std::unordered_set<uintptr_t> touchedPages =
      CollectWrittenPages(allocationInfo.ShadowMemory, allocationInfo.MapSize);
  for (void* page : allocationInfo.RefreshedWrittenPages) {
    touchedPages.insert(reinterpret_cast<uintptr_t>(page));
  }
  allocationInfo.RefreshedWrittenPages.clear();
  if (touchedPages.empty()) {
    return;
  }

  // Dirty pages over an uncommitted part of the driver's mapping are neither copied nor recorded -
  // the driver has no memory behind them.
  std::vector<MemoryRegions::Region> regions;
  for (const auto& dirty : CoalescePages(
           touchedPages, static_cast<char*>(allocationInfo.ShadowMemory), allocationInfo.MapSize)) {
    char* mapped = static_cast<char*>(allocationInfo.MappedData) + dirty.Offset;
    for (const auto& range : AccessibleRanges(mapped, dirty.Size, true)) {
      std::memcpy(mapped + range.Offset, dirty.Data + range.Offset,
                  static_cast<size_t>(range.Size));
      regions.push_back({dirty.Offset + range.Offset, range.Size, dirty.Data + range.Offset});
    }
  }
  if (!regions.empty() && allocationInfo.RecordUpdates) {
    RecordMappedDataMetaCommand(allocationInfo.DeviceKey, deviceMemoryKey, regions);
  }
}

void MapTrackingService::ScheduleFullRangeUpdate(GITSKey deviceMemoryKey,
                                                 AllocationInfo& allocationInfo) {
  if (allocationInfo.MapSize == 0) {
    return;
  }
  // FullRange never redirects the app to a shadow buffer (see StoreData), so MappedData is still
  // the driver's own pointer here - same residency race as the initial shadow snapshot, just hit
  // at unmap time instead of map time. Copy through a safe buffer before handing it to Encode,
  // which has no SEH guard of its own. Only committed parts of the mapping are recorded.
  std::vector<char> safeCopy(static_cast<size_t>(allocationInfo.MapSize));
  std::vector<MemoryRegions::Region> regions;
  for (const auto& range :
       AccessibleRanges(allocationInfo.MappedData, allocationInfo.MapSize, false)) {
    char* copy = safeCopy.data() + range.Offset;
    if (!GuardedMemcpy(copy, static_cast<const char*>(allocationInfo.MappedData) + range.Offset,
                       static_cast<size_t>(range.Size))) {
      LOG_ERROR << "ScheduleFullRangeUpdate: driver mapping key=" << deviceMemoryKey
                << " ptr=" << allocationInfo.MappedData << " offset=" << range.Offset
                << " size=" << range.Size << " not readable yet - skipping this range";
      continue;
    }
    regions.push_back({range.Offset, range.Size, copy});
  }
  if (!regions.empty()) {
    RecordMappedDataMetaCommand(allocationInfo.DeviceKey, deviceMemoryKey, regions);
  }
}
#endif

void MapTrackingService::RecordMappedDataMetaCommand(
    GITSKey deviceKey, GITSKey memoryKey, const std::vector<MemoryRegions::Region>& regions) {
  MappedDataMetaCommand command(GITS_GET_THREAD_ID());
  command.m_Key = m_Manager.CreateCommandKey();
  command.m_Device.Key = deviceKey;
  command.m_Memory.Key = memoryKey;
  command.m_Regions.Size = static_cast<uint32_t>(regions.size());
  command.m_Regions.Regions = regions;
  m_Recorder.Record(command.m_Key, new MappedDataMetaSerializer(command));
}

void MapTrackingService::MarkAccessed(AllocationInfo& allocationInfo, size_t pageIndex) {
  if (allocationInfo.AccessedBegin == allocationInfo.AccessedEnd) {
    allocationInfo.AccessedBegin = pageIndex;
    allocationInfo.AccessedEnd = pageIndex + 1;
  } else {
    allocationInfo.AccessedBegin = std::min(allocationInfo.AccessedBegin, pageIndex);
    allocationInfo.AccessedEnd = std::max(allocationInfo.AccessedEnd, pageIndex + 1);
  }
}

#ifdef GITS_PLATFORM_LINUX
bool MapTrackingService::HandleAddress(void* address, bool isWrite) {
  uintptr_t addr = reinterpret_cast<uintptr_t>(address);
  uintptr_t pageAddr = addr - (addr % m_PageSize);

  std::lock_guard<std::mutex> lock(m_Mutex);
  // The last mapping starting at or below the address is the only one that can contain it.
  auto it = m_TrackedMappings.upper_bound(addr);
  if (it == m_TrackedMappings.begin()) {
    return false;
  }
  --it;
  uintptr_t mappingBegin = it->first;
  AllocationInfo& alloc = *it->second;
  uintptr_t pageOffset = pageAddr - mappingBegin;
  size_t pageIndex = pageOffset / m_PageSize;
  if (pageIndex >= alloc.PageStates.size()) {
    return false;
  }
  PageState& state = alloc.PageStates[pageIndex];

  if (alloc.Tracking == MemoryTracking::InPlace) {
    // The pages are readable, so a read fault is not ours.
    if (!isWrite) {
      return false;
    }
    // Another thread may have unprotected the page meanwhile.
    if (state != PageState::Written) {
      int ret = mprotect(reinterpret_cast<void*>(pageAddr), m_PageSize, PROT_READ | PROT_WRITE);
      GITS_ASSERT(ret != -1);
      state = PageState::Written;
      MarkAccessed(alloc, pageIndex);
    }
    return true;
  }

  // Another thread may have unprotected the page while this one waited for the lock.
  if (state == PageState::Written || (!isWrite && state == PageState::Read)) {
    return true;
  }

  int ret = mprotect(reinterpret_cast<void*>(pageAddr), m_PageSize, PROT_READ | PROT_WRITE);
  GITS_ASSERT(ret != -1);
  if (isWrite) {
    state = PageState::Written;
  } else {
    size_t copySize =
        std::min(static_cast<size_t>(m_PageSize), static_cast<size_t>(alloc.MapSize - pageOffset));
    std::memcpy(reinterpret_cast<void*>(pageAddr),
                static_cast<char*>(alloc.MappedData) + pageOffset, copySize);
    ret = mprotect(reinterpret_cast<void*>(pageAddr), m_PageSize, PROT_READ);
    GITS_ASSERT(ret != -1);
    state = PageState::Read;
  }
  MarkAccessed(alloc, pageIndex);
  return true;
}

// Caller holds m_Mutex.
MemoryTracking MapTrackingService::SelectTracking(GITSKey deviceKey,
                                                  uint32_t memoryTypeIndex,
                                                  const VkMemoryAllocateInfo& allocateInfo) {
  // Imported host pages may hold other application data.
  if (getPNextStructure(allocateInfo.pNext,
                        VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT) != nullptr) {
    return MemoryTracking::Default;
  }
  auto deviceIt = m_Devices.find(deviceKey);
  if (deviceIt == m_Devices.end()) {
    return MemoryTracking::Default;
  }
  const VkMemoryPropertyFlags propertyFlags = MemoryTypePropertyFlags(deviceKey, memoryTypeIndex);
  const bool inPlace =
      deviceIt->second.IsIntegrated || isBitSet(propertyFlags, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
  return inPlace ? MemoryTracking::InPlace : MemoryTracking::Default;
}

char* MapTrackingService::DriverPageBase(const AllocationInfo& allocationInfo) const {
  char* mapped = static_cast<char*>(allocationInfo.MappedData);
  return mapped - reinterpret_cast<uintptr_t>(mapped) % m_PageSize;
}

size_t MapTrackingService::DriverPageCount(const AllocationInfo& allocationInfo) const {
  const size_t mappedEnd = static_cast<char*>(allocationInfo.MappedData) -
                           DriverPageBase(allocationInfo) + allocationInfo.MapSize;
  return (mappedEnd + m_PageSize - 1) / m_PageSize;
}

// Caller holds m_Mutex. A shared page's faults can't be attributed, and a shadow copy into a
// guarded page would fault under m_Mutex.
void MapTrackingService::CheckPageSharing(GITSKey deviceMemoryKey,
                                          const AllocationInfo& allocationInfo) const {
  const bool inPlace = allocationInfo.Tracking == MemoryTracking::InPlace;
  const auto pageRange = [this](const AllocationInfo& info) {
    const auto begin = reinterpret_cast<uintptr_t>(DriverPageBase(info));
    return std::pair<uintptr_t, uintptr_t>(begin, begin + DriverPageCount(info) * m_PageSize);
  };
  const auto [begin, end] = pageRange(allocationInfo);
  for (const auto& [key, other] : m_Allocations) {
    if (key == deviceMemoryKey || !other.IsMapped ||
        (!inPlace && other.Tracking != MemoryTracking::InPlace)) {
      continue;
    }
    const auto [otherBegin, otherEnd] = pageRange(other);
    if (begin < otherEnd && otherBegin < end) {
      std::ostringstream message;
      message << "The driver's mappings of memory key=" << deviceMemoryKey << " and key=" << key
              << " share a page, so writes to it cannot be attributed to either of them.";
      GITS_ASSERT(false, message.str());
    }
  }
}

#endif

} // namespace vulkan
} // namespace gits

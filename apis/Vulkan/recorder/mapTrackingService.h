// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "orderingRecorder.h"
#include "command.h"
#include "arguments.h"

#include <atomic>
#include <map>
#include <vector>
#include <unordered_map>
#include <mutex>
#include <optional>
#include <set>
#include <unordered_set>

namespace gits {
namespace vulkan {

class CaptureManager;

// How writes to a mapped allocation are detected.
enum class MemoryTracking {
  // Imported host memory where the allocation allows it, a shadow copy of the mapping otherwise.
  Default,
  // The driver keeps both its allocation and its mapping, and the application is handed a GITS
  // owned MEM_WRITE_WATCH buffer instead. Dirty pages are copied forward into the real mapping at
  // each flush. Required when something outside Vulkan owns the allocation (e.g. another API),
  // so neither replacing the backing store (device removed) nor write-protecting the mapping (the
  // driver hangs on its first GPU wait) is an option.
  ShadowWriteWatch,
  // The mapped memory is write-protected; written pages are recorded. Linux.
  InPlace,
  // Records the whole mapped range on every flush: correct, very slow, never silently lossy.
  FullRange,
  // Registered but never read back. Replays with stale contents - only useful for isolating the
  // tracking itself when a title misbehaves.
  Off,
};

class MapTrackingService {
public:
  MapTrackingService(CaptureManager& manager, stream::OrderingRecorder& recorder);
  ~MapTrackingService();
  void StoreInstanceApiVersion(GITSKey instanceKey, uint32_t apiVersion);
  void StorePhysicalDeviceInstance(GITSKey physicalDeviceKey, GITSKey instanceKey);
  // Returns minImportedHostPointerAlignment when VK_EXT_external_memory_host can be enabled on a
  // device with the given extensions.
  std::optional<VkDeviceSize> QueryHostPointerImport(
      HandleArgument<VkPhysicalDevice>& physicalDevice,
      const std::vector<const char*>& enabledExtensions);
  void StoreHostPointerImport(GITSKey deviceKey, VkDeviceSize alignment);
  void StoreDevice(GITSKey deviceKey,
                   HandleArgument<VkPhysicalDevice>& physicalDevice,
                   uint32_t deviceGroupSize);
  void StorePhysicalDeviceMemoryProperties(
      GITSKey physicalDeviceKey, const VkPhysicalDeviceMemoryProperties& memoryProperties);
  bool IsMemoryMappable(GITSKey deviceKey, uint32_t memoryTypeIndex);
  // Returns nullptr when the allocation can't import host memory; its mappings are then tracked
  // through a shadow copy.
  void* EnableExternalMemory(GITSKey deviceKey,
                             VkDevice device,
                             VkMemoryAllocateInfo* allocationInfo,
                             std::optional<VkImportMemoryHostPointerInfoEXT>& hostPointerInfo);
  // Restores the allocation size the application requested, which the import may have increased.
  void UnlinkExternalMemory(VkMemoryAllocateInfo* allocationInfo,
                            std::optional<VkImportMemoryHostPointerInfoEXT>& hostPointerInfo,
                            VkDeviceSize allocationSize);
  // Frees the host memory EnableExternalMemory returned for an allocation that failed.
  void ReleaseExternalMemory(void* externalPtr);
  void StoreAllocationInfo(GITSKey deviceKey,
                           GITSKey deviceMemoryKey,
                           VkDeviceMemory memory,
                           const VkMemoryAllocateInfo& allocateInfo,
                           void* externalPtr,
                           MemoryTracking tracking);
  // Zeroes an allocation not backed by external memory. Only the mapped pages the application
  // writes are recorded, and the player clears host-visible memory at allocation, so pages read
  // before being written must be zero in the recording as well.
  void ClearMemory(VkDevice device,
                   GITSKey deviceMemoryKey,
                   const VkMemoryAllocateInfo& allocateInfo);
  void RemoveAllocationInfo(GITSKey deviceMemoryKey);
  void StoreData(GITSKey deviceMemoryKey, VkDeviceSize offset, VkDeviceSize size, void** ppData);
  void RemoveData(GITSKey deviceMemoryKey);
#ifdef GITS_PLATFORM_LINUX
  // Called before vkFreeMemory, while the mapping still exists; its address range may be reused by
  // the next map. Writes since the last submit can never reach the GPU and are not recorded.
  void RemoveFreedMapping(GITSKey deviceMemoryKey);
  // Called before vkDestroyDevice for allocations the application never freed, whose mappings the
  // driver releases with the device.
  void RemoveDeviceAllocations(GITSKey deviceKey);
#endif
  void SnapshotAllMapped();
  // Finds the mapped allocation whose application-visible range (shadow or driver mapping)
  // contains address. offset is relative to the allocation start, not to the mapping.
  bool FindMappedAddress(const void* address, GITSKey& deviceMemoryKey, VkDeviceSize& offset);
  // Stops recording mapped data updates of an allocation whose contents are replayed from API
  // calls. A shadowed allocation still gets its dirty pages copied into the driver's mapping.
  void StopRecordingUpdates(GITSKey deviceMemoryKey);
  // Publishes host writes to mapped memory that other APIs may import, which they can read
  // without a Vulkan queue submission.
  void SnapshotExportedMapped();
  void SnapshotMapped(GITSKey deviceMemoryKey);
  // Make device writes visible to the host in shadowed mappings: those of the range on
  // vkInvalidateMappedMemoryRanges and of every host-coherent mapping on a host synchronization.
  // Shadow pages the application has not written are refreshed on their next access.
  void RefreshMapped(GITSKey deviceMemoryKey, VkDeviceSize offset, VkDeviceSize size);
  void RefreshCoherentMapped();
#ifdef GITS_PLATFORM_WINDOWS
  // Copies device writes into the mapped ShadowWriteWatch shadows of host-cached memory. Call
  // when the application can observe that the device finished.
  void RefreshShadowWriteWatchMapped();
#endif

#ifdef GITS_PLATFORM_LINUX
  bool HandleAddress(void* address, bool isWrite);
#else
  // Refreshes a protected shadow page on its first access and commits a page past the end of mapped
  // memory, see CommitPastEnd. Returns false for other addresses.
  bool HandleAddress(void* address);
#endif

private:
  void ScheduleMemoryUpdate(GITSKey deviceMemoryKey);
  void RecordMappedDataMetaCommand(GITSKey deviceKey,
                                   GITSKey memoryKey,
                                   const std::vector<MemoryRegions::Region>& regions);
  VkMemoryPropertyFlags MemoryTypePropertyFlags(GITSKey deviceKey, uint32_t memoryTypeIndex) const;

  // On Windows, writes are tracked by the write watch and Read pages are PAGE_READWRITE. InPlace
  // pages are never Protected.
  enum class PageState : uint8_t {
    Protected, // PROT_NONE or PAGE_NOACCESS, shadow content may be stale
    Read,      // PROT_READ, refreshed from the mapped memory or unwritten since the last update
    Written    // PROT_READ | PROT_WRITE, must be flushed to the mapped memory or recorded
  };

  struct AllocationInfo {
    GITSKey DeviceKey;
    VkDeviceMemory Memory;
    VkDeviceSize AllocationSize;
    uint32_t MemoryTypeIndex;
    void* ExternalMemory{nullptr};
    MemoryTracking Tracking{MemoryTracking::Default};
    bool IsExported{false};
    bool IsCoherent{true};
    bool IsCached{false};
    bool IsMapped;
    bool RecordUpdates{true};
    VkDeviceSize MapOffset;
    VkDeviceSize MapSize;
    void* MappedData{nullptr};
    void* ShadowMemory{nullptr};
#ifdef GITS_PLATFORM_WINDOWS
    // A ShadowWriteWatch shadow outlives an unmap, so its size cannot be taken from MapSize.
    VkDeviceSize ShadowSize{0};
    // Allocation offset of the range a ShadowWriteWatch shadow mirrors.
    VkDeviceSize ShadowOffset{0};
    // The VirtualAlloc base of ShadowMemory, which is offset so that it keeps the residue of
    // MappedData modulo the allocation granularity, and with it minMemoryMapAlignment.
    void* ShadowAllocation{nullptr};
    // Pages the application wrote while they were refreshed. Their write watch was reset, but
    // they must still be copied to the mapped memory.
    std::set<void*> RefreshedWrittenPages;
#endif
    // Sized when the memory is mapped, so the fault handler never allocates.
    std::vector<PageState> PageStates;
    // Pages [AccessedBegin, AccessedEnd) bound every page accessed since the last update.
    size_t AccessedBegin{0};
    size_t AccessedEnd{0};
  };

  void ReleaseShadowMemory(AllocationInfo& allocationInfo);
  void MarkAccessed(AllocationInfo& allocationInfo, size_t pageIndex);
#ifdef GITS_PLATFORM_LINUX
  void ReleaseMapping(AllocationInfo& allocationInfo);
  void ReleaseFreedMapping(AllocationInfo& allocationInfo);
  MemoryTracking SelectTracking(GITSKey deviceKey,
                                uint32_t memoryTypeIndex,
                                const VkMemoryAllocateInfo& allocateInfo);
  char* DriverPageBase(const AllocationInfo& allocationInfo) const;
  size_t DriverPageCount(const AllocationInfo& allocationInfo) const;
  // Fails if an InPlace mapping shares a page with another mapping.
  void CheckPageSharing(GITSKey deviceMemoryKey, const AllocationInfo& allocationInfo) const;
#endif
#ifdef GITS_PLATFORM_WINDOWS
  char* ShadowPageBase(const AllocationInfo& allocationInfo) const;
  void InvalidateShadowMemory(AllocationInfo& allocationInfo, VkDeviceSize begin, VkDeviceSize end);
  void RefreshShadowPage(AllocationInfo& allocationInfo, size_t pageIndex);
  bool CommitPastEnd(void* address);
  void ScheduleShadowWriteWatchUpdate(GITSKey deviceMemoryKey, AllocationInfo& allocationInfo);
  // Copies [begin, end) of the mapping, relative to the map offset, into the shadow, except pages
  // written since the last update.
  void RefreshShadowWriteWatchRange(AllocationInfo& allocationInfo,
                                    VkDeviceSize begin,
                                    VkDeviceSize end);
  void LogShadowWriteWatchRefresh();
  void ScheduleFullRangeUpdate(GITSKey deviceMemoryKey, AllocationInfo& allocationInfo);
  // Dirty pages of a MEM_WRITE_WATCH buffer, as raw page addresses.
  std::unordered_set<uintptr_t> CollectWrittenPages(void* buffer, uint64_t size);
  // Merge page addresses into the largest contiguous regions that fit inside the mapped range.
  std::vector<MemoryRegions::Region> CoalescePages(const std::unordered_set<uintptr_t>& pages,
                                                   char* baseAddress,
                                                   uint64_t mapSize) const;
  uint32_t m_AllocationGranularity;
  // Allocations backed by imported host memory, by its address.
  std::map<uintptr_t, AllocationInfo*> m_ExternalAllocations;
  bool m_PastEndAccessed{false};
  bool m_PastEndAccessLogged{false};
  // Page-sized buffers used by RefreshShadowPage under m_Mutex.
  std::vector<char> m_PageSnapshot;
  std::vector<char> m_PageDeviceData;
  // Chunk buffers used by RefreshShadowWriteWatchRange under m_Mutex.
  std::vector<char> m_RefreshSnapshot;
  std::vector<char> m_RefreshDeviceData;
  struct ShadowRefreshStats {
    uint64_t Refreshes{};
    uint64_t ReadBytes{};
    uint64_t UpdatedBytes{};
    double Milliseconds{};
  };
  ShadowRefreshStats m_ShadowRefreshStats;
#endif

  uint32_t m_PageSize;
  std::unordered_map<GITSKey, uint32_t> m_InstanceApiVersions;
  std::unordered_map<GITSKey, GITSKey> m_PhysicalDeviceToInstance;
  // minImportedHostPointerAlignment of devices with VK_EXT_external_memory_host enabled
  std::unordered_map<GITSKey, VkDeviceSize> m_HostPointerImportAlignments;
  struct DeviceInfo {
    GITSKey PhysicalDeviceKey{};
    uint32_t DeviceGroupSize{1};
    bool IsIntegrated{false};
  };
  std::unordered_map<GITSKey, DeviceInfo> m_Devices;
  std::unordered_map<GITSKey, VkPhysicalDeviceMemoryProperties> m_PhysicalDeviceMemoryProperties;
  std::unordered_map<GITSKey, AllocationInfo> m_Allocations;
  // Modified under m_Mutex; read without it so that commands of other APIs check it cheaply.
  std::atomic<size_t> m_MappedExportedCount{0};
  // Mapped allocations by shadow memory address, or by the first page of an InPlace mapping. Points
  // into m_Allocations, whose elements stay valid until erased.
  std::map<uintptr_t, AllocationInfo*> m_TrackedMappings;
#ifdef GITS_PLATFORM_LINUX
  bool m_SigsegvHandlerReplacedLogged{false};
#endif
  CaptureManager& m_Manager;
  stream::OrderingRecorder& m_Recorder;
  std::mutex m_Mutex;
};

} // namespace vulkan
} // namespace gits

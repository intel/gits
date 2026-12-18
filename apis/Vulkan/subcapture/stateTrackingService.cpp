// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "stateTrackingService.h"
#include "analyzerResults.h"
#include "asBuildCommandPatching.h"
#include "subcaptureFatal.h"
#include "commandSerializersAuto.h"
#include "commandSerializersCustom.h"
#include "commandSerializersFactory.h"
#include "commandCodersAuto.h"
#include "commandIdsAuto.h"
#include "commandsAuto.h"
#include "commandsCustom.h"
#include "configurator.h"
#include "gpuReadbackHelper.h" // for AspectMaskForFormat
#include "handleMapService.h"
#include "log.h"
#include "subcaptureSession.h"
#include "tools.h"
#include "vulkanHelpers.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <ranges>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace gits {
namespace vulkan {

namespace {

bool IsQueueCreation(CommandId id) {
  return id == CommandId::ID_VKGETDEVICEQUEUE || id == CommandId::ID_VKGETDEVICEQUEUE2;
}

// Mirrors VulkanLegacy/recorder/vulkanStateRestore.cpp RestoreVkDevices: emit
// vkGetPhysicalDeviceQueueFamilyProperties before vkCreateDevice so validation and
// player-side remapping see the queue family properties of the physical device the
// subcapture was taken on.  Like the legacy path, the properties are the ones the live
// driver reports; the generic array coder streams them by value, so whatever is passed
// here is what a later replay reads back as the recorded (source) queue families.
void EmitGetPhysicalDeviceQueueFamilyProperties(SubcaptureRecorder& recorder,
                                                IGpuReadbackHelper* readbackHelper,
                                                uint64_t physicalDeviceKey) {
  if (!physicalDeviceKey) {
    return;
  }
  // The subcapture library cannot reach PlayerManager or HandleMapService directly, so the
  // live physical device and the instance-level dispatch table are obtained through the
  // readback helper the player injects.
  std::vector<VkQueueFamilyProperties> queueFamilies;
  if (readbackHelper == nullptr ||
      !readbackHelper->GetQueueFamilyProperties(physicalDeviceKey, queueFamilies)) {
    // Recording placeholder properties here is what the player would build its queue-family
    // remap from, so omitting the command entirely is the safer failure: the portability
    // layer then finds no recorded families and passes queue family indices through.
    LOG_WARNING << "Vulkan subcapture: could not query the queue family properties of physical "
                   "device key="
                << physicalDeviceKey
                << "; omitting the state-restore vkGetPhysicalDeviceQueueFamilyProperties.";
    return;
  }
  // No capacity cap: the array coder below is size-prefixed and encodes
  // queueFamilies by value regardless of length (the same coder every other
  // variable-length array argument in this file uses), so there is no fixed-size
  // buffer to overflow.  Vulkan does not cap the number of queue families a
  // physical device may report, and the portability layer's queue-family
  // remapper needs the complete source list to map indices correctly -
  // truncating here would silently and incorrectly drop families a later
  // device-creation call or a restored resource might reference.
  uint32_t queueFamilyCount = static_cast<uint32_t>(queueFamilies.size());

  // The serializer encodes the whole command into its own buffer in its constructor, and
  // SubcaptureRecorder::Record copies that buffer into the stream, so the count and the array
  // only have to outlive the Record call below.
  vkGetPhysicalDeviceQueueFamilyPropertiesCommand cmd{};
  cmd.m_physicalDevice.Key = physicalDeviceKey;
  cmd.m_pQueueFamilyPropertyCount.Value = &queueFamilyCount;
  cmd.m_pQueueFamilyProperties.Value = queueFamilies.data();
  cmd.m_pQueueFamilyProperties.Size = queueFamilyCount;
  cmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkGetPhysicalDeviceQueueFamilyPropertiesSerializer(cmd));
}

} // namespace

void StateTrackingService::EmitGetBufferDeviceAddress(uint64_t deviceKey,
                                                      uint64_t bufferKey,
                                                      VkDeviceAddress address) {
  GITS_ASSERT(m_Recorder.IsOpen());
  GITS_ASSERT(deviceKey, "EmitGetBufferDeviceAddress: deviceKey is null");
  GITS_ASSERT(bufferKey, "EmitGetBufferDeviceAddress: bufferKey is null");
  GITS_ASSERT(address, "EmitGetBufferDeviceAddress: address is null");

  VkBufferDeviceAddressInfo info{};
  info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;

  const auto* deviceState = GetState<DeviceState>(deviceKey);
  GITS_ASSERT(deviceState);
  // Emit the variant the device actually enabled - the core entry point does not exist on a
  // Vulkan 1.1 device that reached buffer device address through an extension.
  if (deviceState->HasBufferDeviceAddressKHR) {
    vkGetBufferDeviceAddressKHRCommand cmd;
    cmd.m_device.Key = deviceKey;
    cmd.m_pInfo.Value = &info;
    cmd.m_pInfo.HandleKeys = {bufferKey};
    cmd.m_Return.Value = address;
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkGetBufferDeviceAddressKHRSerializer(cmd));
  } else if (deviceState->HasBufferDeviceAddressEXT) {
    vkGetBufferDeviceAddressEXTCommand cmd;
    cmd.m_device.Key = deviceKey;
    cmd.m_pInfo.Value = &info;
    cmd.m_pInfo.HandleKeys = {bufferKey};
    cmd.m_Return.Value = address;
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkGetBufferDeviceAddressEXTSerializer(cmd));
  } else {
    vkGetBufferDeviceAddressCommand cmd;
    cmd.m_device.Key = deviceKey;
    cmd.m_pInfo.Value = &info;
    cmd.m_pInfo.HandleKeys = {bufferKey};
    cmd.m_Return.Value = address;
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkGetBufferDeviceAddressSerializer(cmd));
  }
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

StateTrackingService::StateTrackingService(SubcaptureRecorder& recorder) : m_Recorder(recorder) {}

bool StateTrackingService::ShouldRestore(uint64_t key) const {
  if (!m_AnalyzerResults) {
    return true;
  }
  // Queues and command pools are always restored regardless of the analysis
  // results. They are few per device and cheap to recreate, and the restore
  // helpers (FindQueueAndPool / FindQueueAndPoolForFamily) need a live queue and
  // command pool of whatever family they pick. Pruning them would leave an
  // in-range vkQueueSubmit's VkQueue (or a helper's command pool) unmapped,
  // crashing vkQueueSubmitRunner::Run() on HandleMapService::GetHandle. Their
  // owning VkDevice is pulled in automatically by RestoreOne (parent-first).
  auto it = m_States.find(key);
  if (it != m_States.end()) {
    switch (it->second->CreationCommandId) {
    case CommandId::ID_VKGETDEVICEQUEUE:
    case CommandId::ID_VKGETDEVICEQUEUE2:
    case CommandId::ID_VKCREATECOMMANDPOOL:
      return true;
    default:
      break;
    }
    // The analysis covers only the commands of this API, not the uses of the
    // other API.
    if (IsExported(*it->second)) {
      return true;
    }
  }
  return m_AnalyzerResults->RestoreObject(key);
}

bool StateTrackingService::IsExported(const ObjectState& state) const {
  if (!state.ExportCommands.empty()) {
    return true;
  }
  uint64_t memoryKey = 0;
  if (state.CreationCommandId == CommandId::ID_VKCREATEBUFFER) {
    memoryKey = static_cast<const BufferState&>(state).BoundMemoryKey;
  } else if (state.CreationCommandId == CommandId::ID_VKCREATEIMAGE) {
    memoryKey = static_cast<const ImageState&>(state).BoundMemoryKey;
  }
  const auto memory = memoryKey ? m_States.find(memoryKey) : m_States.end();
  return memory != m_States.end() && !memory->second->ExportCommands.empty();
}

namespace {

// The layout RestoreState gives an image: ApplyHandBackLayouts replaces the one Vulkan released
// it to an external queue family in with the one the external owner handed it back in.
VkImageLayout RestoredLayout(const ImageState& image) {
  if (image.BoundMemoryKey == 0 || !IsReleasedToExternal(image)) {
    return image.CurrentLayout;
  }
  const auto glLayout = stream::SubcaptureSession::Get().GetHandBackLayout(
      stream::MakeObjectId(stream::VulkanObjectKind::DeviceMemory, image.BoundMemoryKey),
      image.MemoryOffset);
  const auto layout = glLayout ? ImageLayoutFromGlLayout(*glLayout) : std::nullopt;
  return layout ? *layout : image.CurrentLayout;
}

} // namespace

void StateTrackingService::ReportUnrestorableExportedContents() {
  std::unordered_map<uint64_t, stream::RestoredContents> contents;
  for (const auto& [key, state] : m_States) {
    if (!state->Destroyed && state->CreationCommandId == CommandId::ID_VKALLOCATEMEMORY &&
        !state->ExportCommands.empty()) {
      contents[key].Size = static_cast<const DeviceMemoryState&>(*state).AllocationSize;
    }
  }
  m_ReportedContents.clear();
  const auto bound = [this, &contents](uint64_t resource, uint64_t memory, VkDeviceSize offset,
                                       VkDeviceSize size, bool restored) {
    if (const auto entry = contents.find(memory); entry != contents.end()) {
      entry->second.Bound.push_back({offset, size});
      if (restored) {
        entry->second.Restored.push_back({offset, size});
        m_ReportedContents.push_back({resource, memory, offset, size});
      }
    }
  };
  // RestoreBufferContents and RestoreImageContents read back nothing on a device without them.
  std::unordered_map<uint64_t, bool> hasQueueAndPool;
  const auto readable = [this, &hasQueueAndPool](uint64_t deviceKey) {
    auto [entry, inserted] = hasQueueAndPool.try_emplace(deviceKey, false);
    if (inserted) {
      uint64_t queueKey = 0;
      uint64_t poolKey = 0;
      entry->second = FindQueueAndPool(deviceKey, queueKey, poolKey);
      if (!entry->second) {
        LOG_WARNING << "Vulkan subcapture: device key=" << deviceKey
                    << " has no queue and command pool of the same queue family, so the contents "
                       "of its buffers and images bound to exported memory are not restored";
      }
    }
    return entry->second;
  };
  std::unordered_map<uint64_t, std::string> reasons;
  for (const auto& [key, state] : m_States) {
    if (state->Destroyed) {
      continue;
    }
    if (state->CreationCommandId == CommandId::ID_VKCREATEBUFFER) {
      const auto& buffer = static_cast<const BufferState&>(*state);
      // RestoreBufferContents reads back the whole of a buffer, or each resident range of a
      // sparse one. The recorder gives every buffer TRANSFER_SRC where it may.
      const bool restored =
          (buffer.UsageFlags & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) != 0 && readable(buffer.ParentKey);
      if (buffer.SparseBinding && !buffer.SparseRanges.empty()) {
        for (const auto& [offset, range] : buffer.SparseRanges) {
          bound(key, range.MemoryKey, range.MemoryOffset, range.Size, restored);
        }
      } else if (buffer.BoundMemoryKey != 0 && buffer.BufferSize != 0) {
        bound(key, buffer.BoundMemoryKey, buffer.MemoryOffset, buffer.BufferSize, restored);
      }
      if (buffer.ExternalOwnershipPartial) {
        reasons.try_emplace(buffer.BoundMemoryKey,
                            "the Vulkan buffer " + std::to_string(key) +
                                " bound to it is partly released to an external queue family, so "
                                "its contents cannot be read back");
      }
    } else if (state->CreationCommandId == CommandId::ID_VKCREATEIMAGE) {
      const auto& image = static_cast<const ImageState&>(*state);
      const char* reason = nullptr;
      if (image.ExternalOwnershipPartial) {
        reason = "is partly released to an external queue family";
      } else if (image.SharingMode == VK_SHARING_MODE_EXCLUSIVE &&
                 (image.ExclusiveOwnershipPending || image.ExclusiveOwnershipMixed) &&
                 !IsReleasedToExternal(image)) {
        reason = "is in a queue family ownership transfer between Vulkan queue families, or in "
                 "a partial one";
      } else if (image.Samples != VK_SAMPLE_COUNT_1_BIT) {
        reason = "is multisampled";
      } else if (image.Disjoint) {
        reason = "is disjoint";
      }
      if (reason != nullptr) {
        reasons.try_emplace(image.BoundMemoryKey, "the Vulkan image " + std::to_string(key) +
                                                      " bound to it " + reason +
                                                      ", so its contents cannot be read back");
        continue;
      }
      const auto entry = contents.find(image.BoundMemoryKey);
      if (entry == contents.end()) {
        continue;
      }
      const VkDeviceSize size = m_GpuReadbackHelper != nullptr
                                    ? m_GpuReadbackHelper->GetImageMemorySize(image.ParentKey, key)
                                    : 0;
      if (size == 0) {
        // Without its size, the image may be bound over any of the rest of the memory.
        if (image.MemoryOffset < entry->second.Size) {
          bound(key, image.BoundMemoryKey, image.MemoryOffset,
                entry->second.Size - image.MemoryOffset, false);
        }
        continue;
      }
      entry->second.Images[image.MemoryOffset] = size;
      // RestoreImageContents copies only an image it may read, whose contents are defined.
      const VkImageLayout layout = RestoredLayout(image);
      bound(key, image.BoundMemoryKey, image.MemoryOffset, size,
            (image.UsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) && image.Extent.width != 0 &&
                image.Extent.height != 0 && layout != VK_IMAGE_LAYOUT_UNDEFINED &&
                layout != VK_IMAGE_LAYOUT_PREINITIALIZED && readable(image.ParentKey));
    }
  }
  for (auto& [key, restoredContents] : contents) {
    const auto memory = stream::MakeObjectId(stream::VulkanObjectKind::DeviceMemory, key);
    if (const auto reason = reasons.find(key); reason != reasons.end()) {
      stream::SubcaptureSession::Get().SetContentsNotRestored(memory, reason->second);
    } else {
      stream::SubcaptureSession::Get().SetRestoredContents(memory, std::move(restoredContents));
    }
  }
}

void StateTrackingService::ApplyHandBackLayouts() {
  for (auto& [key, state] : m_States) {
    if (state->Destroyed || state->CreationCommandId != CommandId::ID_VKCREATEIMAGE) {
      continue;
    }
    auto& image = static_cast<ImageState&>(*state);
    if (!image.BoundMemoryKey || !IsReleasedToExternal(image)) {
      continue;
    }
    const auto glLayout = stream::SubcaptureSession::Get().GetHandBackLayout(
        stream::MakeObjectId(stream::VulkanObjectKind::DeviceMemory, image.BoundMemoryKey),
        image.MemoryOffset);
    if (!glLayout) {
      continue;
    }
    const auto layout = ImageLayoutFromGlLayout(*glLayout);
    if (!layout) {
      LOG_WARNING << "Vulkan subcapture: image key=" << key
                  << " was handed back in the unknown OpenGL layout " << *glLayout
                  << ", so its layout is the one Vulkan released it in";
      continue;
    }
    image.CurrentLayout = *layout;
  }
}

// ---------------------------------------------------------------------------
// StoreState / RemoveState / HasState
// ---------------------------------------------------------------------------

void StateTrackingService::StoreState(std::unique_ptr<ObjectState> state) {
  uint64_t key = state->Key;
  // Key 0 denotes VK_NULL_HANDLE; no real object ever has key 0.  Inserting such
  // an entry would place it at m_States.begin() (the map is ordered by key), so
  // it would be the FIRST object handed to RestoreOne and emit a bogus creation
  // command with a null handle before any genuine object is restored.
  if (!key) {
    return;
  }
  m_States[key] = std::move(state);
}

void StateTrackingService::RemoveState(uint64_t key) {
  m_States.erase(key);
}

void StateTrackingService::RemoveStateWithChildren(uint64_t key) {
  if (!key) {
    return;
  }
  for (auto it = m_States.begin(); it != m_States.end();) {
    it = (it->second->ParentKey == key) ? m_States.erase(it) : std::next(it);
  }
  m_States.erase(key);
}

bool StateTrackingService::HasState(uint64_t key) const {
  return m_States.count(key) != 0;
}

// True for a Destroyed object whose state is retained *only* so RestoreBlasChain can
// transiently re-create it while replaying a chain op. Unlike the other
// Destroyed-but-kept object kinds (shader modules, pipeline layouts, ...), these must
// not be resurrected as an incidental dependency, which would leave a live handle
// parked on a capture/replay device address for the rest of the stream. Callers
// therefore treat them as no longer tracked.
bool StateTrackingService::IsChainRetainedOnly(const ObjectState* state) const {
  if (!state || !state->Destroyed) {
    return false;
  }
  switch (state->CreationCommandId) {
  case CommandId::ID_VKCREATEACCELERATIONSTRUCTUREKHR:
  case CommandId::ID_VKCREATEMICROMAPEXT:
  case CommandId::ID_VKCREATEBUFFER:
  case CommandId::ID_VKALLOCATEMEMORY:
    return true;
  default:
    return false;
  }
}

void StateTrackingService::EnsureRestored(uint64_t key) {
  if (!key) {
    return;
  }
  ObjectState* state = GetState(key);
  if (!state || IsChainRetainedOnly(state)) {
    return;
  }
  RestoreOne(state);
}

// ---------------------------------------------------------------------------
// RestoreState -- public entry point
// ---------------------------------------------------------------------------

void StateTrackingService::RestoreState(bool writeMarkers) {
  GITS_ASSERT(m_GpuReadbackHelper);
  GITS_ASSERT(m_Recorder.IsOpen());

  LOG_INFO << "Vulkan subcapture: emitting state restore (" << m_States.size() << " objects)";

  m_RestoredThisPass.clear();
  m_DescriptorSetsAllocated.clear();
  m_CommandBuffersRecordingReplaySkipped.clear();
  m_TransientlyRestored.clear();
  m_AsBuildInputStats = {};

  if (writeMarkers) {
    StateRestoreBeginCommand cmd;
    m_Recorder.Record(StateRestoreBeginSerializer(cmd));
  }

  auto recordStatus = [this](MarkerUInt64Command::Value state) {
    m_Recorder.Record(MarkerUInt64Serializer(MarkerUInt64Command(state)));
  };

  recordStatus(MarkerUInt64Command::Value::STATE_RESTORE_OBJECTS_BEGIN);

  // Restore order mirrors legacy CState::Schedule (vulkanStateRestore.h): pipeline
  // objects are compiled *before* RestoreCommandBuffers. A single map-order pass
  // interleaves vkAllocateCommandBuffers (CB replay) with other objects; delaying
  // pipeline restore until after CB emits vkBegin/vkCmd* would write creates after
  // binds in the restore stream. Split into:
  //   (1) everything except vkAllocateCommandBuffers,
  //   (2) any unrestored graphics/compute pipeline (including Destroyed=True),
  //   (3) vkAllocateCommandBuffers only.
  for (auto& [_, statePtr] : m_States) {
    ObjectState* state = statePtr.get();
    if (state->Destroyed) {
      continue;
    }
    if (state->CreationCommandId == CommandId::ID_VKALLOCATECOMMANDBUFFERS) {
      continue;
    }
    if (!ShouldRestore(state->Key)) {
      continue;
    }
    RestoreOne(state);
  }

  for (auto& [_, statePtr] : m_States) {
    ObjectState* state = statePtr.get();
    const bool isVkPipelineCreate =
        state->CreationCommandId == CommandId::ID_VKCREATEGRAPHICSPIPELINES ||
        state->CreationCommandId == CommandId::ID_VKCREATECOMPUTEPIPELINES ||
        state->CreationCommandId == CommandId::ID_VKCREATERAYTRACINGPIPELINESKHR ||
        state->CreationCommandId == CommandId::ID_VKCREATERAYTRACINGPIPELINESNV;
    if (!isVkPipelineCreate) {
      continue;
    }
    if (m_RestoredThisPass.count(state->Key)) {
      continue;
    }
    if (!ShouldRestore(state->Key)) {
      continue;
    }
    RestoreOne(state);
  }

  for (auto& [_, statePtr] : m_States) {
    ObjectState* state = statePtr.get();
    if (state->Destroyed) {
      continue;
    }
    if (state->CreationCommandId != CommandId::ID_VKALLOCATECOMMANDBUFFERS) {
      continue;
    }
    if (!ShouldRestore(state->Key)) {
      continue;
    }
    RestoreOne(state);
  }

  // Destroy any objects that were transiently re-created as dependencies of
  // pipelines but had been Destroyed by the app before the subcapture point.
  // This mirrors the old Vulkan state-restore "temporaryShaderModules" logic.
  // VkRenderPass is omitted from m_TransientlyRestored (see RestoreOne): restored RP handles stay
  // live because vkCmdBeginRenderPass blobs reference them by key after pipelines compile.
  // VkPipeline is intentionally omitted: unlike shader modules, a pipeline may
  // remain referenced by restored vkCmd* blobs and subsequent submits; destroying
  // it here would break replay after StateRestoreEnd.
  for (uint64_t key : m_TransientlyRestored) {
    ObjectState* state = GetState(key);
    if (!state) {
      continue;
    }
    if (state->CreationCommandId == CommandId::ID_VKCREATESHADERMODULE) {
      vkDestroyShaderModuleCommand destroyCmd;
      destroyCmd.m_device.Key = state->ParentKey;
      destroyCmd.m_shaderModule.Key = state->Key;
      destroyCmd.m_Key = m_Recorder.CreateStateRestoreKey();
      m_Recorder.Record(vkDestroyShaderModuleSerializer(destroyCmd));
    } else if (state->CreationCommandId == CommandId::ID_VKCREATEPIPELINELAYOUT) {
      vkDestroyPipelineLayoutCommand destroyCmd;
      destroyCmd.m_device.Key = state->ParentKey;
      destroyCmd.m_pipelineLayout.Key = state->Key;
      destroyCmd.m_Key = m_Recorder.CreateStateRestoreKey();
      m_Recorder.Record(vkDestroyPipelineLayoutSerializer(destroyCmd));
    } else if (state->CreationCommandId == CommandId::ID_VKCREATEDESCRIPTORSETLAYOUT) {
      vkDestroyDescriptorSetLayoutCommand destroyCmd;
      destroyCmd.m_device.Key = state->ParentKey;
      destroyCmd.m_descriptorSetLayout.Key = state->Key;
      destroyCmd.m_Key = m_Recorder.CreateStateRestoreKey();
      m_Recorder.Record(vkDestroyDescriptorSetLayoutSerializer(destroyCmd));
    }
  }
  m_TransientlyRestored.clear();

  // Signal binary semaphores that were in signaled state at the subcapture
  // point (signaled via a queue submit but not subsequently waited on).
  // Mirrors the old Vulkan state-restore RestoreSemaphores() logic.
  {
    // device key -> list of semaphore keys to signal
    std::unordered_map<uint64_t, std::vector<uint64_t>> semaphoresToSignal;
    for (auto& [_, statePtr] : m_States) {
      ObjectState* state = statePtr.get();
      if (state->Destroyed) {
        continue;
      }
      if (state->CreationCommandId != CommandId::ID_VKCREATESEMAPHORE) {
        continue;
      }
      if (!ShouldRestore(state->Key)) {
        continue;
      }
      auto* sem = static_cast<SemaphoreState*>(state);
      // The other API waits on and signals an imported semaphore without Vulkan
      // seeing it, so the session tracks the state of the shared payload.
      bool signaled = sem->IsSignaled;
      if (!sem->ExportCommands.empty()) {
        signaled = stream::SubcaptureSession::Get()
                       .GetImportedSemaphoreSignaled(
                           stream::MakeObjectId(stream::VulkanObjectKind::Semaphore, sem->Key))
                       .value_or(signaled);
      }
      if (sem->IsBinary && signaled) {
        semaphoresToSignal[sem->ParentKey].push_back(sem->Key);
      }
    }

    for (auto& [deviceKey, semKeys] : semaphoresToSignal) {
      // Find a queue that belongs to this device.
      uint64_t queueKey = 0;
      for (auto& [_, statePtr2] : m_States) {
        ObjectState* state = statePtr2.get();
        if (state->Destroyed) {
          continue;
        }
        if (IsQueueCreation(state->CreationCommandId) && state->ParentKey == deviceKey) {
          queueKey = state->Key;
          break;
        }
      }
      if (!queueKey) {
        LOG_WARNING << "Vulkan subcapture: cannot signal semaphores for device key=" << deviceKey
                    << " (no queue found)";
        continue;
      }

      // Build a VkSubmitInfo with pSignalSemaphores.
      // pSignalSemaphores must be non-null so that the player's handle
      // remapping code processes the HandleKeys entries.  The actual
      // semaphore handles are supplied via HandleKeys and remapped to live
      // handles by the player framework.
      static const VkSemaphore kDummySemaphoreSlot = VK_NULL_HANDLE;
      VkSubmitInfo submitInfo{};
      submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submitInfo.signalSemaphoreCount = static_cast<uint32_t>(semKeys.size());
      submitInfo.pSignalSemaphores = &kDummySemaphoreSlot; // non-null sentinel

      vkQueueSubmitCommand submitCmd;
      submitCmd.m_queue.Key = queueKey;
      submitCmd.m_fence.Key = 0;
      submitCmd.m_Return.Value = VK_SUCCESS;
      submitCmd.m_submitCount.Value = 1;
      submitCmd.m_pSubmits.Value = &submitInfo;
      submitCmd.m_pSubmits.Size = 1;
      // HandleKeys layout for VkSubmitInfo: [waitSem*], [cmdBuf*], [signalSem*]
      // We have no wait semaphores and no command buffers, so only signal keys.
      for (uint64_t semKey : semKeys) {
        submitCmd.m_pSubmits.HandleKeys.push_back(semKey);
      }
      submitCmd.m_Key = m_Recorder.CreateStateRestoreKey();
      m_Recorder.Record(vkQueueSubmitSerializer(submitCmd));
    }
  }

  // Re-set events that were signaled at the subcapture point.  The original
  // signal (host vkSetEvent or a device vkCmdSetEvent that executed before the
  // cut) is not part of the recording range, so without this a recording-range
  // vkGetEventStatus / vkCmdWaitEvents that polls for the set state would hang
  // forever.  Mirrors the legacy Vulkan RestoreEvents() logic.
  for (auto& [_, statePtr] : m_States) {
    ObjectState* state = statePtr.get();
    if (state->Destroyed || state->CreationCommandId != CommandId::ID_VKCREATEEVENT) {
      continue;
    }
    if (!ShouldRestore(state->Key)) {
      continue;
    }
    if (!static_cast<EventState*>(state)->IsSignaled) {
      continue;
    }
    vkSetEventCommand setCmd;
    setCmd.m_device.Key = state->ParentKey;
    setCmd.m_event.Key = state->Key;
    setCmd.m_Return.Value = VK_SUCCESS;
    setCmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkSetEventSerializer(setCmd));
  }

  recordStatus(MarkerUInt64Command::Value::STATE_RESTORE_OBJECTS_END);

  // Bind the pages of sparse buffers before anything reads or writes them: the
  // acceleration-structure and content passes below copy into these buffers, and
  // a copy into an unbound page is undefined.
  RestoreSparseBufferBinds();

  // Restore GPU-local resource contents.  Must run after all objects are
  // created (m_RestoredThisPass is fully populated) and before
  // EmitImageLayoutTransitions (which skips images whose copy ends in the
  // correct layout already).
  recordStatus(MarkerUInt64Command::Value::STATE_RESTORE_RTAS_BEGIN);
  // A micromap must be built before any acceleration structure build that names it
  // (VUID-vkCmdBuildAccelerationStructuresKHR-micromap-11632) and stay live until every such
  // build has replayed - hence the destroy after, not inside, the AS restore.
  m_MicromapRestore.RestoreContents();
  RestoreAccelerationStructureContents();
  m_MicromapRestore.DestroyResurrected();
  // Both restores above go through EmitCapturedBuildInputs, so report once for the pair.
  LogAsBuildInputStats();
  recordStatus(MarkerUInt64Command::Value::STATE_RESTORE_RTAS_END);
  recordStatus(MarkerUInt64Command::Value::STATE_RESTORE_RESOURCES_BEGIN);
  ApplyHandBackLayouts();
  RestoreBufferContents();
  RestoreImageContents();
  CheckReportedContentsRestored();
  recordStatus(MarkerUInt64Command::Value::STATE_RESTORE_RESOURCES_END);

  EmitImageLayoutTransitions();

  // Restore query-pool contents (reset + fake-fill written queries) so the
  // recording range can read results for queries that were written before the
  // cut.  Emitted before the device-wait-idle loop below so its transient
  // submits are drained along with the layout-transition submits.
  RestoreQueryPools();

  // Drain all pre-recording-range GPU work before the recording range begins.
  // Mirrors legacy Vulkan::FinishStateRestore (VulkanLegacy/recorder/vulkanStateRestore.cpp
  // ~4206 lines):
  //   for each device: drvVk.vkDeviceWaitIdle(...) + scheduler.Register(CvkDeviceWaitIdle(...));
  // Without this, helper submits emitted earlier in restore (binary-semaphore
  // re-signal submits with fence=0, queue submits for image-layout transitions
  // whose vkQueueWaitIdle is only per-queue, etc.) can still be in flight when
  // the first recorded command executes, producing a cascade of validation
  // errors around semaphore / fence / command-buffer / swapchain state:
  //   vkAcquireNextImageKHR-semaphore-01779, vkQueueSubmit-pWaitSemaphores-03238,
  //   vkQueueSubmit-pSignalSemaphores-00067, vkBeginCommandBuffer-commandBuffer-00049,
  //   vkResetFences-pFences-01123, vkQueueSubmit-pCommandBuffers-00071,
  //   VkPresentInfoKHR-pImageIndices-01430.
  // One vkDeviceWaitIdle per device covers every queue on that device, which
  // matches legacy's per-device loop.
  for (auto& [_, statePtr] : m_States) {
    ObjectState* state = statePtr.get();
    if (state->Destroyed) {
      continue;
    }
    if (state->CreationCommandId != CommandId::ID_VKCREATEDEVICE) {
      continue;
    }
    vkDeviceWaitIdleCommand waitCmd;
    waitCmd.m_device.Key = state->Key;
    waitCmd.m_Return.Value = VK_SUCCESS;
    waitCmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkDeviceWaitIdleSerializer(waitCmd));
  }

  if (writeMarkers) {
    StateRestoreEndCommand cmd;
    m_Recorder.Record(StateRestoreEndSerializer(cmd));
  }
  RecordPostRestorePresent();

  // NOTE: do NOT call m_Recorder.FinishRecording() here.
  // The stream must remain open so that in-range commands (draw calls,
  // queue submissions, FrameEnd markers) can be written after state restore.
  LOG_INFO << "Vulkan subcapture: state restore complete";
}

// ---------------------------------------------------------------------------
// RestoreOne -- recursive, parent-first
// ---------------------------------------------------------------------------

void StateTrackingService::RestoreOne(ObjectState* state) {
  if (!state) {
    return;
  }
  // Skip if already fully restored (idempotency guard).
  if (m_RestoredThisPass.count(state->Key)) {
    return;
  }

  // If this is a Destroyed object being restored as a transient dependency
  // (e.g. a shader module needed only during pipeline creation), record it so
  // RestoreState can emit the matching destroy command afterwards.
  // VkRenderPass is excluded: vkCmdBeginRenderPass replay still needs the recreated handle; unlike
  // shader stages it remains referenced after pipeline compilation during command recording.
  if (state->Destroyed) {
    const CommandId cid = state->CreationCommandId;
    const bool isRenderPassCreate = cid == CommandId::ID_VKCREATERENDERPASS ||
                                    cid == CommandId::ID_VKCREATERENDERPASS2 ||
                                    cid == CommandId::ID_VKCREATERENDERPASS2KHR;
    if (!isRenderPassCreate) {
      m_TransientlyRestored.insert(state->Key);
    }
  }

  // Restore parent before child (device before buffer, pool before set, etc.)
  if (state->ParentKey) {
    RestoreOne(GetState(state->ParentKey));
    // A child of a parent that is gone (or failed to restore) would be emitted with a handle key
    // the player never maps, aborting replay in HandleMapService::GetHandle. Skip it, the same way
    // the DependencyKeys loop below does.
    if (!m_RestoredThisPass.count(state->ParentKey)) {
      LOG_WARNING << "Vulkan subcapture: skipping object key=" << state->Key
                  << " (commandId=" << static_cast<uint32_t>(state->CreationCommandId)
                  << ") because parent key=" << state->ParentKey << " could not be restored.";
      return;
    }
  }

  // Restore sibling dependencies before emitting creation commands.  For
  // vkAllocateCommandBuffers we skip this: DependencyKeys list handles touched
  // during recording only; allocation depends on the pool (handled inside
  // RestoreCommandBuffers), while recording deps are restored immediately before
  // re-emitting vkBegin/vkCmd* there.
  if (state->CreationCommandId != CommandId::ID_VKALLOCATECOMMANDBUFFERS) {
    for (uint64_t dep : state->DependencyKeys) {
      if (dep) {
        if (!HasState(dep) || IsChainRetainedOnly(GetState(dep))) {
          LOG_WARNING << "Vulkan subcapture: skipping object key=" << state->Key
                      << " (commandId=" << static_cast<uint32_t>(state->CreationCommandId)
                      << ") because dependency key=" << dep << " is no longer tracked";
          return;
        }
        RestoreOne(GetState(dep));
        if (!m_RestoredThisPass.count(dep)) {
          LOG_WARNING << "Vulkan subcapture: skipping object key=" << state->Key
                      << " (commandId=" << static_cast<uint32_t>(state->CreationCommandId)
                      << ") because dependency key=" << dep << " could not be restored.";
          return;
        }
      }
    }
  }

  // PhysicalDeviceState intentionally carries no recorded creation blob:
  // SubcaptureLayer doesn't encode the original vkEnumeratePhysicalDevices
  // because the same call would be re-emitted N times (once per PD) and
  // reference a stale instance key after a destroy/recreate sequence.
  // Instead, RestorePhysicalDevice synthesizes one enumerate per live parent
  // instance and marks every sibling PD restored.  Handled BEFORE the
  // empty-blob guard below.
  if (state->CreationCommandId == CommandId::ID_VKENUMERATEPHYSICALDEVICES) {
    if (!RestorePhysicalDevice(state)) {
      return;
    }
    // RestorePhysicalDevice already inserted the keys; the unconditional
    // insert at the end of this function would only re-insert idempotently,
    // but skip the pipeline-sibling block by returning early.
    m_RestoredThisPass.insert(state->Key);
    return;
  }

  if (state->CreationCommandBuffer.empty()) {
    // No creation command stored - nothing to emit and no handle to register.
    // Do NOT add to m_RestoredThisPass so that dependents correctly detect
    // the failure and skip themselves.
    return;
  }

  switch (state->CreationCommandId) {
  case CommandId::ID_VKCREATEBUFFER:
    if (!RestoreBuffer(state)) {
      return; // Do NOT insert into m_RestoredThisPass - dependents must skip this object.
    }
    break;
  case CommandId::ID_VKCREATEIMAGE:
    if (!RestoreImage(state)) {
      return; // Do NOT insert into m_RestoredThisPass - ImageViews for this image must be skipped.
    }
    break;
  case CommandId::ID_VKCREATEIMAGEVIEW:
    if (!RestoreImageView(state)) {
      return; // Do NOT insert into m_RestoredThisPass.
    }
    break;
  case CommandId::ID_VKCREATEACCELERATIONSTRUCTUREKHR:
    if (!RestoreAccelerationStructure(state)) {
      return;
    }
    break;
  case CommandId::ID_VKCREATESWAPCHAINKHR:
    RestoreSwapchain(state);
    break;
  case CommandId::ID_VKALLOCATEDESCRIPTORSETS:
    if (!RestoreDescriptorSets(state)) {
      return; // Do NOT insert into m_RestoredThisPass - dependents must skip this object.
    }
    break;
  case CommandId::ID_VKALLOCATECOMMANDBUFFERS: {
    const CommandBufferRestoreOutcome cbOutcome = RestoreCommandBuffers(state);
    if (cbOutcome == CommandBufferRestoreOutcome::FailedNoAllocation) {
      return;
    }
    if (cbOutcome == CommandBufferRestoreOutcome::AllocationOkRecordingReplaySkipped) {
      m_CommandBuffersRecordingReplaySkipped.insert(state->Key);
    }
    break;
  }
  case CommandId::ID_VKCREATEVIDEOSESSIONKHR:
    if (!RestoreVideoSession(state)) {
      return; // Do NOT insert into m_RestoredThisPass - dependents must skip this object.
    }
    break;
  case CommandId::ID_VKALLOCATEMEMORY:
    if (!EmitCreationCommand(state)) {
      return;
    }
    RestoreMappedMemory(state);
    break;
  case CommandId::ID_VKGETSWAPCHAINIMAGESKHR:
    // Swapchain images have no standalone creation command.
    // RestoreSwapchain inserts image keys into m_RestoredThisPass only when
    // vkGetSwapchainImagesKHR was actually emitted (emittedGetImages==true).
    // Use return (not break) to skip the unconditional insert below so that
    // a swapchain image key is never marked restored unless its handle was
    // actually registered in the player handle map.
    return;
#ifdef VK_USE_PLATFORM_WIN32_KHR
  case CommandId::ID_VKCREATEWIN32SURFACEKHR:
    RestoreSurface(state);
    break;
#endif
#ifdef VK_USE_PLATFORM_XLIB_KHR
  case CommandId::ID_VKCREATEXLIBSURFACEKHR:
    RestoreSurface(state);
    break;
#endif
#ifdef VK_USE_PLATFORM_XCB_KHR
  case CommandId::ID_VKCREATEXCBSURFACEKHR:
    RestoreSurface(state);
    break;
#endif
#ifdef VK_USE_PLATFORM_WAYLAND_KHR
  case CommandId::ID_VKCREATEWAYLANDSURFACEKHR:
    RestoreSurface(state);
    break;
#endif

  default:
    if (!EmitCreationCommand(state)) {
      return;
    }
    break;
  }

  // Object was successfully created (or is a swapchain image whose handle was
  // registered by RestoreSwapchain).  Mark as fully restored so dependents
  // can safely look up its handle in HandleMapService.
  m_RestoredThisPass.insert(state->Key);

  for (const auto& [id, encoded] : state->ExportCommands) {
    EmitRawCommand(id, encoded, /*keepRecordedKey=*/true);
  }

  // For batch pipeline creation (createInfoCount > 1), all sibling handles
  // are produced by the same vkCreate*Pipelines command that was just emitted.
  // Mark every sibling as restored now so that subsequent RestoreOne calls for
  // other states in the same batch are no-ops and do not re-emit the full batch
  // command N times (once per pipeline), which would cause N×N pipeline objects
  // in the subcapture stream and corrupt handle-map entries for GPL library
  // pipelines that the link pipeline depends on.
  const bool isVkPipelineCreate =
      state->CreationCommandId == CommandId::ID_VKCREATEGRAPHICSPIPELINES ||
      state->CreationCommandId == CommandId::ID_VKCREATECOMPUTEPIPELINES ||
      state->CreationCommandId == CommandId::ID_VKCREATERAYTRACINGPIPELINESKHR ||
      state->CreationCommandId == CommandId::ID_VKCREATERAYTRACINGPIPELINESNV;
  if (isVkPipelineCreate) {
    auto* ps = static_cast<PipelineState*>(state);
    for (uint64_t sibKey : ps->BatchPipelineKeys) {
      m_RestoredThisPass.insert(sibKey);
    }

    // The player's SBT patching maps recorded shader group handles to the replay ones
    for (uint64_t sibKey : ps->BatchPipelineKeys) {
      auto* sibling = GetState<PipelineState>(sibKey);
      if (!sibling) {
        continue;
      }
      for (const auto& [_, query] : sibling->ShaderGroupHandleQueries) {
        EmitRawCommand(query.first, query.second);
      }
    }
  }
}

// ---------------------------------------------------------------------------
// EmitImageLayoutTransitions
// ---------------------------------------------------------------------------

namespace {

// Find a queue key and command pool key that belong to deviceKey and share the
// same queue family index.  Submitting a CB allocated from pool family X to a
// queue from family Y is invalid; there is no fallback pairing when families
// cannot be matched.
static bool FindQueueAndPool(const std::map<uint64_t, std::unique_ptr<ObjectState>>& states,
                             uint64_t deviceKey,
                             uint64_t& outQueueKey,
                             uint64_t& outPoolKey) {
  outQueueKey = 0;
  outPoolKey = 0;

  std::unordered_map<uint32_t, uint64_t> familyToQueue;
  for (const auto& [k, sp] : states) {
    if (sp->Destroyed || sp->ParentKey != deviceKey) {
      continue;
    }
    if (IsQueueCreation(sp->CreationCommandId)) {
      auto* qs = static_cast<QueueState*>(sp.get());
      if (qs->QueueFamilyIndex != UINT32_MAX) {
        familyToQueue.emplace(qs->QueueFamilyIndex, k);
      }
    }
  }

  if (familyToQueue.empty()) {
    return false;
  }

  for (const auto& [k, sp] : states) {
    if (sp->Destroyed || sp->ParentKey != deviceKey) {
      continue;
    }
    if (sp->CreationCommandId == CommandId::ID_VKCREATECOMMANDPOOL) {
      auto* ps = static_cast<CommandPoolState*>(sp.get());
      if (ps->QueueFamilyIndex == UINT32_MAX) {
        continue;
      }
      auto it = familyToQueue.find(ps->QueueFamilyIndex);
      if (it != familyToQueue.end()) {
        outQueueKey = it->second;
        outPoolKey = k;
        return true;
      }
    }
  }

  return false;
}

// Find a queue key and command pool key on deviceKey that both belong to the
// given queue family.  Used by query-pool restore, which must run on the same
// family the application used (and therefore a query-capable one), unlike the
// generic FindQueueAndPool above which returns the first family that pairs.
static bool FindQueueAndPoolForFamily(
    const std::map<uint64_t, std::unique_ptr<ObjectState>>& states,
    uint64_t deviceKey,
    uint32_t familyIndex,
    uint64_t& outQueueKey,
    uint64_t& outPoolKey) {
  outQueueKey = 0;
  outPoolKey = 0;
  if (familyIndex == UINT32_MAX) {
    return false;
  }

  for (const auto& [k, sp] : states) {
    if (sp->Destroyed || sp->ParentKey != deviceKey) {
      continue;
    }
    if (IsQueueCreation(sp->CreationCommandId) && outQueueKey == 0) {
      auto* qs = static_cast<QueueState*>(sp.get());
      if (qs->QueueFamilyIndex == familyIndex) {
        outQueueKey = k;
      }
    } else if (sp->CreationCommandId == CommandId::ID_VKCREATECOMMANDPOOL && outPoolKey == 0) {
      auto* ps = static_cast<CommandPoolState*>(sp.get());
      if (ps->QueueFamilyIndex == familyIndex) {
        outPoolKey = k;
      }
    }
  }

  return outQueueKey != 0 && outPoolKey != 0;
}

// Whether an operation on an image (content-restore readback/upload, or a
// bare layout-transition barrier) may legally be submitted on queueFamily.
// CONCURRENT images require the family in pQueueFamilyIndices.  EXCLUSIVE
// images require ExclusiveOwnerFamily == family (or no owner observed yet),
// and must not be mid queue-family-ownership transfer (ExclusiveOwnershipPending)
// - a real transfer needs synchronized release/acquire submits on two queues,
// which a one-shot submit cannot perform.  Nor may it have ever seen a
// partial-range ownership transfer (ExclusiveOwnershipMixed): ownership is
// tracked per whole image, so a family recorded as "owner" from a partial
// transfer may not actually own every subresource a whole-image operation
// would touch - including a barrier's, which would otherwise (re)establish
// that family as the image's owner.
static bool MaySubmitImageOperationOnQueueFamily(const ImageState& img, uint32_t queueFamily) {
  if (queueFamily == UINT32_MAX) {
    return false;
  }
  if (img.SharingMode == VK_SHARING_MODE_CONCURRENT) {
    return std::find(img.ConcurrentFamilies.begin(), img.ConcurrentFamilies.end(), queueFamily) !=
           img.ConcurrentFamilies.end();
  }
  if (img.ExclusiveOwnershipPending || img.ExclusiveOwnershipMixed) {
    return false;
  }
  return img.ExclusiveOwnerFamily == UINT32_MAX || img.ExclusiveOwnerFamily == queueFamily;
}

// Find a restored queue key and command pool key on deviceKey that share a queue
// family supporting VK_QUEUE_GRAPHICS_BIT.  Depth/stencil aspects require a
// graphics-capable family (VUID-vkCmdCopyImageToBuffer-commandBuffer-10216).
// Content restore manifests name concrete queue/pool keys, so only restored
// handles are returned.
static bool FindGraphicsQueueAndPool(const std::map<uint64_t, std::unique_ptr<ObjectState>>& states,
                                     uint64_t deviceKey,
                                     const std::vector<VkQueueFamilyProperties>& families,
                                     const std::unordered_set<uint64_t>& restored,
                                     uint64_t& outQueueKey,
                                     uint64_t& outPoolKey,
                                     uint32_t& outFamily) {
  outQueueKey = 0;
  outPoolKey = 0;
  outFamily = UINT32_MAX;

  // Collect the graphics-capable families that have a queue first, then take the
  // first pool on one of them: a command buffer allocated from a pool of family
  // X cannot be submitted to a queue of family Y, so both must share a family.
  std::unordered_map<uint32_t, uint64_t> familyToQueue;
  for (const auto& [k, sp] : states) {
    if (sp->Destroyed || sp->ParentKey != deviceKey) {
      continue;
    }
    if (!IsQueueCreation(sp->CreationCommandId)) {
      continue;
    }
    if (!restored.count(k)) {
      continue;
    }
    auto* qs = static_cast<QueueState*>(sp.get());
    if (qs->QueueFamilyIndex >= families.size()) {
      continue;
    }
    if ((families[qs->QueueFamilyIndex].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) {
      continue;
    }
    familyToQueue.emplace(qs->QueueFamilyIndex, k);
  }

  if (familyToQueue.empty()) {
    return false;
  }

  for (const auto& [k, sp] : states) {
    if (sp->Destroyed || sp->ParentKey != deviceKey) {
      continue;
    }
    if (sp->CreationCommandId != CommandId::ID_VKCREATECOMMANDPOOL) {
      continue;
    }
    if (!restored.count(k)) {
      continue;
    }
    auto* ps = static_cast<CommandPoolState*>(sp.get());
    auto it = familyToQueue.find(ps->QueueFamilyIndex);
    if (it != familyToQueue.end()) {
      outQueueKey = it->second;
      outPoolKey = k;
      outFamily = ps->QueueFamilyIndex;
      return true;
    }
  }

  return false;
}

// Build family -> (queueKey, poolKey) for every queue family on deviceKey that
// has both a restored VkQueue and a restored VkCommandPool, so an image whose
// permitted family is neither the default readback pair nor the graphics
// fallback pair can still be routed to a legal restored pair (unlike
// FindGraphicsQueueAndPool, this does not filter by VK_QUEUE_GRAPHICS_BIT -
// callers apply that requirement themselves for depth/stencil images).
// std::map, not unordered_map, so callers iterate families in a stable order.
static std::map<uint32_t, std::pair<uint64_t, uint64_t>> FindAllRestoredQueueAndPools(
    const std::map<uint64_t, std::unique_ptr<ObjectState>>& states,
    uint64_t deviceKey,
    const std::unordered_set<uint64_t>& restored) {
  std::unordered_map<uint32_t, uint64_t> familyToQueue;
  for (const auto& [k, sp] : states) {
    if (sp->Destroyed || sp->ParentKey != deviceKey || !restored.count(k)) {
      continue;
    }
    if (IsQueueCreation(sp->CreationCommandId)) {
      auto* qs = static_cast<QueueState*>(sp.get());
      familyToQueue.emplace(qs->QueueFamilyIndex, k);
    }
  }

  std::map<uint32_t, std::pair<uint64_t, uint64_t>> familyToQueuePool;
  for (const auto& [k, sp] : states) {
    if (sp->Destroyed || sp->ParentKey != deviceKey || !restored.count(k)) {
      continue;
    }
    if (sp->CreationCommandId != CommandId::ID_VKCREATECOMMANDPOOL) {
      continue;
    }
    auto* ps = static_cast<CommandPoolState*>(sp.get());
    auto it = familyToQueue.find(ps->QueueFamilyIndex);
    if (it != familyToQueue.end()) {
      familyToQueuePool.emplace(ps->QueueFamilyIndex, std::make_pair(it->second, k));
    }
  }
  return familyToQueuePool;
}

// Find a restored queue on deviceKey whose family supports
// VK_QUEUE_SPARSE_BINDING_BIT (VUID-vkQueueBindSparse-queuetype).  No command
// pool is paired here: a sparse bind is a queue operation, not a command
// recorded into a command buffer, so the family-sharing constraint that
// FindQueueAndPool exists for does not apply.
static uint64_t FindSparseBindingQueue(
    const std::map<uint64_t, std::unique_ptr<ObjectState>>& states,
    uint64_t deviceKey,
    const std::vector<VkQueueFamilyProperties>& families,
    const std::unordered_set<uint64_t>& restored) {
  for (const auto& [k, sp] : states) {
    if (sp->Destroyed || sp->ParentKey != deviceKey || !restored.count(k)) {
      continue;
    }
    if (!IsQueueCreation(sp->CreationCommandId)) {
      continue;
    }
    auto* qs = static_cast<QueueState*>(sp.get());
    if (qs->QueueFamilyIndex >= families.size()) {
      continue;
    }
    if ((families[qs->QueueFamilyIndex].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) == 0) {
      continue;
    }
    return k;
  }
  return 0;
}

} // namespace

bool StateTrackingService::FindQueueAndPool(uint64_t deviceKey,
                                            uint64_t& outQueueKey,
                                            uint64_t& outPoolKey) const {
  return ::gits::vulkan::FindQueueAndPool(m_States, deviceKey, outQueueKey, outPoolKey);
}

uint64_t StateTrackingService::StoreAsBuildInputContent(std::vector<uint8_t> bytes) {
  // Widen the 32-bit XX hash with the size, then verify on collision so a genuine clash
  // never aliases two different byte ranges (which would upload the wrong geometry).
  uint64_t key = gits::ComputeHash(bytes.data(), bytes.size());
  key ^= static_cast<uint64_t>(bytes.size()) * 0x9E3779B97F4A7C15ull;
  if (key == 0) {
    key = 0x9E3779B97F4A7C15ull; // reserve 0 to mean "no content"
  }
  for (;;) {
    auto it = m_AsBuildInputContent.find(key);
    if (it == m_AsBuildInputContent.end()) {
      m_AsBuildInputContent.emplace(key, std::move(bytes));
      return key;
    }
    if (it->second.size() == bytes.size() &&
        std::equal(it->second.begin(), it->second.end(), bytes.begin())) {
      return key; // identical content already stored - dedup
    }
    // Probe past a rare true collision, skipping the reserved 0.
    key = key == std::numeric_limits<uint64_t>::max() ? 1 : key + 1;
  }
}

const std::vector<uint8_t>* StateTrackingService::GetAsBuildInputContent(uint64_t hash) const {
  auto it = m_AsBuildInputContent.find(hash);
  return it == m_AsBuildInputContent.end() ? nullptr : &it->second;
}

std::vector<CapturedBuildInputBuffer> StateTrackingService::RetainedBuildInputsFor(
    uint64_t commandKey, const std::unordered_set<uint64_t>& keepDstKeys) {
  std::vector<CapturedBuildInputBuffer> kept;
  auto rcIt = m_RetainedAsCommands.find(commandKey);
  if (rcIt == m_RetainedAsCommands.end()) {
    return kept;
  }
  const auto& inputsByDst = rcIt->second.InputsByDst;
  for (const auto& [dstKey, inputs] : inputsByDst) {
    if (!keepDstKeys.count(dstKey)) {
      ++m_AsBuildInputStats.DestinationsDropped;
      continue;
    }
    kept.insert(kept.end(), inputs.begin(), inputs.end());
    ++m_AsBuildInputStats.DestinationsKept;
  }
  // A kept destination with no captured inputs is normal - its geometry may name no buffer
  // this path tracks - so absence here is not counted either way.
  //
  // Destinations of one batched build commonly read overlapping ranges of a shared buffer;
  // EmitCapturedBuildInputs merges by buffer key and drops duplicate regions, so no dedup here.
  return kept;
}

void StateTrackingService::ApplyAsInputReadbacksAfterSubmit(uint64_t cbKey,
                                                            uint64_t submitQueueKey,
                                                            uint64_t submitKey) {
  ReadBackSubmittedCommandBuffer(cbKey, submitQueueKey, SubmitReadback::WaitForQueue);
}

void StateTrackingService::ReadBackSubmittedCommandBuffer(uint64_t cbKey,
                                                          uint64_t submitQueueKey,
                                                          SubmitReadback mode) {
  GITS_ASSERT(m_GpuReadbackHelper);

  // Fire the analysis-pass hook first (queue-execution-synced TLAS readback).
  // Unset in the recording pass.
  if (m_OnCommandBufferSubmitted) {
    m_OnCommandBufferSubmitted(cbKey, submitQueueKey);
  }

  auto* cbState = GetState<CommandBufferState>(cbKey);
  if (!cbState || cbState->AsInputReadbacksAfterSubmit.empty() || submitQueueKey == 0) {
    return;
  }
  const uint64_t deviceKey = cbState->ParentKey;

  // The copies were recorded into this CB and have now been submitted on submitQueueKey.
  // Drain the queue so they are complete before we map staging.
  if (mode == SubmitReadback::WaitForQueue) {
    m_GpuReadbackHelper->WaitQueueIdle(deviceKey, submitQueueKey);
  }
  // On a resubmit we re-read fresh content, so a retained command's accumulated inputs
  // are cleared the first time we see it here - last submit wins.
  std::unordered_set<uint64_t> clearedRetainedThisCall;

  for (auto& pending : cbState->AsInputReadbacksAfterSubmit) {
    // A micromap build reuses this whole path. Only the state lookup and which chain decides
    // retention differ.
    if (pending.IsMicromap) {
      if (!GetState<MicromapState>(pending.AsKey)) {
        continue;
      }
    } else if (!GetState<AccelerationStructureState>(pending.AsKey)) {
      continue;
    }
    const char* objectKind = pending.IsMicromap ? "micromap" : "acceleration structure";
    // A retained op is only replayable if its inputs were captured. A missing range
    // would be rebuilt over whatever the recreated input buffer happens to hold.
    // Strict membership, since RestoreBlasCommand also answers yes with no chain.
    const bool retainedByChain =
        m_AnalyzerResults &&
        (pending.IsMicromap ? m_AnalyzerResults->IsRetainedMicromapCommand(pending.CommandKey)
                            : m_AnalyzerResults->IsRetainedBlasCommand(pending.CommandKey));
    std::vector<CapturedBuildInputBuffer> finalized;
    finalized.reserve(pending.Buffers.size());
    for (size_t b = 0; b < pending.Buffers.size(); ++b) {
      CapturedBuildInputBuffer buf = pending.Buffers[b];
      std::vector<uint8_t> allBytes;
      if (b < pending.Staging.size() &&
          m_GpuReadbackHelper->ReadStaged(pending.Staging[b], allBytes)) {
        // Regions were packed into staging in this exact order (see
        // GpuReadbackHelper::StageBufferRegions), so slice by running offset.
        VkDeviceSize offset = 0;
        for (auto& region : buf.Regions) {
          if (region.RangeSize == 0) {
            continue;
          }
          if (offset + region.RangeSize <= allBytes.size()) {
            std::vector<uint8_t> bytes(allBytes.begin() + static_cast<ptrdiff_t>(offset),
                                       allBytes.begin() +
                                           static_cast<ptrdiff_t>(offset + region.RangeSize));
            region.Hash = StoreAsBuildInputContent(std::move(bytes));
          } else if (retainedByChain) {
            FatalSubcaptureError(std::string("staged build input of ") + objectKind +
                                 " key=" + std::to_string(pending.AsKey) +
                                 " (input buffer key=" + std::to_string(buf.BufferKey) +
                                 ", command key=" + std::to_string(pending.CommandKey) +
                                 ") read back short: " + std::to_string(allBytes.size()) +
                                 " bytes for a range ending at " +
                                 std::to_string(offset + region.RangeSize) +
                                 ", so this retained op's inputs cannot be reproduced");
          } else {
            region.Hash = 0;
          }
          offset += region.RangeSize;
        }
      } else {
        if (retainedByChain) {
          FatalSubcaptureError(std::string("failed to read back a staged build input of ") +
                               objectKind + " key=" + std::to_string(pending.AsKey) +
                               " (input buffer key=" + std::to_string(buf.BufferKey) +
                               ", command key=" + std::to_string(pending.CommandKey) +
                               "), so this retained op's inputs cannot be reproduced");
        }
        LOG_WARNING << "Vulkan subcapture: failed to read staged " << objectKind
                    << " build input (buffer key=" << buf.BufferKey
                    << "); rebuild may be incomplete";
        for (auto& region : buf.Regions) {
          region.Hash = 0;
        }
      }
      finalized.push_back(std::move(buf));
    }
    // Route to the per-command chain-replay store (retained chain commands only): a multi-info
    // build's dsts accumulate under one command key, and last submit before the cut wins.
    const bool restoreThisCommand =
        m_AnalyzerResults && m_AnalyzerResults->UseAsChainRestore() &&
        (pending.IsMicromap ? m_AnalyzerResults->RestoreMicromapCommand(pending.CommandKey)
                            : m_AnalyzerResults->RestoreBlasCommand(pending.CommandKey));
    if (restoreThisCommand) {
      auto& rc = m_RetainedAsCommands[pending.CommandKey];
      if (clearedRetainedThisCall.insert(pending.CommandKey).second) {
        rc.InputsByDst.clear();
      }
      // Keyed by destination, so the replay can drop the inputs of the infos it drops.
      auto& perDst = rc.InputsByDst[pending.AsKey];
      perDst.insert(perDst.end(), finalized.begin(), finalized.end());
    }
    if (!pending.IsMicromap) {
      // Last submit before the cut wins (matches "only the latest build per AS is retained").
      // The micromap path has no per-state copy: its chain replay reads the store above.
      GetState<AccelerationStructureState>(pending.AsKey)->CapturedBuildInputs =
          std::move(finalized);
    }
  }
  // Staging is not freed here: a reused CB re-executes the recorded copies on every
  // resubmit. FreeCommandBufferStagedReadbacks does it when the staged list is cleared.
}

void StateTrackingService::InvalidateOneTimeSubmitCommandBuffer(uint64_t key) {
  auto* objState = GetState(key);
  if (!objState || objState->CreationCommandId != CommandId::ID_VKALLOCATECOMMANDBUFFERS) {
    return;
  }
  auto* cbState = static_cast<CommandBufferState*>(objState);
  if (!(cbState->BeginFlags & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT)) {
    return;
  }
  FreeCommandBufferStagedReadbacks(*cbState);
  cbState->IsRecording = false;
  cbState->IsExecutable = false;
  cbState->BeginFlags = 0;
  cbState->DependencyKeys.clear();
  cbState->BeginCommandBuffer.clear();
  cbState->EndCommandBuffer.clear();
  cbState->RecordedCommands.clear();
  cbState->RecordedCommandIds.clear();
  cbState->EventStatesAfterSubmit.clear();
  cbState->ResetQueriesAfterSubmit.clear();
  cbState->UsedQueriesAfterSubmit.clear();
  cbState->AsInputReadbacksAfterSubmit.clear();
}

void StateTrackingService::FreeCommandBufferStagedReadbacks(CommandBufferState& cb) {
  if (!m_GpuReadbackHelper) {
    return;
  }
  for (auto& pending : cb.AsInputReadbacksAfterSubmit) {
    for (const auto& staging : pending.Staging) {
      m_GpuReadbackHelper->FreeStaged(staging);
    }
    pending.Staging.clear();
  }
}

void StateTrackingService::MergeSecondaryAsInputReadbacks(uint64_t primaryKey,
                                                          uint64_t secondaryKey) {
  auto* prim = GetState<CommandBufferState>(primaryKey);
  auto* sec = GetState<CommandBufferState>(secondaryKey);
  if (!prim || !sec) {
    return;
  }
  for (const auto& pending : sec->AsInputReadbacksAfterSubmit) {
    prim->AsInputReadbacksAfterSubmit.push_back(pending);
  }
}

void StateTrackingService::StoreRetainedAsCommandBytes(uint64_t commandKey,
                                                       const std::vector<char>& bytes,
                                                       bool isCopy) {
  // Only relevant when the chain restore will run.
  // Not worth holding when the serialized-blob path is in use.
  if (!m_AnalyzerResults || !m_AnalyzerResults->UseAsChainRestore() ||
      !m_AnalyzerResults->RestoreBlasCommand(commandKey)) {
    return;
  }
  auto& rc = m_RetainedAsCommands[commandKey];
  rc.CommandBytes = bytes;
  rc.IsCopy = isCopy;
}

void StateTrackingService::StoreRetainedMicromapCommandBytes(uint64_t commandKey,
                                                             const std::vector<char>& bytes,
                                                             bool isCopy) {
  if (!m_AnalyzerResults || !m_AnalyzerResults->UseAsChainRestore() ||
      !m_AnalyzerResults->RestoreMicromapCommand(commandKey)) {
    return;
  }
  auto& rc = m_RetainedAsCommands[commandKey];
  rc.CommandBytes = bytes;
  rc.IsCopy = isCopy;
}

bool StateTrackingService::IsAcquiredSwapchainImage(const ImageState* img) {
  if (!img || img->CreationCommandId != CommandId::ID_VKGETSWAPCHAINIMAGESKHR) {
    return false;
  }
  const auto* sc = GetState<SwapchainState>(img->ParentKey);
  if (!sc) {
    return false;
  }
  for (uint32_t idx = 0; idx < static_cast<uint32_t>(sc->ImageKeys.size()); ++idx) {
    if (sc->ImageKeys[idx] == img->Key) {
      return sc->AcquiredImages.count(idx) != 0;
    }
  }
  return false;
}

void StateTrackingService::EmitImageLayoutTransitions() {
  // Collect images per device that need a layout transition (i.e. their
  // layout at the subcapture point is neither UNDEFINED nor PREINITIALIZED).
  // The second player creates every image in UNDEFINED layout, so we must
  // transition them to the correct layout before the first recorded frame runs.
  std::unordered_map<uint64_t, std::vector<uint64_t>> imagesByDevice;
  // Buffers released to an external queue family, released again on the default family, which
  // restored their contents. A device with only such buffers still gets an imagesByDevice entry.
  std::unordered_map<uint64_t, std::vector<uint64_t>> externalBuffersByDevice;

  for (auto& [_, statePtr] : m_States) {
    ObjectState* state = statePtr.get();
    if (state->Destroyed) {
      continue;
    }
    if (state->CreationCommandId == CommandId::ID_VKCREATEBUFFER) {
      auto* buf = static_cast<BufferState*>(state);
      const bool sparse = buf->SparseBinding && !buf->SparseRanges.empty();
      if (IsReleasedToExternal(*buf) && m_RestoredThisPass.count(buf->Key) &&
          (sparse || m_RestoredThisPass.count(buf->BoundMemoryKey))) {
        imagesByDevice[buf->ParentKey];
        externalBuffersByDevice[buf->ParentKey].push_back(buf->Key);
      }
      continue;
    }
    if (state->CreationCommandId != CommandId::ID_VKCREATEIMAGE &&
        state->CreationCommandId != CommandId::ID_VKGETSWAPCHAINIMAGESKHR) {
      continue;
    }
    if (!ShouldRestore(state->Key)) {
      continue;
    }
    auto* img = static_cast<ImageState*>(state);

    if (img->ContentRestored && !IsReleasedToExternal(*img)) {
      continue;
    }

    // RestoreImage leaves disjoint multi-planar images unbound (plane
    // bindings are not tracked - see the ImageState::Disjoint branch there),
    // so a barrier against one here would be invalid: the image never got
    // any memory to transition.
    if (img->Disjoint) {
      continue;
    }

    // RestoreImage marks an image restored (handle registered) even when its
    // bound memory could not be restored - see ImageState::MemoryBindFailed.
    // Such an image has no valid GPU-visible storage, so a barrier against it
    // would be invalid (VUID-VkImageMemoryBarrier-image-01932), the same
    // class of problem as the Disjoint case just above.
    if (img->MemoryBindFailed) {
      continue;
    }

    // Layout-restore policy at the cut:
    //   * Regular image: transition to its tracked CurrentLayout; skip
    //     UNDEFINED / PREINITIALIZED (the second player creates it UNDEFINED).
    //   * Non-acquired swapchain image: always transition to PRESENT_SRC_KHR.
    //     Its tracked layout is reset to UNDEFINED by
    //     ImageLayoutService::OnQueuePresent, but the player may present any
    //     swapchain image during the index-rewind phase, so all of them must be
    //     in PRESENT_SRC_KHR when the subcapture starts.
    //   * Acquired swapchain image: owned by the application at the cut.  The
    //     vkAcquireNextImageKHR that RestoreSwapchain re-emits returns the image
    //     in UNDEFINED, so it needs the same tracked-layout restore as a regular
    //     image; otherwise the first recorded use mismatches (e.g. expecting
    //     PRESENT_SRC_KHR while UNDEFINED, VUID-vkCmdDraw-None-09600).
    const bool isSwapchainImage =
        (state->CreationCommandId == CommandId::ID_VKGETSWAPCHAINIMAGESKHR);
    const bool forcePresentSrc = isSwapchainImage && !IsAcquiredSwapchainImage(img);

    // Images that resolve to their tracked CurrentLayout (regular images and
    // acquired swapchain images) need no transition if that layout is
    // UNDEFINED / PREINITIALIZED.  Non-acquired swapchain images are forced to
    // PRESENT_SRC_KHR regardless of tracked layout.
    if (!forcePresentSrc && (img->CurrentLayout == VK_IMAGE_LAYOUT_UNDEFINED ||
                             img->CurrentLayout == VK_IMAGE_LAYOUT_PREINITIALIZED)) {
      continue;
    }
    // Determine device key: direct parent for regular images; grandparent for
    // swapchain images whose parent is the swapchain key.
    uint64_t deviceKey = img->ParentKey;
    ObjectState* parent = GetState(deviceKey);
    if (parent && parent->CreationCommandId == CommandId::ID_VKCREATESWAPCHAINKHR) {
      deviceKey = parent->ParentKey;
    }
    if (deviceKey) {
      imagesByDevice[deviceKey].push_back(img->Key);
    }
  }

  if (imagesByDevice.empty()) {
    return;
  }

  // Synthetic key for the temporary command buffer, minted fresh from the shared
  // state-restore object-key counter so it can never collide with a real captured
  // key or with any other synthetic object minted this pass (see
  // StateTrackingService::AllocateSyntheticKey()). Reused across every emitBatch()
  // call below only because each call's create-use-destroy cycle fully completes
  // before the next begins.
  const uint64_t kTempCBKey = AllocateSyntheticKey();

  for (auto& [deviceKey, imgKeys] : imagesByDevice) {
    uint64_t queueKey = 0;
    uint64_t commandPoolKey = 0;
    if (!::gits::vulkan::FindQueueAndPool(m_States, deviceKey, queueKey, commandPoolKey)) {
      LOG_WARNING << "Vulkan subcapture: cannot emit image layout transitions for device key="
                  << deviceKey << " (no queue and command pool with matching queue family indices)";
      continue;
    }
    if (!m_RestoredThisPass.count(queueKey) || !m_RestoredThisPass.count(commandPoolKey)) {
      LOG_WARNING << "Vulkan subcapture: queue or pool was not restored, skipping image "
                     "layout transitions for device key="
                  << deviceKey;
      continue;
    }
    uint32_t defaultFamily = UINT32_MAX;
    if (auto* poolState = GetState<CommandPoolState>(commandPoolKey)) {
      defaultFamily = poolState->QueueFamilyIndex;
    }

    // Every other restored (queueKey, poolKey) pair on this device, for
    // images the default pair cannot legally carry a barrier for (e.g. an
    // EXCLUSIVE image already owned by a different restored family: issuing
    // its barrier on the default family would (re)establish that family as
    // owner, which is illegitimate and may not even be legal if the image is
    // mid-transfer or CONCURRENT over a different family set).
    const std::map<uint32_t, std::pair<uint64_t, uint64_t>> allFamilyPairs =
        FindAllRestoredQueueAndPools(m_States, deviceKey, m_RestoredThisPass);

    std::map<uint32_t, std::vector<uint64_t>> groupsByFamily;
    for (uint64_t imgKey : imgKeys) {
      auto* img = static_cast<ImageState*>(GetState(imgKey));
      if (!img) {
        continue;
      }
      const bool isSwapchainImg = (img->CreationCommandId == CommandId::ID_VKGETSWAPCHAINIMAGESKHR);
      const bool forcePresentSrc = isSwapchainImg && !IsAcquiredSwapchainImage(img);
      uint32_t chosenFamily = UINT32_MAX;
      if (forcePresentSrc) {
        // This barrier's job is to hand the image to its recorded present-time
        // owner (see the srcQueueFamilyIndex/dstQueueFamilyIndex handling below),
        // not to prove some family already has legitimate access to it - so it
        // must NOT go through the MaySubmitImageOperationOnQueueFamily/
        // allFamilyPairs search below, which answers exactly that (different)
        // question. For an EXCLUSIVE image, CompletePendingTransferOnPresent
        // records ExclusiveOwnerFamily as the *present* family, and that search
        // would then require a restored VkCommandPool ON the present family -
        // which, for the common separate-graphics/present-queue application, is
        // a queue family the app may never have created a pool for at all (a
        // present-only family need not support any command-buffer-submittable
        // queue capability). Route through the default restored family instead;
        // it always has a real pool by construction (see the FindQueueAndPool
        // check earlier in this function).
        chosenFamily = defaultFamily;
      } else if (IsReleasedToExternal(*img) && img->ContentRestored) {
        // The upload left the image owned by the family that restored it, which must release it.
        chosenFamily = img->ContentRestoreFamily;
      } else if (IsReleasedToExternal(*img) && img->SharingMode == VK_SHARING_MODE_EXCLUSIVE) {
        // No Vulkan family owns it, so any family may release it.
        chosenFamily = defaultFamily;
      } else if (defaultFamily != UINT32_MAX &&
                 MaySubmitImageOperationOnQueueFamily(*img, defaultFamily)) {
        chosenFamily = defaultFamily;
      } else {
        for (const auto& entry : allFamilyPairs) {
          if (MaySubmitImageOperationOnQueueFamily(*img, entry.first)) {
            chosenFamily = entry.first;
            break;
          }
        }
      }
      if (chosenFamily == UINT32_MAX) {
        LOG_WARNING << "Vulkan subcapture: image key=" << imgKey
                    << " cannot have its layout restored on any restored queue family compatible "
                       "with its sharing mode/ownership on device key="
                    << deviceKey << " - its layout will not be restored";
        continue;
      }
      groupsByFamily[chosenFamily].push_back(imgKey);
    }
    const std::vector<uint64_t> noBuffers;
    const auto externalBuffers = externalBuffersByDevice.find(deviceKey);
    const std::vector<uint64_t>& defaultFamilyBuffers =
        externalBuffers != externalBuffersByDevice.end() ? externalBuffers->second : noBuffers;
    if (!defaultFamilyBuffers.empty()) {
      groupsByFamily[defaultFamily];
    }

    static const VkImage kDummyImageSentinel = reinterpret_cast<VkImage>(0x1ULL);
    static const VkBuffer kDummyBufferSentinel = reinterpret_cast<VkBuffer>(0x1ULL);

    // Emits one temporary command buffer transitioning every image in `keys`
    // on (targetQueueKey, targetPoolKey), so a group routed away from the
    // default pair never shares a submission with images that stayed on it.
    // submittingFamily is the queue family the batch is actually submitted on
    // (== the family the barriers' srcQueueFamilyIndex would name for a real
    // ownership transfer): needed to tell a same-family barrier (no transfer)
    // apart from a genuine hand-off to a different recorded owner family.
    auto emitBatch = [&](uint64_t targetQueueKey, uint64_t targetPoolKey, uint32_t submittingFamily,
                         const std::vector<uint64_t>& keys,
                         const std::vector<uint64_t>& bufferKeys) {
      if (keys.empty() && bufferKeys.empty()) {
        return;
      }
      // Allocate a temporary command buffer using the existing command pool.
      {
        VkCommandBufferAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;
        // allocInfo.commandPool is a handle (set to sentinel); the pool key
        // is in HandleKeys and will be remapped by the player.
        allocInfo.commandPool = reinterpret_cast<VkCommandPool>(0x1ULL);

        static VkCommandBuffer kDummyCBSlot = VK_NULL_HANDLE;

        vkAllocateCommandBuffersCommand allocCmd;
        allocCmd.m_device.Key = deviceKey;
        allocCmd.m_pAllocateInfo.Value = &allocInfo;
        allocCmd.m_pAllocateInfo.HandleKeys = {targetPoolKey};
        allocCmd.m_pCommandBuffers.Value = &kDummyCBSlot;
        allocCmd.m_pCommandBuffers.Size = 1;
        allocCmd.m_pCommandBuffers.Keys = {kTempCBKey};
        allocCmd.m_Return.Value = VK_SUCCESS;
        allocCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkAllocateCommandBuffersSerializer(allocCmd));
      }

      // Begin the temporary command buffer.
      {
        VkCommandBufferBeginInfo beginInfo{};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

        vkBeginCommandBufferCommand beginCmd;
        beginCmd.m_commandBuffer.Key = kTempCBKey;
        beginCmd.m_pBeginInfo.Value = &beginInfo;
        beginCmd.m_Return.Value = VK_SUCCESS;
        beginCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkBeginCommandBufferSerializer(beginCmd));
      }

      // Build image memory barriers: UNDEFINED ? currentLayout for each image.
      std::vector<VkImageMemoryBarrier> barriers;
      std::vector<uint64_t> barrierImageKeys;

      for (uint64_t imgKey : keys) {
        auto* img = static_cast<ImageState*>(GetState(imgKey));
        if (!img) {
          continue;
        }
        const bool isSwapchain = (img->CreationCommandId == CommandId::ID_VKGETSWAPCHAINIMAGESKHR);
        const bool forcePresentSrc = isSwapchain && !IsAcquiredSwapchainImage(img);
        VkImageLayout targetLayout;
        if (forcePresentSrc) {
          // Non-acquired swapchain image: force PRESENT_SRC_KHR for present rewind.
          targetLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        } else {
          // Regular image or acquired swapchain image: restore its tracked layout.
          targetLayout = img->CurrentLayout;
        }
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = targetLayout;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        // A non-acquired swapchain image whose recorded owner (ExclusiveOwnerFamily,
        // set by CompletePendingTransferOnPresent) is a different family than the
        // one this barrier is actually submitted on needs a genuine queue-family-
        // ownership release: this batch runs on submittingFamily (chosen above
        // specifically because it has a restored pool), but the image's last known
        // owner is its present family, which commonly has none. Per the Vulkan spec
        // ("Queue Family Ownership Transfer"), a release-only barrier naming the
        // real src/dst family pair is legal and sufficient here - the matching
        // acquire is performed implicitly by vkQueuePresentKHR on the presentation
        // engine's behalf, so no acquire submission on the present family is
        // required or possible. CONCURRENT images, images with no recorded owner
        // yet, and images already owned by submittingFamily need no transfer at
        // all, so they keep IGNORED/IGNORED.
        if (forcePresentSrc && img->SharingMode == VK_SHARING_MODE_EXCLUSIVE &&
            img->ExclusiveOwnerFamily != UINT32_MAX &&
            img->ExclusiveOwnerFamily != submittingFamily) {
          b.srcQueueFamilyIndex = submittingFamily;
          b.dstQueueFamilyIndex = img->ExclusiveOwnerFamily;
        }
        // An image released to an external queue family is released to it again, in the
        // layout of the release, from the layout its upload left it in, if any.
        if (IsReleasedToExternal(*img)) {
          b = GetExternalReleaseBarrier(
              img->ContentRestored ? img->CurrentLayout : VK_IMAGE_LAYOUT_UNDEFINED,
              img->CurrentLayout, GetExternalOwnership(*img, submittingFamily));
        }
        b.image = kDummyImageSentinel; // non-null so the player's null-check passes
        b.subresourceRange.aspectMask = AspectMaskForFormat(img->Format, img->Disjoint);
        b.subresourceRange.baseMipLevel = 0;
        b.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
        b.subresourceRange.baseArrayLayer = 0;
        b.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
        barriers.push_back(b);
        barrierImageKeys.push_back(imgKey);
      }

      std::vector<VkBufferMemoryBarrier> bufferBarriers;
      std::vector<uint64_t> barrierBufferKeys;
      for (uint64_t bufKey : bufferKeys) {
        auto* buf = GetState<BufferState>(bufKey);
        if (!buf) {
          continue;
        }
        VkBufferMemoryBarrier b =
            GetExternalReleaseBarrier(GetExternalOwnership(*buf, submittingFamily));
        b.buffer = kDummyBufferSentinel;
        bufferBarriers.push_back(b);
        barrierBufferKeys.push_back(bufKey);
      }

      if (!barriers.empty() || !bufferBarriers.empty()) {
        vkCmdPipelineBarrierCommand barrierCmd;
        barrierCmd.m_commandBuffer.Key = kTempCBKey;
        barrierCmd.m_srcStageMask.Value = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        barrierCmd.m_dstStageMask.Value = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        barrierCmd.m_dependencyFlags.Value = 0;
        barrierCmd.m_memoryBarrierCount.Value = 0;
        barrierCmd.m_bufferMemoryBarrierCount.Value = static_cast<uint32_t>(bufferBarriers.size());
        barrierCmd.m_pBufferMemoryBarriers.Value = bufferBarriers.data();
        barrierCmd.m_pBufferMemoryBarriers.Size = static_cast<uint32_t>(bufferBarriers.size());
        barrierCmd.m_pBufferMemoryBarriers.HandleKeys = std::move(barrierBufferKeys);
        barrierCmd.m_imageMemoryBarrierCount.Value = static_cast<uint32_t>(barriers.size());
        barrierCmd.m_pImageMemoryBarriers.Value = barriers.data();
        barrierCmd.m_pImageMemoryBarriers.Size = static_cast<uint32_t>(barriers.size());
        barrierCmd.m_pImageMemoryBarriers.HandleKeys = std::move(barrierImageKeys);
        barrierCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkCmdPipelineBarrierSerializer(barrierCmd));
      }

      // End and submit the command buffer.
      {
        vkEndCommandBufferCommand endCmd;
        endCmd.m_commandBuffer.Key = kTempCBKey;
        endCmd.m_Return.Value = VK_SUCCESS;
        endCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkEndCommandBufferSerializer(endCmd));
      }

      {
        static VkCommandBuffer kDummyCBSlot2 = VK_NULL_HANDLE;
        kDummyCBSlot2 = reinterpret_cast<VkCommandBuffer>(kTempCBKey);

        VkSubmitInfo submitInfo{};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &kDummyCBSlot2; // non-null sentinel

        vkQueueSubmitCommand submitCmd;
        submitCmd.m_queue.Key = targetQueueKey;
        submitCmd.m_fence.Key = 0;
        submitCmd.m_Return.Value = VK_SUCCESS;
        submitCmd.m_submitCount.Value = 1;
        submitCmd.m_pSubmits.Value = &submitInfo;
        submitCmd.m_pSubmits.Size = 1;
        // HandleKeys layout: [waitSem*][cmdBuf*][signalSem*]); only one CB key.
        submitCmd.m_pSubmits.HandleKeys = {kTempCBKey};
        submitCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkQueueSubmitSerializer(submitCmd));
      }

      // Wait for the GPU to finish before freeing the temporary command buffer.
      // Without this, the driver may still be executing the layout transitions
      // when vkFreeCommandBuffers is called, causing the validation layer to
      // lose track of the CB state and crash on the next vkWaitForFences.
      {
        vkQueueWaitIdleCommand waitCmd;
        waitCmd.m_queue.Key = targetQueueKey;
        waitCmd.m_Return.Value = VK_SUCCESS;
        waitCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkQueueWaitIdleSerializer(waitCmd));
      }

      // Free the temporary command buffer.
      {
        static VkCommandBuffer kDummyCBSlot3 = VK_NULL_HANDLE;

        vkFreeCommandBuffersCommand freeCmd;
        freeCmd.m_device.Key = deviceKey;
        freeCmd.m_commandPool.Key = targetPoolKey;
        freeCmd.m_commandBufferCount.Value = 1;
        freeCmd.m_pCommandBuffers.Value = &kDummyCBSlot3;
        freeCmd.m_pCommandBuffers.Size = 1;
        freeCmd.m_pCommandBuffers.Keys = {kTempCBKey};
        freeCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkFreeCommandBuffersSerializer(freeCmd));
      }

      LOG_INFO << "Vulkan subcapture: emitted layout transitions for " << barriers.size()
               << " image(s) on device key=" << deviceKey << " queue key=" << targetQueueKey;
    };

    for (const auto& [family, keys] : groupsByFamily) {
      uint64_t targetQueueKey = 0, targetPoolKey = 0;
      if (family == defaultFamily) {
        targetQueueKey = queueKey;
        targetPoolKey = commandPoolKey;
      } else if (auto it = allFamilyPairs.find(family); it != allFamilyPairs.end()) {
        targetQueueKey = it->second.first;
        targetPoolKey = it->second.second;
      } else {
        LOG_WARNING << "Vulkan subcapture: no restored queue and command pool of queue family "
                    << family << " on device key=" << deviceKey << " for the layouts of "
                    << keys.size() << " image(s) - they will not be restored";
        continue;
      }
      emitBatch(targetQueueKey, targetPoolKey, family, keys,
                family == defaultFamily ? defaultFamilyBuffers : noBuffers);
    }
  }
}

// ---------------------------------------------------------------------------
// RestoreQueryPools
// ---------------------------------------------------------------------------

void StateTrackingService::RestoreQueryPools() {
  // Collect, per device, the query pools that have at least one query written
  // before the subcapture cut (UsedQueries).  A pool whose queries are only
  // reset (never written) needs no restore: the recording range resets and
  // writes them itself before reading.  A pool with a *written* query, on the
  // other hand, leaves the recording range a result it never produced; on a
  // freshly created (uninitialized) pool the matching vkGetQueryPoolResults
  // returns VK_ERROR_DEVICE_LOST.
  // Grouped by device, then by the queue family the application used for the
  // pool's queries: each (device, family) pair gets one transient command
  // buffer allocated from a command pool of that family.
  std::unordered_map<uint64_t, std::map<uint32_t, std::vector<uint64_t>>> poolsByDeviceAndFamily;

  for (auto& [_, statePtr] : m_States) {
    ObjectState* state = statePtr.get();
    if (state->Destroyed) {
      continue;
    }
    if (state->CreationCommandId != CommandId::ID_VKCREATEQUERYPOOL) {
      continue;
    }
    auto* qp = static_cast<QueryPoolState*>(state);
    if (qp->QueryCount == 0) {
      continue;
    }
    bool anyReset = false;
    for (bool reset : qp->ResetQueries) {
      if (reset) {
        anyReset = true;
        break;
      }
    }
    bool anyUsed = false;
    for (bool used : qp->UsedQueries) {
      if (used) {
        anyUsed = true;
        break;
      }
    }
    // Restore every pool that was touched before the cut, exactly as legacy
    // gits::Vulkan::RestoreQueryPool (vulkanStateRestore.cpp) does: it iterates
    // all pools and, per pool, re-emits a vkCmdResetQueryPool for the queries
    // that were reset before the cut (resetQueries[i]) and a fake query for the
    // ones written before the cut (usedQueries[i]).  We reproduce that exactly
    // below; the only difference is structural -- pool *creation* happens in the
    // generic object-restore pass here, not in this function.
    //
    // A pool with neither reset nor written queries before the cut is left
    // untouched.  This is NOT an assumption about what the recording range does
    // with it: such a pool has no recorded queue family (RecordQueueFamily only
    // runs on a reset/use), so we cannot pick a transient command buffer for it,
    // and -- matching legacy -- its resetQueries/usedQueries are all false, so
    // legacy would emit no reset and no fake query for it either.  Whatever the
    // recording range later does (including resetting it before first use) is
    // self-contained and needs no pre-cut state to be reconstructed.
    if (!anyReset && !anyUsed) {
      continue;
    }
    // The pool itself must have been re-created this pass; otherwise the
    // player has no handle to remap our query commands onto.
    if (!m_RestoredThisPass.count(qp->Key)) {
      continue;
    }
    if (qp->RestoreQueueFamily == UINT32_MAX) {
      LOG_WARNING << "Vulkan subcapture: query pool key=" << qp->Key
                  << " needs query restore but has no recorded queue family; skipping its restore";
      continue;
    }
    if (qp->QueryType == static_cast<uint32_t>(VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR)) {
      // Result-status queries can only be reset and written inside a video coding
      // scope (VUID-vkCmdBeginQuery-queryType-09438).  Submitting even a bare
      // vkCmdResetQueryPool for such a pool to the video decode queue causes a
      // GPU hang on some drivers when no prior video coding scope has been opened
      // on that queue.  Skip these pools entirely; the captured video decode
      // commands will reset and repopulate them naturally.
      continue;
    }
    if (qp->ParentKey) {
      poolsByDeviceAndFamily[qp->ParentKey][qp->RestoreQueueFamily].push_back(qp->Key);
    }
  }

  if (poolsByDeviceAndFamily.empty()) {
    return;
  }

  // Synthetic key for the temporary command buffer, minted fresh from the shared
  // state-restore object-key counter (see StateTrackingService::AllocateSyntheticKey()),
  // so it can never collide with a real captured key, with EmitImageLayoutTransitions'
  // own temporary CB, or with any other synthetic object minted this pass.
  const uint64_t kTempCBKey = AllocateSyntheticKey();

  for (auto& [deviceKey, poolsByFamily] : poolsByDeviceAndFamily) {
    for (auto& [familyIndex, poolKeys] : poolsByFamily) {
      uint64_t queueKey = 0;
      uint64_t commandPoolKey = 0;
      if (!FindQueueAndPoolForFamily(m_States, deviceKey, familyIndex, queueKey, commandPoolKey)) {
        LOG_WARNING << "Vulkan subcapture: cannot restore query pools for device key=" << deviceKey
                    << " queue family=" << familyIndex
                    << " (no restored queue and command pool of that family)";
        continue;
      }
      if (!m_RestoredThisPass.count(queueKey) || !m_RestoredThisPass.count(commandPoolKey)) {
        LOG_WARNING << "Vulkan subcapture: queue or pool was not restored, skipping query pool "
                       "restore for device key="
                    << deviceKey << " queue family=" << familyIndex;
        continue;
      }

      // Allocate a temporary command buffer from the existing command pool.
      {
        VkCommandBufferAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;
        allocInfo.commandPool = reinterpret_cast<VkCommandPool>(0x1ULL);

        static VkCommandBuffer kDummyCBSlot = VK_NULL_HANDLE;

        vkAllocateCommandBuffersCommand allocCmd;
        allocCmd.m_device.Key = deviceKey;
        allocCmd.m_pAllocateInfo.Value = &allocInfo;
        allocCmd.m_pAllocateInfo.HandleKeys = {commandPoolKey};
        allocCmd.m_pCommandBuffers.Value = &kDummyCBSlot;
        allocCmd.m_pCommandBuffers.Size = 1;
        allocCmd.m_pCommandBuffers.Keys = {kTempCBKey};
        allocCmd.m_Return.Value = VK_SUCCESS;
        allocCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkAllocateCommandBuffersSerializer(allocCmd));
      }

      // Begin the temporary command buffer.
      {
        VkCommandBufferBeginInfo beginInfo{};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

        vkBeginCommandBufferCommand beginCmd;
        beginCmd.m_commandBuffer.Key = kTempCBKey;
        beginCmd.m_pBeginInfo.Value = &beginInfo;
        beginCmd.m_Return.Value = VK_SUCCESS;
        beginCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkBeginCommandBufferSerializer(beginCmd));
      }

      uint32_t fakeQueryCount = 0;
      for (uint64_t poolKey : poolKeys) {
        auto* qp = static_cast<QueryPoolState*>(GetState(poolKey));
        if (!qp || qp->QueryCount == 0) {
          continue;
        }

        // Reset every query that was in the post-reset state at the cut.  The
        // application's vkCmdResetQueryPool calls happened before the recording
        // range, so without re-emitting them a recording-range vkCmdBeginQuery /
        // vkCmdWriteTimestamp would hit an unreset query
        // (VUID-vkCmdBeginQuery-None-00807).  Contiguous reset runs are coalesced
        // into a single vkCmdResetQueryPool to minimise command count, mirroring
        // legacy gits::Vulkan::RestoreQueryPool (vulkanStateRestore.cpp).
        {
          const uint32_t resetCountTotal =
              std::min<uint32_t>(qp->QueryCount, static_cast<uint32_t>(qp->ResetQueries.size()));
          uint32_t start = 0;
          uint32_t count = 0;
          auto emitReset = [&](uint32_t firstQuery, uint32_t queryCount) {
            vkCmdResetQueryPoolCommand resetCmd;
            resetCmd.m_commandBuffer.Key = kTempCBKey;
            resetCmd.m_queryPool.Key = poolKey;
            resetCmd.m_firstQuery.Value = firstQuery;
            resetCmd.m_queryCount.Value = queryCount;
            resetCmd.m_Key = m_Recorder.CreateStateRestoreKey();
            m_Recorder.Record(vkCmdResetQueryPoolSerializer(resetCmd));
          };
          for (uint32_t i = 0; i < resetCountTotal; ++i) {
            if (qp->ResetQueries[i]) {
              ++count;
            } else {
              if (count > 0) {
                emitReset(start, count);
              }
              count = 0;
              start = i + 1;
            }
          }
          if (count > 0) {
            emitReset(start, count);
          }
        }

        // Issue a fake query for every query that was written before the cut so a
        // subsequent vkGetQueryPoolResults sees an available result.
        for (uint32_t i = 0; i < qp->QueryCount && i < qp->UsedQueries.size(); ++i) {
          if (!qp->UsedQueries[i]) {
            continue;
          }
          if (qp->QueryType == VK_QUERY_TYPE_TIMESTAMP) {
            vkCmdWriteTimestampCommand tsCmd;
            tsCmd.m_commandBuffer.Key = kTempCBKey;
            tsCmd.m_pipelineStage.Value = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
            tsCmd.m_queryPool.Key = poolKey;
            tsCmd.m_query.Value = i;
            tsCmd.m_Key = m_Recorder.CreateStateRestoreKey();
            m_Recorder.Record(vkCmdWriteTimestampSerializer(tsCmd));
          } else if (qp->QueryType == static_cast<uint32_t>(VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR)) {
            // vkCmdBeginQuery for result-status queries requires an active video
            // coding scope (VUID-vkCmdBeginQuery-queryType-09438). We cannot open
            // one here without a valid VkVideoSessionKHR. Skip the fake query;
            // the captured video decode commands will repopulate the status.
            continue;
          } else {
            vkCmdBeginQueryCommand beginQueryCmd;
            beginQueryCmd.m_commandBuffer.Key = kTempCBKey;
            beginQueryCmd.m_queryPool.Key = poolKey;
            beginQueryCmd.m_query.Value = i;
            beginQueryCmd.m_flags.Value = 0;
            beginQueryCmd.m_Key = m_Recorder.CreateStateRestoreKey();
            m_Recorder.Record(vkCmdBeginQuerySerializer(beginQueryCmd));

            vkCmdEndQueryCommand endQueryCmd;
            endQueryCmd.m_commandBuffer.Key = kTempCBKey;
            endQueryCmd.m_queryPool.Key = poolKey;
            endQueryCmd.m_query.Value = i;
            endQueryCmd.m_Key = m_Recorder.CreateStateRestoreKey();
            m_Recorder.Record(vkCmdEndQuerySerializer(endQueryCmd));
          }
          ++fakeQueryCount;
        }
      }

      // End and submit the command buffer.
      {
        vkEndCommandBufferCommand endCmd;
        endCmd.m_commandBuffer.Key = kTempCBKey;
        endCmd.m_Return.Value = VK_SUCCESS;
        endCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkEndCommandBufferSerializer(endCmd));
      }

      {
        static VkCommandBuffer kDummyCBSlot2 = VK_NULL_HANDLE;
        kDummyCBSlot2 = reinterpret_cast<VkCommandBuffer>(kTempCBKey);

        VkSubmitInfo submitInfo{};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &kDummyCBSlot2;

        vkQueueSubmitCommand submitCmd;
        submitCmd.m_queue.Key = queueKey;
        submitCmd.m_fence.Key = 0;
        submitCmd.m_Return.Value = VK_SUCCESS;
        submitCmd.m_submitCount.Value = 1;
        submitCmd.m_pSubmits.Value = &submitInfo;
        submitCmd.m_pSubmits.Size = 1;
        submitCmd.m_pSubmits.HandleKeys = {kTempCBKey};
        submitCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkQueueSubmitSerializer(submitCmd));
      }

      // Wait for the GPU before freeing the temporary command buffer.
      {
        vkQueueWaitIdleCommand waitCmd;
        waitCmd.m_queue.Key = queueKey;
        waitCmd.m_Return.Value = VK_SUCCESS;
        waitCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkQueueWaitIdleSerializer(waitCmd));
      }

      // Free the temporary command buffer.
      {
        static VkCommandBuffer kDummyCBSlot3 = VK_NULL_HANDLE;

        vkFreeCommandBuffersCommand freeCmd;
        freeCmd.m_device.Key = deviceKey;
        freeCmd.m_commandPool.Key = commandPoolKey;
        freeCmd.m_commandBufferCount.Value = 1;
        freeCmd.m_pCommandBuffers.Value = &kDummyCBSlot3;
        freeCmd.m_pCommandBuffers.Size = 1;
        freeCmd.m_pCommandBuffers.Keys = {kTempCBKey};
        freeCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkFreeCommandBuffersSerializer(freeCmd));
      }

      LOG_INFO << "Vulkan subcapture: restored " << fakeQueryCount << " query result(s) across "
               << poolKeys.size() << " query pool(s) on device key=" << deviceKey
               << " queue family=" << familyIndex;
    }
  }
}

// ---------------------------------------------------------------------------
// EmitCreationCommand
// ---------------------------------------------------------------------------

bool StateTrackingService::EmitCreationCommand(ObjectState* state) {
  if (state->CreationCommandBuffer.empty()) {
    return false;
  }
  // Decode converts relative offsets to absolute pointers in-place via AddPtrs,
  // mutating the source buffer.  Work on a copy so CreationCommandBuffer remains
  // pristine and a second call (e.g. after a transient failure that left the key
  // out of m_RestoredThisPass) does not read already-rebased addresses as offsets.
  std::vector<char> scratch = state->CreationCommandBuffer;
  char* buf = scratch.data();

// Mirrors DirectX's StateTrackingService::GetUniqueCommandKey(), which is called
// unconditionally for every command re-emitted during state restore (see
// apis/DirectX/layers/subcapture/stateTrackingService.cpp) rather than only when the
// decoded command has no key of its own. The original captured key decoded here
// belongs to a different stream position/thread and is misleading if left on a
// command now being replayed synthetically during state restore, so it is always
// replaced.
#define EMIT_DECODED(Prefix)                                                                       \
  {                                                                                                \
    Prefix##Command cmd;                                                                           \
    Decode(buf, cmd);                                                                              \
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();                                                \
    m_Recorder.Record(Prefix##Serializer(cmd));                                                    \
    break;                                                                                         \
  }

  switch (state->CreationCommandId) {
  case CommandId::ID_VKCREATEINSTANCE:
    EMIT_DECODED(vkCreateInstance)
  case CommandId::ID_VKENUMERATEPHYSICALDEVICES:
    EMIT_DECODED(vkEnumeratePhysicalDevices)
  case CommandId::ID_VKENUMERATEPHYSICALDEVICEGROUPS:
    EMIT_DECODED(vkEnumeratePhysicalDeviceGroups)
  case CommandId::ID_VKENUMERATEPHYSICALDEVICEGROUPSKHR:
    EMIT_DECODED(vkEnumeratePhysicalDeviceGroupsKHR)
  case CommandId::ID_VKCREATEDEVICE:
    EmitGetPhysicalDeviceQueueFamilyProperties(m_Recorder, m_GpuReadbackHelper, state->ParentKey);
    EMIT_DECODED(vkCreateDevice)
  case CommandId::ID_VKGETDEVICEQUEUE:
    EMIT_DECODED(vkGetDeviceQueue)
  case CommandId::ID_VKGETDEVICEQUEUE2:
    EMIT_DECODED(vkGetDeviceQueue2)
  case CommandId::ID_VKALLOCATEMEMORY:
    EMIT_DECODED(vkAllocateMemory)
  case CommandId::ID_VKCREATEBUFFER:
    EMIT_DECODED(vkCreateBuffer)
  case CommandId::ID_VKCREATEIMAGE:
    EMIT_DECODED(vkCreateImage)
  case CommandId::ID_VKCREATEBUFFERVIEW:
    EMIT_DECODED(vkCreateBufferView)
  case CommandId::ID_VKCREATEIMAGEVIEW:
    EMIT_DECODED(vkCreateImageView)
  case CommandId::ID_VKCREATERENDERPASS:
    EMIT_DECODED(vkCreateRenderPass)
  case CommandId::ID_VKCREATERENDERPASS2:
    EMIT_DECODED(vkCreateRenderPass2)
  case CommandId::ID_VKCREATERENDERPASS2KHR:
    EMIT_DECODED(vkCreateRenderPass2KHR)
  case CommandId::ID_VKCREATEFRAMEBUFFER:
    EMIT_DECODED(vkCreateFramebuffer)
  case CommandId::ID_VKCREATEPIPELINECACHE:
    EMIT_DECODED(vkCreatePipelineCache)
  case CommandId::ID_VKCREATEPIPELINELAYOUT:
    EMIT_DECODED(vkCreatePipelineLayout)
  case CommandId::ID_VKCREATESHADERMODULE:
    EMIT_DECODED(vkCreateShaderModule)
  case CommandId::ID_VKCREATEGRAPHICSPIPELINES: {
    vkCreateGraphicsPipelinesCommand cmd;
    Decode(buf, cmd);
    // pipelineCache is an optional optimization hint, not a dependency.  If the app
    // Destroyed it before the cut (its state was removed), or it otherwise failed to
    // restore, its key no longer resolves in the player handle map -- creating the
    // pipeline against it would crash vkCreateGraphicsPipelinesRunner.  A live cache
    // was already re-created in RestoreState's first pass and is kept; otherwise null
    // it so the pipeline is built without a cache (matching legacy RestorePipelines).
    if (cmd.m_pipelineCache.Key && !m_RestoredThisPass.count(cmd.m_pipelineCache.Key)) {
      cmd.m_pipelineCache.Key = 0;
      cmd.m_pipelineCache.Value = VK_NULL_HANDLE;
    }
    // Workaround for an Intel driver (igvk64) crash inside vkCreateGraphicsPipelines
    // when state-restoring GPL fast-path attempts.  The captured app uses the two-step
    // pattern: try a link with VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT
    // and fall back to a full link with VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT
    // on VK_PIPELINE_COMPILE_REQUIRED.  In the original capture (and in full-stream
    // replay) the driver cache is warmed by the surrounding command stream and the
    // fast-path succeeds.  During subcapture state restore all pipelines are emitted
    // back-to-back; the driver hits a code path inside its GPL fast-path lookup that
    // crashes at offset ~0xA6EE on some create infos (data is spec-valid; verified by
    // ReplayCustomizationLayer::Pre diagnostics).
    //
    // Legacy GITS already removed VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT
    // during state restore for the same reason.  We do the same here, and for GPL link
    // pipelines (link consumes libraries via VkPipelineLibraryCreateInfoKHR) we also
    // set VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT so the driver fully links
    // and properly propagates state (e.g. VkPipelineRenderingCreateInfo) from the
    // libraries rather than relying on the fast-path cache lookup.
    for (uint32_t i = 0; i < cmd.m_createInfoCount.Value; ++i) {
      auto& ci = const_cast<VkGraphicsPipelineCreateInfo&>(cmd.m_pCreateInfos.Value[i]);
      const bool hasFailOnCompile =
          (ci.flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) != 0;
      if (!hasFailOnCompile) {
        continue;
      }
      // Detect GPL link pipeline: not itself a library (no LIBRARY_BIT_KHR) and
      // consumes one or more libraries via VkPipelineLibraryCreateInfoKHR in pNext.
      const bool isLibrary = (ci.flags & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR) != 0;
      bool consumesLibraries = false;
      if (!isLibrary) {
        const auto* node = reinterpret_cast<const VkBaseInStructure*>(ci.pNext);
        while (node) {
          if (node->sType == VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR) {
            const auto& lib = *reinterpret_cast<const VkPipelineLibraryCreateInfoKHR*>(node);
            if (lib.libraryCount > 0) {
              consumesLibraries = true;
              break;
            }
          }
          node = node->pNext;
        }
      }
      const VkPipelineCreateFlags originalFlags = ci.flags;
      ci.flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
      if (consumesLibraries) {
        ci.flags |= VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT;
      }
      LOG_TRACE << "Vulkan subcapture: rewrote vkCreateGraphicsPipelines flags for state restore"
                << " stateKey=" << state->Key << " [" << i << "/" << cmd.m_createInfoCount.Value
                << "] 0x" << std::hex << originalFlags << " -> 0x" << ci.flags << std::dec
                << (consumesLibraries ? " (GPL link)" : " (standalone)");
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateGraphicsPipelinesSerializer(cmd));
    break;
  }
  case CommandId::ID_VKCREATECOMPUTEPIPELINES: {
    vkCreateComputePipelinesCommand cmd;
    Decode(buf, cmd);
    // See vkCreateGraphicsPipelines: null a pipeline cache that is no longer live.
    if (cmd.m_pipelineCache.Key && !m_RestoredThisPass.count(cmd.m_pipelineCache.Key)) {
      cmd.m_pipelineCache.Key = 0;
      cmd.m_pipelineCache.Value = VK_NULL_HANDLE;
    }
    // Same fast-path workaround as vkCreateGraphicsPipelines: strip
    // VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT during state restore
    // so the driver always produces a valid pipeline for the captured key.  Compute
    // pipelines have no GPL libraries, so no LINK_TIME_OPTIMIZATION bit is added.
    for (uint32_t i = 0; i < cmd.m_createInfoCount.Value; ++i) {
      auto& ci = const_cast<VkComputePipelineCreateInfo&>(cmd.m_pCreateInfos.Value[i]);
      if (ci.flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) {
        const VkPipelineCreateFlags originalFlags = ci.flags;
        ci.flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        LOG_TRACE << "Vulkan subcapture: rewrote vkCreateComputePipelines flags for state restore"
                  << " stateKey=" << state->Key << " [" << i << "/" << cmd.m_createInfoCount.Value
                  << "] 0x" << std::hex << originalFlags << " -> 0x" << ci.flags << std::dec;
      }
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateComputePipelinesSerializer(cmd));
    break;
  }
  case CommandId::ID_VKCREATERAYTRACINGPIPELINESKHR: {
    vkCreateRayTracingPipelinesKHRCommand cmd;
    Decode(buf, cmd);
    // See vkCreateGraphicsPipelines: null a pipeline cache that is no longer live.
    if (cmd.m_pipelineCache.Key && !m_RestoredThisPass.count(cmd.m_pipelineCache.Key)) {
      cmd.m_pipelineCache.Key = 0;
      cmd.m_pipelineCache.Value = VK_NULL_HANDLE;
    }
    for (uint32_t i = 0; i < cmd.m_createInfoCount.Value; ++i) {
      auto& ci = const_cast<VkRayTracingPipelineCreateInfoKHR&>(cmd.m_pCreateInfos.Value[i]);
      if (ci.flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) {
        const VkPipelineCreateFlags originalFlags = ci.flags;
        ci.flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        LOG_TRACE
            << "Vulkan subcapture: rewrote vkCreateRayTracingPipelinesKHR flags for state restore"
            << " stateKey=" << state->Key << " [" << i << "/" << cmd.m_createInfoCount.Value
            << "] 0x" << std::hex << originalFlags << " -> 0x" << ci.flags << std::dec;
      }
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateRayTracingPipelinesKHRSerializer(cmd));
    break;
  }
  case CommandId::ID_VKCREATERAYTRACINGPIPELINESNV: {
    vkCreateRayTracingPipelinesNVCommand cmd;
    Decode(buf, cmd);
    // See vkCreateGraphicsPipelines: null a pipeline cache that is no longer live.
    if (cmd.m_pipelineCache.Key && !m_RestoredThisPass.count(cmd.m_pipelineCache.Key)) {
      cmd.m_pipelineCache.Key = 0;
      cmd.m_pipelineCache.Value = VK_NULL_HANDLE;
    }
    for (uint32_t i = 0; i < cmd.m_createInfoCount.Value; ++i) {
      auto& ci = const_cast<VkRayTracingPipelineCreateInfoNV&>(cmd.m_pCreateInfos.Value[i]);
      if (ci.flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) {
        const VkPipelineCreateFlags originalFlags = ci.flags;
        ci.flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        LOG_TRACE
            << "Vulkan subcapture: rewrote vkCreateRayTracingPipelinesNV flags for state restore"
            << " stateKey=" << state->Key << " [" << i << "/" << cmd.m_createInfoCount.Value
            << "] 0x" << std::hex << originalFlags << " -> 0x" << ci.flags << std::dec;
      }
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateRayTracingPipelinesNVSerializer(cmd));
    break;
  }
  case CommandId::ID_VKCREATEDESCRIPTORSETLAYOUT:
    EMIT_DECODED(vkCreateDescriptorSetLayout)
  case CommandId::ID_VKCREATEDESCRIPTORUPDATETEMPLATE:
    EMIT_DECODED(vkCreateDescriptorUpdateTemplate)
  case CommandId::ID_VKCREATEDESCRIPTORUPDATETEMPLATEKHR:
    EMIT_DECODED(vkCreateDescriptorUpdateTemplateKHR)
  case CommandId::ID_VKCREATEDESCRIPTORPOOL: {
    // Size the re-created pool from the observed peak demand, not a flat
    // multiplier.  The batched restore allocation (AllocateDescriptorSetBatchForPool)
    // packs the surviving sets coherently, but that alone is not enough for
    // heavily-churned FREE_DESCRIPTOR_SET pools: the seam between the restored
    // survivors and the recording-range alloc/free history still fragments the
    // driver's free list, so a later vkAllocateDescriptorSets can return
    // OUT_OF_POOL_MEMORY below maxSets.  The needed headroom scales with how hard
    // the pool is used (PeakLiveSets), which a flat percentage cannot express --
    // a small flat value starves busy pools, a large one bloats idle huge pools.
    // Formula: ~2x the peak simultaneously-live set count, never below the app's
    // own maxSets, capped at max(4x original, original + 256) so an idle huge
    // pool stays near original and a busy one cannot push vkCreateDescriptorPool
    // into OUT_OF_DEVICE_MEMORY.  (Core Vulkan defines no explicit device limit on
    // pool maxSets / sizes, so the cap is a bounded-growth + uint32 overflow guard.)
    vkCreateDescriptorPoolCommand cmd;
    Decode(buf, cmd);
    if (cmd.m_pCreateInfo.Value) {
      auto* createInfo = const_cast<VkDescriptorPoolCreateInfo*>(cmd.m_pCreateInfo.Value);
      const uint32_t originalMaxSets = createInfo->maxSets;
      if (originalMaxSets > 0) {
        const uint32_t peak = static_cast<const DescriptorPoolState*>(state)->PeakLiveSets;
        uint64_t want = static_cast<uint64_t>(peak) + std::max<uint64_t>(peak, 64);
        want = std::max<uint64_t>(want, originalMaxSets);
        uint64_t ceiling = std::max<uint64_t>(static_cast<uint64_t>(originalMaxSets) * 4,
                                              static_cast<uint64_t>(originalMaxSets) + 256);
        ceiling = std::min<uint64_t>(ceiling, std::numeric_limits<uint32_t>::max());
        const uint32_t newMaxSets = static_cast<uint32_t>(std::min(want, ceiling));
        createInfo->maxSets = newMaxSets;

        // Scale per-type pool sizes by the same ratio so per-set descriptor
        // density is preserved (round up, clamp to uint32).
        auto* sizes = const_cast<VkDescriptorPoolSize*>(createInfo->pPoolSizes);
        for (uint32_t i = 0; i < createInfo->poolSizeCount && sizes; ++i) {
          const uint64_t scaled =
              (static_cast<uint64_t>(sizes[i].descriptorCount) * newMaxSets + originalMaxSets - 1) /
              originalMaxSets;
          sizes[i].descriptorCount = static_cast<uint32_t>(
              std::min<uint64_t>(scaled, std::numeric_limits<uint32_t>::max()));
        }
      }
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateDescriptorPoolSerializer(cmd));
    break;
  }
  case CommandId::ID_VKALLOCATEDESCRIPTORSETS:
    EMIT_DECODED(vkAllocateDescriptorSets)
  case CommandId::ID_VKCREATESAMPLER:
    EMIT_DECODED(vkCreateSampler)
  case CommandId::ID_VKCREATESAMPLERYCBCRCONVERSION:
    EMIT_DECODED(vkCreateSamplerYcbcrConversion)
  case CommandId::ID_VKCREATESAMPLERYCBCRCONVERSIONKHR:
    EMIT_DECODED(vkCreateSamplerYcbcrConversionKHR)
  case CommandId::ID_VKCREATECOMMANDPOOL:
    EMIT_DECODED(vkCreateCommandPool)
  case CommandId::ID_VKALLOCATECOMMANDBUFFERS:
    EMIT_DECODED(vkAllocateCommandBuffers)
#ifdef VK_USE_PLATFORM_WIN32_KHR
  case CommandId::ID_VKCREATEWIN32SURFACEKHR:
    EMIT_DECODED(vkCreateWin32SurfaceKHR)
#endif
#ifdef VK_USE_PLATFORM_XLIB_KHR
  case CommandId::ID_VKCREATEXLIBSURFACEKHR:
    EMIT_DECODED(vkCreateXlibSurfaceKHR)
#endif
#ifdef VK_USE_PLATFORM_XCB_KHR
  case CommandId::ID_VKCREATEXCBSURFACEKHR:
    EMIT_DECODED(vkCreateXcbSurfaceKHR)
#endif
#ifdef VK_USE_PLATFORM_WAYLAND_KHR
  case CommandId::ID_VKCREATEWAYLANDSURFACEKHR:
    EMIT_DECODED(vkCreateWaylandSurfaceKHR)
#endif
  case CommandId::ID_VKCREATESWAPCHAINKHR:
    EMIT_DECODED(vkCreateSwapchainKHR)
  case CommandId::ID_VKGETSWAPCHAINIMAGESKHR:
    EMIT_DECODED(vkGetSwapchainImagesKHR)
  case CommandId::ID_VKCREATEQUERYPOOL:
    EMIT_DECODED(vkCreateQueryPool)
  case CommandId::ID_VKCREATEACCELERATIONSTRUCTUREKHR:
    EMIT_DECODED(vkCreateAccelerationStructureKHR)
  // No RestoreMicromap special case is needed in RestoreOne's switch: unlike an acceleration
  // structure there is no address query to re-emit, so default: routes it here.
  case CommandId::ID_VKCREATEMICROMAPEXT:
    EMIT_DECODED(vkCreateMicromapEXT)
  case CommandId::ID_VKCREATEACCELERATIONSTRUCTURENV:
    EMIT_DECODED(vkCreateAccelerationStructureNV)
  case CommandId::ID_VKCREATEDEFERREDOPERATIONKHR:
    EMIT_DECODED(vkCreateDeferredOperationKHR)
  case CommandId::ID_VKCREATEVIDEOSESSIONKHR:
    EMIT_DECODED(vkCreateVideoSessionKHR)
  case CommandId::ID_VKCREATEVIDEOSESSIONPARAMETERSKHR:
    EMIT_DECODED(vkCreateVideoSessionParametersKHR)
  case CommandId::ID_VKCREATEEVENT:
    EMIT_DECODED(vkCreateEvent)
  case CommandId::ID_VKCREATEFENCE: {
    vkCreateFenceCommand cmd;
    Decode(buf, cmd);
    // Recreate the fence with the exact signaled state tracked at the cut so
    // that a first recorded vkWaitForFences / vkGetFenceStatus poll behaves as
    // it did originally.  Force the VK_FENCE_CREATE_SIGNALED_BIT to match
    // IsSignaled in BOTH directions: set it when signaled (else the poll hangs),
    // and CLEAR it when not signaled (else a fence whose recorded create-info
    // carried the signaled bit but was reset before the cut would be wrongly
    // restored signaled).  Mirrors legacy vulkanStateRestore.cpp:2164-2169.
    const bool fenceSignaled = static_cast<FenceState*>(state)->IsSignaled;
    if (cmd.m_pCreateInfo.Value) {
      if (fenceSignaled) {
        cmd.m_pCreateInfo.Value->flags |= VK_FENCE_CREATE_SIGNALED_BIT;
      } else {
        cmd.m_pCreateInfo.Value->flags &= ~VK_FENCE_CREATE_SIGNALED_BIT;
      }
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateFenceSerializer(cmd));
    break;
  }
  case CommandId::ID_VKCREATESEMAPHORE: {
    vkCreateSemaphoreCommand cmd;
    Decode(buf, cmd);
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateSemaphoreSerializer(cmd));
    // For timeline semaphores that were signaled beyond their create-time
    // initialValue, emit a host-side vkSignalSemaphore to advance the
    // counter to the value observed at the subcapture point.  Without this,
    // any recording-range vkWaitSemaphores(value=N) where N was produced by
    // a pre-subcapture signal would block forever.
    auto* sem = static_cast<SemaphoreState*>(state);
    const uint64_t timelineValue = sem->LastSignaledValue;
    if (!sem->IsBinary && timelineValue > 0) {
      static VkSemaphore kDummySemaphoreSlot = VK_NULL_HANDLE;
      VkSemaphoreSignalInfo signalInfo{};
      signalInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
      signalInfo.semaphore = kDummySemaphoreSlot; // remapped by player from HandleKeys[0]
      signalInfo.value = timelineValue;

      const auto* devState = GetState<DeviceState>(sem->ParentKey);
      if (devState && devState->HasTimelineSemaphoreKHR) {
        vkSignalSemaphoreKHRCommand signalCmd;
        signalCmd.m_device.Key = sem->ParentKey;
        signalCmd.m_pSignalInfo.Value = &signalInfo;
        signalCmd.m_pSignalInfo.HandleKeys = {sem->Key};
        signalCmd.m_Return.Value = VK_SUCCESS;
        signalCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkSignalSemaphoreKHRSerializer(signalCmd));
      } else {
        vkSignalSemaphoreCommand signalCmd;
        signalCmd.m_device.Key = sem->ParentKey;
        signalCmd.m_pSignalInfo.Value = &signalInfo;
        signalCmd.m_pSignalInfo.HandleKeys = {sem->Key};
        signalCmd.m_Return.Value = VK_SUCCESS;
        signalCmd.m_Key = m_Recorder.CreateStateRestoreKey();
        m_Recorder.Record(vkSignalSemaphoreSerializer(signalCmd));
      }
    }
    break;
  }
  default:
    LOG_WARNING << "Vulkan subcapture: unhandled CommandId "
                << static_cast<uint32_t>(state->CreationCommandId)
                << " for object key=" << state->Key
                << " (nothing emitted; RestoreOne must not mark this object restored)";
    return false;
  }
#undef EMIT_DECODED
  return true;
}

// ---------------------------------------------------------------------------
// Per-type special-case restores
// ---------------------------------------------------------------------------

bool StateTrackingService::RestorePhysicalDevice(ObjectState* state) {
  // The parent VkInstance must already be restored (RestoreOne walks parents
  // first).  If it could not be restored we cannot enumerate.
  if (!state->ParentKey || !m_RestoredThisPass.count(state->ParentKey)) {
    return false;
  }

  // Gather every live PhysicalDeviceState that shares this parent instance.
  // Sort the keys so the synthesized command's HandleKeys are deterministic
  // across runs (helps diff-debugging restore streams).
  std::vector<uint64_t> pdKeys;
  for (const auto& [key, statePtr] : m_States) {
    if (statePtr->CreationCommandId != CommandId::ID_VKENUMERATEPHYSICALDEVICES) {
      continue;
    }
    if (statePtr->Destroyed || statePtr->ParentKey != state->ParentKey) {
      continue;
    }
    pdKeys.push_back(key);
  }
  if (pdKeys.empty()) {
    // Defensive: state we were called for must have appeared in the loop.
    return false;
  }

  // Build a synthetic vkEnumeratePhysicalDevices.  The encoder needs non-null
  // Value pointers for HandleArrayOutputArgument / PointerArgument, but the
  // player allocates fresh storage based on the encoded Size/Keys when it
  // decodes - the values themselves do not flow through.
  uint32_t count = static_cast<uint32_t>(pdKeys.size());
  static VkPhysicalDevice kDummyPDSlot = VK_NULL_HANDLE;

  vkEnumeratePhysicalDevicesCommand cmd;
  cmd.m_Return.Value = VK_SUCCESS;
  cmd.m_instance.Key = state->ParentKey;
  cmd.m_pPhysicalDeviceCount.Value = &count;
  cmd.m_pPhysicalDevices.Value = &kDummyPDSlot;
  cmd.m_pPhysicalDevices.Size = count;
  cmd.m_pPhysicalDevices.Keys = pdKeys;
  cmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkEnumeratePhysicalDevicesSerializer(cmd));

  // Mark every sibling PD as restored so subsequent RestoreOne calls for
  // them short-circuit (idempotency guard at the top of RestoreOne).
  for (uint64_t pdKey : pdKeys) {
    m_RestoredThisPass.insert(pdKey);
  }
  return true;
}

bool StateTrackingService::RestoreAccelerationStructure(ObjectState* state) {
  auto* asState = static_cast<AccelerationStructureState*>(state);
  if (!EmitCreationCommand(state)) {
    return false;
  }

  // Make the capture/replay address explicit in the restored stream. Besides satisfying
  // consumers that expect a queried address, this lets a later subcapture pass populate its
  // DeviceAddressTrackingService and resolve TLAS instance references back to the restored
  // BLAS handles.
  //
  // A zero address means nothing ever asked for one - the usual case for a TLAS, which is
  // reached through a descriptor rather than by address. Emitting the query anyway would only
  // add a call whose recorded return the player overwrites, so skip it.
  if (asState->DeviceAddress == 0) {
    return true;
  }

  VkAccelerationStructureDeviceAddressInfoKHR info{};
  info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
  info.accelerationStructure = reinterpret_cast<VkAccelerationStructureKHR>(0x1ULL); // sentinel

  vkGetAccelerationStructureDeviceAddressKHRCommand addressCmd;
  addressCmd.m_device.Key = state->ParentKey;
  addressCmd.m_pInfo.Value = &info;
  addressCmd.m_pInfo.HandleKeys = {state->Key};
  addressCmd.m_Return.Value = asState->DeviceAddress;
  addressCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkGetAccelerationStructureDeviceAddressKHRSerializer(addressCmd));
  return true;
}

void StateTrackingService::RestoreSurface(ObjectState* state) {
  auto* surf = static_cast<SurfaceState*>(state);
  if (surf->HwndKey != 0) {
    CreateWindowMetaCommand win;
    win.m_DisplayProtocol.Value = surf->Protocol;
    win.m_X.Value = surf->WindowX;
    win.m_Y.Value = surf->WindowY;
    win.m_Width.Value = surf->WindowWidth;
    win.m_Height.Value = surf->WindowHeight;
    win.m_Visible.Value = surf->WindowVisible;
    win.m_Hwnd.Value = surf->HwndKey;
    win.m_Hinstance.Value = surf->HinstanceKey;
    win.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(CreateWindowMetaSerializer(win));
  }

#ifdef VK_USE_PLATFORM_WIN32_KHR
  // The CreationCommandBuffer was stored AFTER ReplayCustomizationLayer::Pre had
  // already substituted hwnd/hinstance with the first-player's runtime values.
  // CreateWindowMetaCommand above registers (HwndKey -> playbackHWND) and
  // (HinstanceKey -> playbackHINSTANCE) in WindowService.  For the second player's
  // ReplayCustomizationLayer::Pre to find those mappings, the hwnd/hinstance in the
  // surface create command must equal HwndKey/HinstanceKey, not the substituted
  // first-player values.  Decode the command, patch the fields, and re-emit.
  if (state->CreationCommandId == CommandId::ID_VKCREATEWIN32SURFACEKHR &&
      !state->CreationCommandBuffer.empty() && surf->HwndKey != 0) {
    // Decode rebases offsets in place; mirror EmitCreationCommand and decode
    // into a scratch copy so CreationCommandBuffer stays pristine.
    std::vector<char> scratch = state->CreationCommandBuffer;
    char* buf = scratch.data();
    vkCreateWin32SurfaceKHRCommand cmd;
    Decode(buf, cmd);
    if (cmd.m_pCreateInfo.Value) {
      cmd.m_pCreateInfo.Value->hwnd = reinterpret_cast<HWND>(surf->HwndKey);
      cmd.m_pCreateInfo.Value->hinstance = reinterpret_cast<HINSTANCE>(surf->HinstanceKey);
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateWin32SurfaceKHRSerializer(cmd));
    return;
  }
#endif

#ifdef VK_USE_PLATFORM_XLIB_KHR
  if (state->CreationCommandId == CommandId::ID_VKCREATEXLIBSURFACEKHR &&
      !state->CreationCommandBuffer.empty() && surf->HwndKey != 0) {
    std::vector<char> scratch = state->CreationCommandBuffer;
    char* buf = scratch.data();
    vkCreateXlibSurfaceKHRCommand cmd;
    Decode(buf, cmd);
    if (cmd.m_pCreateInfo.Value) {
      cmd.m_pCreateInfo.Value->dpy = reinterpret_cast<Display*>(surf->HwndKey);
      cmd.m_pCreateInfo.Value->window = reinterpret_cast<Window>(surf->HinstanceKey);
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateXlibSurfaceKHRSerializer(cmd));
    return;
  }
#endif

#ifdef VK_USE_PLATFORM_XCB_KHR
  if (state->CreationCommandId == CommandId::ID_VKCREATEXCBSURFACEKHR &&
      !state->CreationCommandBuffer.empty() && surf->HwndKey != 0) {
    std::vector<char> scratch = state->CreationCommandBuffer;
    char* buf = scratch.data();
    vkCreateXcbSurfaceKHRCommand cmd;
    Decode(buf, cmd);
    if (cmd.m_pCreateInfo.Value) {
      cmd.m_pCreateInfo.Value->connection = reinterpret_cast<xcb_connection_t*>(surf->HwndKey);
      cmd.m_pCreateInfo.Value->window = static_cast<xcb_window_t>(surf->HinstanceKey);
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateXcbSurfaceKHRSerializer(cmd));
    return;
  }
#endif

#ifdef VK_USE_PLATFORM_WAYLAND_KHR
  if (state->CreationCommandId == CommandId::ID_VKCREATEWAYLANDSURFACEKHR &&
      !state->CreationCommandBuffer.empty() && surf->HwndKey != 0) {
    std::vector<char> scratch = state->CreationCommandBuffer;
    char* buf = scratch.data();
    vkCreateWaylandSurfaceKHRCommand cmd;
    Decode(buf, cmd);
    if (cmd.m_pCreateInfo.Value) {
      cmd.m_pCreateInfo.Value->display = reinterpret_cast<wl_display*>(surf->HwndKey);
      cmd.m_pCreateInfo.Value->surface = reinterpret_cast<wl_surface*>(surf->HinstanceKey);
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateWaylandSurfaceKHRSerializer(cmd));
    return;
  }
#endif

  if (!EmitCreationCommand(state)) {
    LOG_WARNING << "Vulkan subcapture: failed to emit creation command for surface key="
                << state->Key;
  }
}

bool StateTrackingService::RestoreBuffer(ObjectState* state) {
  auto* buf = static_cast<BufferState*>(state);

  if (buf->CreationCommandBuffer.empty()) {
    return false;
  }

  // Emit vkCreateBuffer BEFORE restoring bound memory. For dedicated
  // allocations VkMemoryDedicatedAllocateInfo::buffer references this buffer,
  // so its handle must be registered in HandleMapService before vkAllocateMemory
  // is emitted; otherwise ResolvePNextHandleKeys crashes on the missing key.
  // For non-dedicated allocations the order makes no difference.
  //
  // Like RestoreImage, this does not use the generic EmitCreationCommand: the
  // stored usage is what the application asked for, plus the TRANSFER_SRC the
  // recorder promotes for readback, which for a vertex, index or uniform buffer
  // does not include TRANSFER_DST.  RestoreBufferContents has the second player
  // upload the contents with vkCmdCopyBuffer into this buffer, and that requires
  // the destination to carry VK_BUFFER_USAGE_TRANSFER_DST_BIT
  // (VUID-vkCmdCopyBuffer-dstBuffer-00120).  Excluding such buffers from the
  // content restore instead would drop the contents of nearly every buffer the
  // application does not itself copy into, so promote the bit here exactly as
  // RestoreImage promotes VK_IMAGE_USAGE_TRANSFER_DST_BIT.
  //
  // The recorded vkAllocateMemory covers application usage plus TRANSFER_SRC, so
  // TRANSFER_DST could in principle push vkGetBufferMemoryRequirements past it;
  // state restore runs in the player, so there is no capture-time alternative.
  // No alignment rule is tied to that bit for buffers, and legacy does the same.
  {
    std::vector<char> scratch = buf->CreationCommandBuffer;
    char* raw = scratch.data();
    vkCreateBufferCommand cmd;
    Decode(raw, cmd);
    if (cmd.m_pCreateInfo.Value) {
      AddBufferUsage(*cmd.m_pCreateInfo.Value, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateBufferSerializer(cmd));
  }

  // Mark the buffer key as restored *now*, before recursing into bound memory.
  // For dedicated allocations DeviceMemoryState::DependencyKeys carries this
  // buffer's key (promoted from vkAllocateMemory's pNext HandleKeys), creating
  // a buffer<->memory back-edge.  Without this early insert RestoreOne(memory)
  // would re-enter RestoreOne(buffer) before the unconditional insert at the
  // end of RestoreOne fires, recursing until stack overflow.  The vkCreateBuffer
  // command above has already registered the handle in HandleMapService, so the
  // "restored = handle registered" contract still holds.
  m_RestoredThisPass.insert(state->Key);

  // Sparse buffer - restore the backing allocations.
  // The sparse binds are emitted later by RestoreSparseBufferBinds.
  for (const auto& [offset, range] : buf->SparseRanges) {
    RestoreOne(GetState(range.MemoryKey));
  }

  if (buf->BoundMemoryKey && buf->ParentKey) {
    RestoreOne(GetState(buf->BoundMemoryKey));
    if (!m_RestoredThisPass.count(buf->BoundMemoryKey)) {
      LOG_WARNING << "Vulkan subcapture: skipping buffer memory bind for buffer key=" << buf->Key
                  << " because bound memory key=" << buf->BoundMemoryKey
                  << " could not be restored";
      // The buffer handle IS registered; return true so dependent buffer views
      // are not skipped unnecessarily.
      return true;
    }

    vkBindBufferMemoryCommand bind;
    bind.m_device.Key = buf->ParentKey;
    bind.m_buffer.Key = buf->Key;
    bind.m_memory.Key = buf->BoundMemoryKey;
    bind.m_memoryOffset.Value = buf->MemoryOffset;
    bind.m_Return.Value = VK_SUCCESS;
    bind.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkBindBufferMemorySerializer(bind));
  }

  // Preserve the buffer-address association for nested subcaptures.
  // A sparse buffer is backed by SparseRanges.
  const bool hasBacking = buf->BoundMemoryKey != 0 || !buf->SparseRanges.empty();
  if (hasBacking && (buf->UsageFlags & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)) {
    GITS_ASSERT(buf->DeviceAddress);
    EmitGetBufferDeviceAddress(state->ParentKey, state->Key, buf->DeviceAddress);
  }
  return true;
}

bool StateTrackingService::RestoreVideoSession(ObjectState* stateBase) {
  auto* state = static_cast<VideoSessionState*>(stateBase);

  // Emit vkCreateVideoSessionKHR before restoring bound memory. For dedicated
  // allocations VkMemoryDedicatedAllocateInfo may reference this session, so
  // its handle must be registered in HandleMapService first.
  if (!EmitCreationCommand(stateBase)) {
    return false;
  }

  // Mark as restored early to break the potential circular dependency:
  // video-session memory is typically dedicated, so its VkMemoryDedicatedAllocateInfo
  // carries the session key, creating a session<->memory back-edge.
  m_RestoredThisPass.insert(stateBase->Key);

  if (!state->BindCommandBuffer.empty()) {
    for (uint64_t memKey : state->MemoryKeys) {
      if (!memKey) {
        continue;
      }
      auto* memState = GetState(memKey);
      if (memState) {
        RestoreOne(memState);
      }
    }

    // Re-emit the encoded vkBindVideoSessionMemoryKHR. Decode modifies the
    // buffer in-place (AddPtrs), so work on a copy to keep BindCommandBuffer
    // pristine for any future re-emission.
    std::vector<char> scratch = state->BindCommandBuffer;
    char* buf = scratch.data();
    vkBindVideoSessionMemoryKHRCommand bindCmd;
    Decode(buf, bindCmd);
    bindCmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkBindVideoSessionMemoryKHRSerializer(bindCmd));
  }
  return true;
}

// Shared allocator for every synthetic GITSKey minted for an object that has no real
// captured key of its own (a temporary command buffer, staging buffer/memory, relocated
// acceleration structure, substitute image memory, etc.) and must stay live/registered
// beyond a single create-use-destroy call. Mirrors DirectX's
// StateTrackingService::GetUniqueObjectKey(): draws from SubcaptureRecorder's dedicated
// state-restore *object*-key counter (STATE_RESTORE_KEY_MASK-flagged, independent of the
// *command*-key counter CreateStateRestoreKey() uses), so every caller shares one
// allocator and can never collide with each other, with a real captured object key, or
// (via the mask) with a real captured command key. PrintKey()/PrintGitsObjectKey() render
// these distinctly as "S<n>"/"O(S<n>)" - see printCustom.cpp.
uint64_t StateTrackingService::AllocateSyntheticKey() {
  return m_Recorder.CreateStateRestoreObjectKey();
}

bool StateTrackingService::EmitSubstituteImageMemoryBind(ImageState* img) {
  GITS_ASSERT(m_GpuReadbackHelper);
  if (!img->ParentKey) {
    return false;
  }
  ObjectState* deviceState = GetState(img->ParentKey);
  if (!deviceState || !deviceState->ParentKey) {
    return false;
  }
  const uint64_t deviceKey = img->ParentKey;
  const uint64_t physDevKey = deviceState->ParentKey;

  if (img->CreationCommandBuffer.empty()) {
    return false;
  }
  std::vector<char> scratch = img->CreationCommandBuffer;
  vkCreateImageCommand createCmd;
  Decode(scratch.data(), createCmd);
  if (!createCmd.m_pCreateInfo.Value) {
    return false;
  }
  VkImageCreateInfo imageCi = *createCmd.m_pCreateInfo.Value;
  if (!(imageCi.usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT)) {
    imageCi.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  }

  VkMemoryRequirements req{};
  bool requiresDedicatedAllocation = false;
  if (!m_GpuReadbackHelper->QueryImageRequirements(deviceKey, imageCi, req,
                                                   requiresDedicatedAllocation)) {
    LOG_WARNING << "Vulkan subcapture: substitute image memory bind failed for image key="
                << img->Key << " (could not query memory requirements)";
    return false;
  }
  const uint32_t memType =
      m_GpuReadbackHelper->FindCompatibleMemoryType(physDevKey, req.memoryTypeBits);
  if (memType == UINT32_MAX) {
    LOG_WARNING << "Vulkan subcapture: substitute image memory bind failed for image key="
                << img->Key
                << " (no compatible memory type for memoryTypeBits=" << req.memoryTypeBits << ")";
    return false;
  }

  const uint64_t memKey = AllocateSyntheticKey();
  VkMemoryDedicatedAllocateInfo dedicatedInfo{};
  VkMemoryAllocateInfo mai{};
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.allocationSize = req.size;
  mai.memoryTypeIndex = memType;

  vkAllocateMemoryCommand allocMemCmd;
  allocMemCmd.m_device.Key = deviceKey;
  if (requiresDedicatedAllocation) {
    // VUID-vkBindImageMemory-image-01445: an image whose
    // VkMemoryDedicatedRequirements::requiresDedicatedAllocation is VK_TRUE must be
    // bound to memory allocated with a VkMemoryDedicatedAllocateInfo naming exactly
    // this image. HandleKeys carries the image key first and the (unused) buffer key
    // second, the same [image, buffer] order ResolvePNextHandleKeys expects for
    // VkMemoryDedicatedAllocateInfo (see handleArgumentUpdatersPlayerAuto.cpp.mako);
    // the second player resolves img->Key to this image's handle, already registered
    // in HandleMapService by the vkCreateImage RestoreImage emitted earlier.
    dedicatedInfo.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    mai.pNext = &dedicatedInfo;
    allocMemCmd.m_pAllocateInfo.HandleKeys = {img->Key, 0};
  }
  allocMemCmd.m_pAllocateInfo.Value = &mai;
  allocMemCmd.m_pMemory.Key = memKey;
  allocMemCmd.m_Return.Value = VK_SUCCESS;
  allocMemCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkAllocateMemorySerializer(allocMemCmd));

  vkBindImageMemoryCommand bind;
  bind.m_device.Key = deviceKey;
  bind.m_image.Key = img->Key;
  bind.m_memory.Key = memKey;
  bind.m_memoryOffset.Value = 0;
  bind.m_Return.Value = VK_SUCCESS;
  bind.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkBindImageMemorySerializer(bind));

  LOG_WARNING << "Vulkan subcapture: bound substitute memory key=" << memKey
              << " to image key=" << img->Key
              << " (original bound memory key=" << img->BoundMemoryKey << " could not be restored)";
  return true;
}

bool StateTrackingService::RestoreImage(ObjectState* state) {
  auto* img = static_cast<ImageState*>(state);

  if (img->CreationCommandBuffer.empty()) {
    return false;
  }

  // Same gap as in RestoreBuffer: no vkQueueBindSparse tracking means a sparse
  // image would replay with no memory bound and no content, silently.
  if (img->SparseBinding) {
    FatalSubcaptureError(
        "image key=" + std::to_string(img->Key) +
        " was created with VK_IMAGE_CREATE_SPARSE_BINDING_BIT and is needed by the recording "
        "range, but sparse memory binding is not restored yet, so the image would replay with no "
        "memory and no content");
  }

  // Emit vkCreateImage BEFORE restoring bound memory. For dedicated
  // allocations VkMemoryDedicatedAllocateInfo::image references this image,
  // so its handle must be registered in HandleMapService before vkAllocateMemory
  // is emitted; otherwise ResolvePNextHandleKeys crashes on the missing key.
  // For non-dedicated allocations the order makes no difference.
  //
  // We do NOT call the generic EmitCreationCommand here: the stored
  // vkCreateImage usage reflects what the application requested at recording
  // time, which is typically SAMPLED | COLOR_ATTACHMENT etc. without
  // TRANSFER_DST.  During the second player's state-restore phase,
  // RestoreImageContents emits vkCmdCopyBufferToImage to upload texel data
  // into this image; that copy requires the destination image to have been
  // created with VK_IMAGE_USAGE_TRANSFER_DST_BIT, otherwise validation fires
  // VUID-vkCmdCopyBufferToImage-dstImage-00177 and the copy may behave as a
  // no-op depending on the driver, leaving the image content uninitialised.
  //
  // Mirrors legacy VulkanLegacy/recorder/vulkanStateRestore.cpp line ~734:
  //   imageCreateInfo.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  //
  // The fix must NOT touch the original (first-player) image creation -- only
  // the create command that the SECOND player will run during state restore.
  // Re-emit with TRANSFER_DST, except for incompatible transient attachments.
  //
  // The recorded vkAllocateMemory covers application usage plus TRANSFER_SRC, so
  // TRANSFER_DST can push vkGetImageMemoryRequirements past it -- a real risk for
  // images, where usage feeds tiling and compression choices.  State restore runs
  // in the player, so there is no capture-time alternative.
  //
  // Transient attachments are the exception.  VUID-VkImageCreateInfo-usage-00963: if usage
  // includes VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT, bits other than COLOR_ATTACHMENT,
  // DEPTH_STENCIL_ATTACHMENT and INPUT_ATTACHMENT must not be set.  Promoting TRANSFER_DST
  // would make the re-emitted vkCreateImage itself invalid, and can drop the lazily
  // allocated memory type from memoryTypeBits so that the verbatim vkAllocateMemory no
  // longer satisfies the bind.  Nothing is lost: content restore requires TRANSFER_SRC,
  // which a transient image cannot legally carry either, so it is never a
  // vkCmdCopyBufferToImage destination.  The recorder guards its own TRANSFER_SRC
  // promotion the same way, in CaptureCustomizationLayer::Pre(vkCreateImageCommand&).
  {
    std::vector<char> scratch = img->CreationCommandBuffer;
    char* buf = scratch.data();
    vkCreateImageCommand cmd;
    Decode(buf, cmd);
    if (cmd.m_pCreateInfo.Value &&
        !(cmd.m_pCreateInfo.Value->usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT)) {
      cmd.m_pCreateInfo.Value->usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateImageSerializer(cmd));
  }

  // Mark the image key as restored *now*, before recursing into bound memory.
  // For dedicated allocations DeviceMemoryState::DependencyKeys carries this
  // image's key (promoted from vkAllocateMemory's pNext HandleKeys), creating
  // an image<->memory back-edge.  Without this early insert RestoreOne(memory)
  // would re-enter RestoreOne(image) before the unconditional insert at the
  // end of RestoreOne fires, recursing until stack overflow.  The vkCreateImage
  // command above has already registered the handle in HandleMapService, so the
  // "restored = handle registered" contract still holds.
  m_RestoredThisPass.insert(state->Key);

  if (img->Disjoint) {
    LOG_WARNING << "Vulkan subcapture: skipping image memory bind for disjoint image key="
                << img->Key
                << " (multi-planar plane bindings are not tracked yet; content restore is "
                   "unsupported)";
    // Same reason RestoreImageView skips other unbound images: this image is left
    // with no bound memory at all, so a view created against it would violate
    // VUID-VkImageViewCreateInfo-image-01020.
    img->MemoryBindFailed = true;
    return true;
  }

  if (img->BoundMemoryKey && img->ParentKey) {
    RestoreOne(GetState(img->BoundMemoryKey));
    if (!m_RestoredThisPass.count(img->BoundMemoryKey)) {
      LOG_WARNING << "Vulkan subcapture: skipping image memory bind for image key=" << img->Key
                  << " because bound memory key=" << img->BoundMemoryKey
                  << " could not be restored";
      // Handle restored: vkCreateImage was emitted and the key is already in
      // m_RestoredThisPass (see insert above).  Return true so dependency
      // ordering and other restore paths that only need the handle key do not
      // treat RestoreImage as failed.  Try binding fresh device memory so
      // dependent image views can still be created (VUID-VkImageViewCreateInfo-
      // image-01020) and register handles for trimmed-stream playback.
      // Content restore still skips this image because BoundMemoryKey was not
      // restored; set MemoryBindFailed only if the substitute bind fails.
      if (!EmitSubstituteImageMemoryBind(img)) {
        img->MemoryBindFailed = true;
      }
      return true;
    }

    vkBindImageMemoryCommand bind;
    bind.m_device.Key = img->ParentKey;
    bind.m_image.Key = img->Key;
    bind.m_memory.Key = img->BoundMemoryKey;
    bind.m_memoryOffset.Value = img->MemoryOffset;
    bind.m_Return.Value = VK_SUCCESS;
    bind.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkBindImageMemorySerializer(bind));
  }
  return true;
}

bool StateTrackingService::RestoreImageView(ObjectState* state) {
  auto* iv = static_cast<ImageViewState*>(state);

  if (iv->CreationCommandBuffer.empty()) {
    return false;
  }

  // Explicitly verify that the VkImage this view references has been
  // successfully restored before emitting vkCreateImageView.
  // This is a direct check on ImageViewState::imageKey rather than relying
  // solely on the generic DependencyKeys loop in RestoreOne, which can be
  // bypassed when imageKey is zero (HandleKeys was empty at tracking time).
  if (iv->ImageKey) {
    if (!HasState(iv->ImageKey)) {
      LOG_WARNING << "Vulkan subcapture: skipping image view key=" << iv->Key
                  << " because image key=" << iv->ImageKey << " is no longer tracked";
      return false;
    }
    // Ensure the image itself is restored first (parent-first ordering).
    RestoreOne(GetState(iv->ImageKey));
    if (!m_RestoredThisPass.count(iv->ImageKey)) {
      LOG_WARNING << "Vulkan subcapture: skipping image view key=" << iv->Key
                  << " because image key=" << iv->ImageKey << " could not be restored";
      return false;
    }
    // When substitute binding also failed, the image has no memory and creating
    // a view against it is illegal (VUID-VkImageViewCreateInfo-image-01020).
    auto* imgState = static_cast<ImageState*>(GetState(iv->ImageKey));
    if (imgState && imgState->MemoryBindFailed) {
      LOG_WARNING << "Vulkan subcapture: skipping image view key=" << iv->Key
                  << " because image key=" << iv->ImageKey
                  << " has no bound memory (memory restore failed)";
      return false;
    }
  }

  if (!EmitCreationCommand(state)) {
    return false;
  }
  return true;
}

void StateTrackingService::RestoreSwapchain(ObjectState* state) {
  // Same rationale as RestoreImage: the second player's content restore copies
  // texel data into swapchain images via vkCmdCopyBufferToImage, so the
  // swapchain images must be created with VK_IMAGE_USAGE_TRANSFER_DST_BIT.
  // The application typically requests only COLOR_ATTACHMENT, which makes the
  // restore copy spec-illegal (VUID-vkCmdCopyBufferToImage-dstImage-00177) and
  // a potential no-op depending on the driver.
  //
  // Mirrors legacy VulkanLegacy/recorder/vulkanStateRestore.cpp line ~622:
  //   swapchainCreateInfo.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  //
  // Same memory-requirements caveat as RestoreImage; no capture-time alternative.
  if (!state->CreationCommandBuffer.empty()) {
    std::vector<char> scratch = state->CreationCommandBuffer;
    char* buf = scratch.data();
    vkCreateSwapchainKHRCommand cmd;
    Decode(buf, cmd);
    if (cmd.m_pCreateInfo.Value) {
      cmd.m_pCreateInfo.Value->imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }
    // Handle the oldSwapchain reference.  HandleKeys layout for
    // VkSwapchainCreateInfoKHR is [surface, oldSwapchain].  The original create
    // call passed the swapchain it was retiring; mirror the legacy
    // RestoreSwapchainKHR behaviour (vulkanStateRestore.cpp ~617):
    //   * if that swapchain still exists, keep the reference -- but make sure it
    //     is restored (and thus registered in the player handle map) *before*
    //     this one, otherwise vkCreateSwapchainKHRRunner crashes resolving it;
    //   * if it was Destroyed before the cut, it was never restored, so null the
    //     reference (oldSwapchain is only an optimization hint).
    if (cmd.m_pCreateInfo.HandleKeys.size() > 1) {
      const uint64_t oldSwapchainKey = cmd.m_pCreateInfo.HandleKeys[1];
      if (oldSwapchainKey != 0) {
        if (HasState(oldSwapchainKey)) {
          RestoreOne(GetState(oldSwapchainKey));
        }
        if (!m_RestoredThisPass.count(oldSwapchainKey)) {
          cmd.m_pCreateInfo.HandleKeys[1] = 0;
          if (cmd.m_pCreateInfo.Value) {
            cmd.m_pCreateInfo.Value->oldSwapchain = VK_NULL_HANDLE;
          }
        }
      }
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateSwapchainKHRSerializer(cmd));
  } else {
    LOG_WARNING << "Vulkan subcapture: failed to emit vkCreateSwapchainKHR for swapchain key="
                << state->Key;
    return;
  }

  auto* sc = static_cast<SwapchainState*>(state);
  bool emittedGetImages = false;

  // Always synthesise vkGetSwapchainImagesKHR using ALL keys from sc->ImageKeys.
  // Relying on the stored creation command of an individual image state is
  // unreliable: the app may have called vkGetSwapchainImagesKHR multiple times
  // (e.g. first to query the count, then to retrieve handles), so the command
  // stored in any single image state may only cover a partial subset of the
  // swapchain images.  The synthetic command always covers every key.
  //
  // NOTE: do NOT gate this on TryGetHandle().  At state-restore time the second
  // player has just created the swapchain but image handles are not yet in
  // HandleMapService -- that registration is exactly what this command performs.
  // The m_pSwapchainImages.Value array is an OUTPUT parameter; the runner
  // overwrites it with the real Vulkan results and uses Keys for the mapping, so
  // its initial content is irrelevant.
  if (!sc->ImageKeys.empty()) {
    uint32_t imageCount = static_cast<uint32_t>(sc->ImageKeys.size());
    std::vector<VkImage> dummyHandles(imageCount, VK_NULL_HANDLE);
    vkGetSwapchainImagesKHRCommand cmd;
    cmd.m_Return.Value = VK_SUCCESS;
    cmd.m_device.Key = state->ParentKey;
    cmd.m_swapchain.Key = state->Key;
    cmd.m_pSwapchainImageCount.Value = &imageCount;
    cmd.m_pSwapchainImages.Value = dummyHandles.data();
    cmd.m_pSwapchainImages.Size = imageCount;
    for (uint64_t imgKey : sc->ImageKeys) {
      cmd.m_pSwapchainImages.Keys.push_back(imgKey);
    }
    cmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkGetSwapchainImagesKHRSerializer(cmd));
    emittedGetImages = true;
  }

  // Mark ALL swapchain image keys as restored now that vkGetSwapchainImagesKHR
  // has been emitted.  Do this after the loop (not inside it) so that images
  // whose state appeared before the emitting entry are also marked.
  if (emittedGetImages) {
    for (uint64_t imgKey : sc->ImageKeys) {
      m_RestoredThisPass.insert(imgKey);
    }
  }

  // Re-acquire any images that were acquired but not yet presented at the
  // subcapture boundary.  This mirrors the old-backend RestoreSwapchainKHR
  // (vulkanStateRestore.cpp), which emits one vkAcquireNextImageKHR per index in
  // acquiredImages with a VK_NULL_HANDLE semaphore and fence.  Passing both as
  // null is technically a spec violation (VUID-vkAcquireNextImageKHR-semaphore-
  // 01780), but it is a benign one: the call only rewinds the swapchain's
  // internal acquire index so the recording range's own acquire returns the
  // expected image, and matching legacy keeps the two backends identical.  The
  // re-acquired image arrives in UNDEFINED layout; EmitImageLayoutTransitions
  // (run later in RestoreState) transitions it to the layout tracked at the cut.
  for (uint32_t imageIndex : sc->AcquiredImages) {
    vkAcquireNextImageKHRCommand acquireCmd;
    acquireCmd.m_device.Key = state->ParentKey;
    acquireCmd.m_swapchain.Key = state->Key;
    acquireCmd.m_timeout.Value = 3000000000ULL;
    acquireCmd.m_semaphore.Key = 0;
    acquireCmd.m_fence.Key = 0;
    acquireCmd.m_pImageIndex.Value = &imageIndex;
    acquireCmd.m_Return.Value = VK_SUCCESS;
    acquireCmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkAcquireNextImageKHRSerializer(acquireCmd));
  }
}

void StateTrackingService::RecordPostRestorePresent() {
  for (const auto& [key, ownedState] : std::ranges::reverse_view(m_States)) {
    ObjectState* state = ownedState.get();
    if (state->Destroyed || state->CreationCommandId != CommandId::ID_VKCREATESWAPCHAINKHR ||
        !m_RestoredThisPass.count(state->Key)) {
      continue;
    }
    auto* sc = static_cast<SwapchainState*>(state);
    // Images the application holds at the cut are re-acquired by RestoreSwapchain; one more
    // acquire could exceed the swapchain's acquire limit and block.
    if (sc->Retired || sc->ImageKeys.empty() || !sc->AcquiredImages.empty() ||
        sc->PresentQueueKey == 0 || !m_RestoredThisPass.count(sc->PresentQueueKey)) {
      continue;
    }

    // Present the image before the range's first acquire: a driver that hands out images in
    // presentation order then returns the recorded index, so the player needs no extra presents
    // to match it. Without analysis results, the last image presented before the cut is used.
    const uint32_t imageCount = static_cast<uint32_t>(sc->ImageKeys.size());
    const std::optional<uint32_t> firstAcquired =
        m_AnalyzerResults ? m_AnalyzerResults->GetFirstAcquiredImage(sc->Key) : std::nullopt;
    uint32_t imageIndex = 0;
    if (firstAcquired && *firstAcquired < imageCount) {
      imageIndex = (*firstAcquired + imageCount - 1) % imageCount;
    } else if (sc->LastPresentedImage < imageCount) {
      imageIndex = sc->LastPresentedImage;
    }

    // The present has no wait semaphore, so the acquire signals a temporary fence that is waited
    // on before the present. The image is not acquired at the cut, so EmitImageLayoutTransitions
    // left it in PRESENT_SRC_KHR.
    const uint64_t fenceKey = AllocateSyntheticKey();
    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    vkCreateFenceCommand createFenceCmd;
    createFenceCmd.m_device.Key = sc->ParentKey;
    createFenceCmd.m_pCreateInfo.Value = &fenceInfo;
    createFenceCmd.m_pFence.Key = fenceKey;
    createFenceCmd.m_Return.Value = VK_SUCCESS;
    createFenceCmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkCreateFenceSerializer(createFenceCmd));

    vkAcquireNextImageKHRCommand acquireCmd;
    acquireCmd.m_device.Key = sc->ParentKey;
    acquireCmd.m_swapchain.Key = sc->Key;
    acquireCmd.m_timeout.Value = 3000000000ULL;
    acquireCmd.m_semaphore.Key = 0;
    acquireCmd.m_fence.Key = fenceKey;
    acquireCmd.m_pImageIndex.Value = &imageIndex;
    acquireCmd.m_Return.Value = VK_SUCCESS;
    acquireCmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkAcquireNextImageKHRSerializer(acquireCmd));

    static VkFence kDummyFenceSlot = VK_NULL_HANDLE;
    vkWaitForFencesCommand waitCmd;
    waitCmd.m_device.Key = sc->ParentKey;
    waitCmd.m_fenceCount.Value = 1;
    waitCmd.m_pFences.Value = &kDummyFenceSlot;
    waitCmd.m_pFences.Size = 1;
    waitCmd.m_pFences.Keys = {fenceKey};
    waitCmd.m_waitAll.Value = VK_TRUE;
    waitCmd.m_timeout.Value = 3000000000ULL;
    waitCmd.m_Return.Value = VK_SUCCESS;
    waitCmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkWaitForFencesSerializer(waitCmd));

    vkDestroyFenceCommand destroyFenceCmd;
    destroyFenceCmd.m_device.Key = sc->ParentKey;
    destroyFenceCmd.m_fence.Key = fenceKey;
    destroyFenceCmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkDestroyFenceSerializer(destroyFenceCmd));

    // pSwapchains must be non-null so that the player remaps the swapchain from HandleKeys.
    static const VkSwapchainKHR kDummySwapchainSlot = VK_NULL_HANDLE;
    VkPresentInfoKHR presentInfo{};
    presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    presentInfo.swapchainCount = 1;
    presentInfo.pSwapchains = &kDummySwapchainSlot;
    presentInfo.pImageIndices = &imageIndex;

    vkQueuePresentKHRCommand presentCmd;
    presentCmd.m_queue.Key = sc->PresentQueueKey;
    presentCmd.m_pPresentInfo.Value = &presentInfo;
    presentCmd.m_pPresentInfo.HandleKeys.push_back(sc->Key);
    presentCmd.m_Return.Value = VK_SUCCESS;
    presentCmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkQueuePresentKHRSerializer(presentCmd));
    return;
  }
  LOG_WARNING << "Vulkan subcapture: no restored swapchain to present after state restore; "
                 "the subcapture has no frame 0";
}

bool StateTrackingService::RestoreDescriptorSets(ObjectState* state) {
  auto* ds = static_cast<DescriptorSetState*>(state);

  if (state->CreationCommandBuffer.empty()) {
    LOG_WARNING << "Vulkan subcapture: skipping descriptor set key=" << ds->Key
                << " because CreationCommandBuffer is empty (vkAllocateDescriptorSets blob was "
                   "never stored)";
    return false;
  }

  if (ds->PoolKey) {
    RestoreOne(GetState(ds->PoolKey));
    if (!m_RestoredThisPass.count(ds->PoolKey)) {
      LOG_WARNING << "Vulkan subcapture: skipping descriptor set key=" << ds->Key
                  << " because descriptor pool key=" << ds->PoolKey << " could not be restored";
      return false;
    }
  }

  // Allocation step (emitted once per set).  pNext-free sets are allocated in a
  // single batched vkAllocateDescriptorSets per pool; sets that carried a pNext
  // chain are allocated individually from their stored single-set blob.
  if (!m_DescriptorSetsAllocated.count(ds->Key)) {
    if (ds->HasAllocPNext || ds->PoolKey == 0) {
      if (!EmitCreationCommand(state)) {
        LOG_WARNING << "Vulkan subcapture: skipping descriptor set key=" << ds->Key
                    << " because EmitCreationCommand failed (likely a missing dependency such as "
                       "VkDescriptorSetLayout key="
                    << (ds->DependencyKeys.empty() ? 0 : ds->DependencyKeys.front()) << ")";
        return false;
      }
      m_DescriptorSetsAllocated.insert(ds->Key);
    } else {
      AllocateDescriptorSetBatchForPool(ds->PoolKey);
      if (!m_DescriptorSetsAllocated.count(ds->Key)) {
        LOG_WARNING << "Vulkan subcapture: skipping descriptor set key=" << ds->Key
                    << " because its batched allocation failed (likely a missing "
                       "VkDescriptorSetLayout key="
                    << ds->LayoutKey << ")";
        return false;
      }
    }
  }

  // Re-emit all tracked descriptor writes / copies / template updates for
  // this set so the second player ends up with the same binding state.  Done
  // per set in normal object order so the writes appear after the buffers /
  // images they reference have been re-created in the restore stream.
  m_DescriptorSetUpdateService.RestoreUpdates(ds->Key, m_Recorder, *this);
  return true;
}

void StateTrackingService::AllocateDescriptorSetBatchForPool(uint64_t poolKey) {
  ObjectState* poolState = GetState(poolKey);
  if (!poolState) {
    return;
  }
  const uint64_t deviceKey = poolState->ParentKey;

  // Collect every live, pNext-free, not-yet-allocated set of this pool whose
  // layout can be restored.  Sets whose layout is gone are skipped (left out of
  // m_DescriptorSetsAllocated so the caller reports the failure for that set).
  std::vector<uint64_t> setKeys;
  std::vector<uint64_t> layoutKeys;
  for (auto& [_, statePtr] : m_States) {
    ObjectState* s = statePtr.get();
    if (s->Destroyed || s->CreationCommandId != CommandId::ID_VKALLOCATEDESCRIPTORSETS) {
      continue;
    }
    auto* ds = static_cast<DescriptorSetState*>(s);
    if (ds->PoolKey != poolKey || ds->HasAllocPNext) {
      continue;
    }
    if (m_DescriptorSetsAllocated.count(ds->Key) || ds->CreationCommandBuffer.empty()) {
      continue;
    }
    if (ds->LayoutKey) {
      RestoreOne(GetState(ds->LayoutKey));
      if (!m_RestoredThisPass.count(ds->LayoutKey)) {
        LOG_WARNING << "Vulkan subcapture: omitting descriptor set key=" << ds->Key
                    << " from batch because VkDescriptorSetLayout key=" << ds->LayoutKey
                    << " could not be restored";
        continue;
      }
    }
    setKeys.push_back(ds->Key);
    layoutKeys.push_back(ds->LayoutKey);
  }
  if (setKeys.empty()) {
    return;
  }

  // Build one vkAllocateDescriptorSets for the whole group.  Handle resolution
  // is driven entirely by HandleKeys ([0]=pool, [1+i]=pSetLayouts[i]) and the
  // output Keys; the Value handles are placeholders overwritten by the player.
  const uint32_t count = static_cast<uint32_t>(setKeys.size());
  std::vector<VkDescriptorSetLayout> layouts(count, VK_NULL_HANDLE);
  std::vector<VkDescriptorSet> outSets(count, VK_NULL_HANDLE);

  VkDescriptorSetAllocateInfo allocInfo{};
  allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  allocInfo.pNext = nullptr;
  allocInfo.descriptorPool = VK_NULL_HANDLE; // remapped from HandleKeys[0]
  allocInfo.descriptorSetCount = count;
  allocInfo.pSetLayouts = layouts.data();

  vkAllocateDescriptorSetsCommand cmd;
  cmd.m_device.Key = deviceKey;
  cmd.m_pAllocateInfo.Value = &allocInfo;
  cmd.m_pAllocateInfo.HandleKeys.reserve(count + 1);
  cmd.m_pAllocateInfo.HandleKeys.push_back(poolKey);
  for (uint64_t layoutKey : layoutKeys) {
    cmd.m_pAllocateInfo.HandleKeys.push_back(layoutKey);
  }
  cmd.m_pDescriptorSets.Value = outSets.data();
  cmd.m_pDescriptorSets.Size = count;
  cmd.m_pDescriptorSets.Keys = setKeys;
  cmd.m_Return.Value = VK_SUCCESS;
  cmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkAllocateDescriptorSetsSerializer(cmd));

  for (uint64_t setKey : setKeys) {
    m_DescriptorSetsAllocated.insert(setKey);
  }
}

StateTrackingService::CommandBufferRestoreOutcome StateTrackingService::RestoreCommandBuffers(
    ObjectState* state) {
  auto* cb = static_cast<CommandBufferState*>(state);

  // Matches legacy RestoreCommandBuffers pre-checks (vulkanStateRestore.cpp): omit
  // this CB entirely when its pool is gone or unrestorable; no allocation emitted.
  if (cb->PoolKey) {
    ObjectState* poolState = GetState(cb->PoolKey);
    if (!poolState) {
      LOG_WARNING << "Vulkan subcapture: omitting restore of VkCommandBuffer key=" << cb->Key
                  << " because VkCommandPool key=" << cb->PoolKey << " is no longer tracked";
      return CommandBufferRestoreOutcome::FailedNoAllocation;
    }
    RestoreOne(poolState);
    if (!m_RestoredThisPass.count(cb->PoolKey)) {
      LOG_WARNING << "Vulkan subcapture: omitting restore of VkCommandBuffer key=" << cb->Key
                  << " because VkCommandPool key=" << cb->PoolKey << " could not be restored";
      return CommandBufferRestoreOutcome::FailedNoAllocation;
    }
  }

  if (!EmitCreationCommand(state)) {
    LOG_WARNING << "Vulkan subcapture: omitting restore of VkCommandBuffer key=" << cb->Key
                << " because vkAllocateCommandBuffers could not be emitted";
    return CommandBufferRestoreOutcome::FailedNoAllocation;
  }

  // Legacy backend omits vkBegin + recorded tokens when bound buffers / images /
  // descriptor sets / pipelines / framebuffers / secondary CBs are missing.
  // DependencyKeys aggregates vkCmd* references from SubcaptureLayer; if any
  // dep cannot be restored, skip recorded-command replay only (allocation stands).
  //
  // vkCmdExecuteCommands only registers secondary VkCommandBuffer handles; if a
  // secondary skipped replay due to unrestorable deps, this CB cannot replay either.
  for (uint64_t dep : cb->DependencyKeys) {
    if (!dep) {
      continue;
    }
    if (!HasState(dep) || IsChainRetainedOnly(GetState(dep))) {
      LOG_WARNING << "Vulkan subcapture: omitting restore of VkCommandBuffer key=" << cb->Key
                  << " because referenced object key=" << dep << " is no longer tracked";
      return CommandBufferRestoreOutcome::AllocationOkRecordingReplaySkipped;
    }
    RestoreOne(GetState(dep));
    if (!m_RestoredThisPass.count(dep)) {
      LOG_WARNING << "Vulkan subcapture: omitting restore of VkCommandBuffer key=" << cb->Key
                  << " because referenced object key=" << dep << " could not be restored";
      return CommandBufferRestoreOutcome::AllocationOkRecordingReplaySkipped;
    }
    if (m_CommandBuffersRecordingReplaySkipped.count(dep)) {
      LOG_WARNING << "Vulkan subcapture: omitting restore of VkCommandBuffer key=" << cb->Key
                  << " because referenced VkCommandBuffer key=" << dep
                  << " did not replay its recording";
      return CommandBufferRestoreOutcome::AllocationOkRecordingReplaySkipped;
    }
  }

  if (!cb->BeginCommandBuffer.empty()) {
    // Re-emit vkBeginCommandBuffer and every recorded vkCmd*.
    EmitRawCommand(CommandId::ID_VKBEGINCOMMANDBUFFER, cb->BeginCommandBuffer);
    for (size_t i = 0; i < cb->RecordedCommands.size(); ++i) {
      EmitRawCommand(cb->RecordedCommandIds[i], cb->RecordedCommands[i]);
    }
    // If the CB was in executable state (ended but not reset), close it again
    // so the second player has it in the same executable state.
    if (cb->IsExecutable && !cb->EndCommandBuffer.empty()) {
      EmitRawCommand(CommandId::ID_VKENDCOMMANDBUFFER, cb->EndCommandBuffer);
    }
  }

  return CommandBufferRestoreOutcome::AllocationOkFullRecordingReplay;
}

void StateTrackingService::RestoreMappedMemory(ObjectState* state) {
  auto* mem = static_cast<DeviceMemoryState*>(state);

  const bool hasDirtyData =
      !mem->ShadowBuffer.empty() && mem->ShadowDirtyEnd > mem->ShadowDirtyBegin;

  if (!hasDirtyData && !mem->IsMapped) {
    return;
  }

  // Decide which mapping parameters to use for the data-write phase.
  //
  // region.Offset in MappedDataMetaCommand is RELATIVE to the mapped-range
  // start (i.e. region.Offset = allocationOffset - MappingOffset).  The
  // player writes at:  mappedPtr + region.Offset  ?  allocation byte
  //                     MappingOffset + region.Offset.
  //
  // To land at the correct allocation byte we therefore need:
  //   region.Offset = ShadowDirtyBegin - mapOffset.
  //
  // The current app mapping [MappingOffset, MappingOffset+MappingSize) can be
  // reused when it fully covers [ShadowDirtyBegin, ShadowDirtyEnd), which
  // avoids an extra unmap/remap cycle in the common case.
  // When it doesn't cover the dirty range (e.g. dirty bytes were written
  // during an earlier mapping that has since been replaced), we fall back to
  // offset=0 / VK_WHOLE_SIZE which always covers everything.

  const bool currentMappingCoversData =
      mem->IsMapped && hasDirtyData && mem->MappingOffset <= mem->ShadowDirtyBegin &&
      (mem->MappingSize == VK_WHOLE_SIZE ||
       mem->MappingOffset + mem->MappingSize >= mem->ShadowDirtyEnd);

  const bool descriptorHeapMap = false;
  // A descriptor heap mapping is re-created with its own command after the data is written.
  const bool useBroaderMapping = hasDirtyData && (!currentMappingCoversData || descriptorHeapMap);

  const VkDeviceSize mapOffset = useBroaderMapping ? 0 : mem->MappingOffset;
  const VkDeviceSize mapSize = useBroaderMapping ? VK_WHOLE_SIZE : mem->MappingSize;
  const VkMemoryMapFlags mapFlags = useBroaderMapping ? 0 : mem->MappingFlags;

  if (hasDirtyData) {
    {
      vkMapMemoryCommand map;
      map.m_device.Key = mem->ParentKey;
      map.m_memory.Key = mem->Key;
      map.m_offset.Value = mapOffset;
      map.m_size.Value = mapSize;
      map.m_flags.Value = mapFlags;
      map.m_Return.Value = VK_SUCCESS;
      map.m_Key = m_Recorder.CreateStateRestoreKey();
      m_Recorder.Record(vkMapMemorySerializer(map));
    }

    {
      MappedDataMetaCommand mdc;
      mdc.m_Device.Key = mem->ParentKey;
      mdc.m_Memory.Key = mem->Key;
      MemoryRegions::Region region;
      // region.Offset must be relative to the mapped-range start so the player
      // writes to the correct allocation byte: mapOffset + region.Offset = ShadowDirtyBegin.
      region.Offset = mem->ShadowDirtyBegin - mapOffset;
      region.Size = mem->ShadowDirtyEnd - mem->ShadowDirtyBegin;
      region.Data = const_cast<char*>(
          reinterpret_cast<const char*>(mem->ShadowBuffer.data() + mem->ShadowDirtyBegin));
      mdc.m_Regions.Regions.push_back(region);
      mdc.m_Regions.Size = 1;
      mdc.m_Key = m_Recorder.CreateStateRestoreKey();
      m_Recorder.Record(MappedDataMetaSerializer(mdc));
    }

    // Unmap when: memory should be unmapped at the capture boundary,
    // OR we used a broader mapping that differs from the original.
    if (!mem->IsMapped || useBroaderMapping) {
      vkUnmapMemoryCommand unmap;
      unmap.m_device.Key = mem->ParentKey;
      unmap.m_memory.Key = mem->Key;
      unmap.m_Key = m_Recorder.CreateStateRestoreKey();
      m_Recorder.Record(vkUnmapMemorySerializer(unmap));
    }
  }

  // Restore the original mapping state when:
  // (a) memory is mapped AND we had to use a broader mapping for writing, OR
  // (b) memory is mapped AND there was no dirty data (mapping state still needs restoring).
  if (mem->IsMapped && (useBroaderMapping || !hasDirtyData)) {
    vkMapMemoryCommand map;
    map.m_device.Key = mem->ParentKey;
    map.m_memory.Key = mem->Key;
    map.m_offset.Value = mem->MappingOffset;
    map.m_size.Value = mem->MappingSize;
    map.m_flags.Value = mem->MappingFlags;
    map.m_Return.Value = VK_SUCCESS;
    map.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkMapMemorySerializer(map));
  }
}

// ---------------------------------------------------------------------------
// RestoreBufferContents / RestoreImageContents
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Content restore is streamed to the player as a compact manifest
// (RestoreContentManifest) plus exactly one RestoreContentData token per
// manifest entry (a zero-length region when a resource's readback failed).
// All transient staging objects (buffers, memory, command buffers, fences)
// live on the player side (RestoreContentService), which sizes them from live
// device memory and batches the uploads, flushing and tearing down once it has
// consumed manifest-many data tokens.  Nothing staging-related is written into
// the stream, and the recorder streams the readback bytes one resource at a
// time so peak host memory stays bounded to a single resource.
// ---------------------------------------------------------------------------

// Temporary staging resources created for content restore (staging buffer/memory, the
// one-shot command buffer) and for EmitImageLayoutTransitions/RestoreQueryPools' per-batch
// command buffers no longer use fixed sentinel constants here. Each call site mints its
// own kStagingBufKey/kStagingMemKey/kContentCBKey/kTempCBKey locally via
// AllocateSyntheticKey() (member functions) or recorder.CreateStateRestoreObjectKey()
// (the free functions below, which only have a SubcaptureRecorder& to work with) - see
// AllocateSyntheticKey()'s definition for why one shared, monotonically-increasing
// counter across every caller in this file is required (a fixed or independently-based
// value here previously aliased another user's - see git history) and why that counter
// also makes these keys print distinctly from real captured keys in the trace log.

// Defined below, next to EmitCaptureReplayBufferCreate. Declared here so the
// serialize/deserialize path can build its staging buffer the same way.
static VkBufferCreateInfo MakeCaptureReplayBufferCreateInfo(
    VkDeviceSize size,
    VkBufferUsageFlags usage,
    const VkBufferOpaqueCaptureAddressCreateInfo* opaqueAddrCI);

// ---------------------------------------------------------------------------
// Content-restore policy
//
// Images/textures: ALWAYS restored via GPU readback + staging upload,
// regardless of the bound memory's host-visibility.  An OPTIMAL-tiled image has
// an opaque, vendor-specific memory layout, so raw host bytes (the CPU shadow /
// mapped-memory path) cannot reconstruct it -- only vkCmdCopyBufferToImage can.
// GPU-written content is also invisible to the CPU-write tracker, so a GPU copy
// is the only mechanism that restores image contents correctly.
//
// Buffers: ALWAYS restored via GPU readback + staging upload, PLUS a guarded
// "compare-and-skip" optimization for HOST_VISIBLE buffers.  The CPU shadow
// (RestoreMappedMemory) restores host-visible memory on replay with a cheap host
// memcpy and NO GPU copy.  When that shadow already holds the exact live content
// of a buffer, streaming the readback bytes and issuing a player-side
// vkCmdCopyBuffer is pure waste, so we skip it (emit a zero-length content token)
// and let the mapped-memory restore cover the buffer.
//
// Compare-and-skip is only correct when BOTH hold (any uncertainty -> copy):
//   (1) COVERAGE: the buffer's entire bound range
//       [MemoryOffset, MemoryOffset+BufferSize) lies inside the single
//       contiguous dirty interval [ShadowDirtyBegin, ShadowDirtyEnd) that
//       RestoreMappedMemory emits.  Bytes outside that interval are NOT written
//       by the mapped-memory restore (freshly allocated memory is undefined), so
//       equality alone is insufficient.
//   (2) EQUALITY: the shadow bytes for that range match the live GPU readback
//       byte-for-byte.
// If the GPU wrote content the CPU tracker never saw (e.g. ReBAR
// DEVICE_LOCAL|HOST_VISIBLE render targets), equality fails and the buffer is
// copied.  Device-local buffers are never host-visible/shadowed, so they always
// copy.
// ---------------------------------------------------------------------------

namespace {

// Returns true when the CPU shadow of `mem` fully covers `buf`'s entire bound
// range and its bytes match the live GPU readback `data` exactly.  See the
// coverage + equality rules documented above; callers MUST fall back to a GPU
// copy whenever this returns false (conservative, always-correct default).
bool ShadowFullyCoversAndMatches(const BufferState& buf,
                                 const DeviceMemoryState& mem,
                                 const std::vector<uint8_t>& data) {
  // A shadow must exist to rely on the mapped-memory restore.
  if (mem.ShadowBuffer.empty()) {
    return false;
  }
  // The readback must have produced exactly the buffer's bytes.
  if (data.size() != static_cast<size_t>(buf.BufferSize)) {
    return false;
  }
  const VkDeviceSize begin = buf.MemoryOffset;
  const VkDeviceSize end = buf.MemoryOffset + buf.BufferSize;
  // Overflow / out-of-range guard against the shadow storage.
  if (end < begin || end > static_cast<VkDeviceSize>(mem.ShadowBuffer.size())) {
    return false;
  }
  // (1) COVERAGE: whole bound range inside [ShadowDirtyBegin, ShadowDirtyEnd).
  if (mem.ShadowDirtyEnd <= mem.ShadowDirtyBegin || begin < mem.ShadowDirtyBegin ||
      end > mem.ShadowDirtyEnd) {
    return false;
  }
  // (2) EQUALITY: shadow bytes for the range match the live readback.
  return std::memcmp(data.data(), mem.ShadowBuffer.data() + static_cast<size_t>(begin),
                     static_cast<size_t>(buf.BufferSize)) == 0;
}

} // namespace

static void EmitStagingUploadAndCopyBuffer(SubcaptureRecorder& recorder,
                                           uint64_t deviceKey,
                                           uint64_t queueKey,
                                           uint64_t commandPoolKey,
                                           uint64_t dstBufKey,
                                           VkDeviceSize dstOffset,
                                           VkDeviceSize bufSize,
                                           VkDeviceSize stagingAllocationSize,
                                           uint32_t stagingMemTypeIndex,
                                           const std::vector<uint8_t>& data) {
  // Fresh, unique keys for this call's staging buffer/memory/CB - see the comment
  // above this function's forward declarations for why these are minted per-call
  // instead of reused from fixed sentinel constants.
  const uint64_t kStagingBufKey = recorder.CreateStateRestoreObjectKey();
  const uint64_t kStagingMemKey = recorder.CreateStateRestoreObjectKey();
  const uint64_t kContentCBKey = recorder.CreateStateRestoreObjectKey();

  // --- Create staging buffer ---
  // bci.size is the buffer's logical length. The memory allocated must be >= the
  // requirements-reported size (alignment-rounded), passed in as stagingAllocationSize.
  VkBufferCreateInfo bci{};
  bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bci.size = bufSize;
  bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

  vkCreateBufferCommand createBufCmd;
  createBufCmd.m_device.Key = deviceKey;
  createBufCmd.m_pCreateInfo.Value = &bci;
  createBufCmd.m_pBuffer.Key = kStagingBufKey;
  createBufCmd.m_Return.Value = VK_SUCCESS;
  createBufCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkCreateBufferSerializer(createBufCmd));

  VkMemoryAllocateInfo mai{};
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.allocationSize = stagingAllocationSize;
  mai.memoryTypeIndex = stagingMemTypeIndex;

  vkAllocateMemoryCommand allocMemCmd;
  allocMemCmd.m_device.Key = deviceKey;
  allocMemCmd.m_pAllocateInfo.Value = &mai;
  allocMemCmd.m_pMemory.Key = kStagingMemKey;
  allocMemCmd.m_Return.Value = VK_SUCCESS;
  allocMemCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkAllocateMemorySerializer(allocMemCmd));

  vkBindBufferMemoryCommand bindCmd;
  bindCmd.m_device.Key = deviceKey;
  bindCmd.m_buffer.Key = kStagingBufKey;
  bindCmd.m_memory.Key = kStagingMemKey;
  bindCmd.m_memoryOffset.Value = 0;
  bindCmd.m_Return.Value = VK_SUCCESS;
  bindCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkBindBufferMemorySerializer(bindCmd));

  // --- Upload data into staging via map + MappedDataMetaCommand ---
  vkMapMemoryCommand mapCmd;
  mapCmd.m_device.Key = deviceKey;
  mapCmd.m_memory.Key = kStagingMemKey;
  mapCmd.m_offset.Value = 0;
  mapCmd.m_size.Value = VK_WHOLE_SIZE;
  mapCmd.m_flags.Value = 0;
  mapCmd.m_Return.Value = VK_SUCCESS;
  mapCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkMapMemorySerializer(mapCmd));

  MappedDataMetaCommand mdc;
  mdc.m_Device.Key = deviceKey;
  mdc.m_Memory.Key = kStagingMemKey;
  MemoryRegions::Region region;
  region.Offset = 0;
  region.Size = bufSize;
  region.Data = const_cast<char*>(reinterpret_cast<const char*>(data.data()));
  mdc.m_Regions.Regions.push_back(region);
  mdc.m_Regions.Size = 1;
  mdc.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(MappedDataMetaSerializer(mdc));

  vkUnmapMemoryCommand unmapCmd;
  unmapCmd.m_device.Key = deviceKey;
  unmapCmd.m_memory.Key = kStagingMemKey;
  unmapCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkUnmapMemorySerializer(unmapCmd));

  // --- Allocate one-shot CB and issue copy ---
  VkCommandBufferAllocateInfo cbai{};
  cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cbai.commandBufferCount = 1;
  cbai.commandPool = reinterpret_cast<VkCommandPool>(0x1ULL); // sentinel

  static VkCommandBuffer kDummyCB = VK_NULL_HANDLE;
  vkAllocateCommandBuffersCommand allocCBCmd;
  allocCBCmd.m_device.Key = deviceKey;
  allocCBCmd.m_pAllocateInfo.Value = &cbai;
  allocCBCmd.m_pAllocateInfo.HandleKeys = {commandPoolKey};
  allocCBCmd.m_pCommandBuffers.Value = &kDummyCB;
  allocCBCmd.m_pCommandBuffers.Size = 1;
  allocCBCmd.m_pCommandBuffers.Keys = {kContentCBKey};
  allocCBCmd.m_Return.Value = VK_SUCCESS;
  allocCBCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkAllocateCommandBuffersSerializer(allocCBCmd));

  VkCommandBufferBeginInfo cbbi{};
  cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBufferCommand beginCBCmd;
  beginCBCmd.m_commandBuffer.Key = kContentCBKey;
  beginCBCmd.m_pBeginInfo.Value = &cbbi;
  beginCBCmd.m_Return.Value = VK_SUCCESS;
  beginCBCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkBeginCommandBufferSerializer(beginCBCmd));

  // Barrier: staging TRANSFER_SRC → dstBuf TRANSFER_DST
  VkBufferMemoryBarrier barriers[2]{};
  barriers[0].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
  barriers[0].srcAccessMask = 0;
  barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barriers[0].buffer = reinterpret_cast<VkBuffer>(0x1ULL); // sentinel
  barriers[0].size = VK_WHOLE_SIZE;
  barriers[1] = barriers[0];
  barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  barriers[1].buffer = reinterpret_cast<VkBuffer>(0x2ULL); // sentinel

  vkCmdPipelineBarrierCommand preBarrierCmd;
  preBarrierCmd.m_commandBuffer.Key = kContentCBKey;
  preBarrierCmd.m_srcStageMask.Value = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
  preBarrierCmd.m_dstStageMask.Value = VK_PIPELINE_STAGE_TRANSFER_BIT;
  preBarrierCmd.m_dependencyFlags.Value = 0;
  preBarrierCmd.m_memoryBarrierCount.Value = 0;
  preBarrierCmd.m_bufferMemoryBarrierCount.Value = 2;
  preBarrierCmd.m_pBufferMemoryBarriers.Value = barriers;
  preBarrierCmd.m_pBufferMemoryBarriers.Size = 2;
  preBarrierCmd.m_pBufferMemoryBarriers.HandleKeys = {dstBufKey, kStagingBufKey};
  preBarrierCmd.m_imageMemoryBarrierCount.Value = 0;
  preBarrierCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkCmdPipelineBarrierSerializer(preBarrierCmd));

  VkBufferCopy copyRegion{0, dstOffset, bufSize};

  vkCmdCopyBufferCommand copyCmd;
  copyCmd.m_commandBuffer.Key = kContentCBKey;
  copyCmd.m_srcBuffer.Key = kStagingBufKey;
  copyCmd.m_dstBuffer.Key = dstBufKey;
  copyCmd.m_regionCount.Value = 1;
  copyCmd.m_pRegions.Value = &copyRegion;
  copyCmd.m_pRegions.Size = 1;
  copyCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkCmdCopyBufferSerializer(copyCmd));

  // Post-barrier: TRANSFER_DST → MEMORY_READ|WRITE (generic)
  barriers[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barriers[0].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  preBarrierCmd.m_srcStageMask.Value = VK_PIPELINE_STAGE_TRANSFER_BIT;
  preBarrierCmd.m_dstStageMask.Value = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  preBarrierCmd.m_bufferMemoryBarrierCount.Value = 1;
  preBarrierCmd.m_pBufferMemoryBarriers.Size = 1;
  preBarrierCmd.m_pBufferMemoryBarriers.HandleKeys = {dstBufKey};
  preBarrierCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkCmdPipelineBarrierSerializer(preBarrierCmd));

  vkEndCommandBufferCommand endCBCmd;
  endCBCmd.m_commandBuffer.Key = kContentCBKey;
  endCBCmd.m_Return.Value = VK_SUCCESS;
  endCBCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkEndCommandBufferSerializer(endCBCmd));

  static VkCommandBuffer kDummyCBSlot = VK_NULL_HANDLE;
  kDummyCBSlot = reinterpret_cast<VkCommandBuffer>(kContentCBKey);
  VkSubmitInfo si{
      VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &kDummyCBSlot, 0, nullptr};
  vkQueueSubmitCommand submitCmd;
  submitCmd.m_queue.Key = queueKey;
  submitCmd.m_fence.Key = 0;
  submitCmd.m_Return.Value = VK_SUCCESS;
  submitCmd.m_submitCount.Value = 1;
  submitCmd.m_pSubmits.Value = &si;
  submitCmd.m_pSubmits.Size = 1;
  submitCmd.m_pSubmits.HandleKeys = {kContentCBKey};
  submitCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkQueueSubmitSerializer(submitCmd));

  vkQueueWaitIdleCommand waitCmd;
  waitCmd.m_queue.Key = queueKey;
  waitCmd.m_Return.Value = VK_SUCCESS;
  waitCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkQueueWaitIdleSerializer(waitCmd));

  static VkCommandBuffer kDummyCBFree = VK_NULL_HANDLE;
  vkFreeCommandBuffersCommand freeCBCmd;
  freeCBCmd.m_device.Key = deviceKey;
  freeCBCmd.m_commandPool.Key = commandPoolKey;
  freeCBCmd.m_commandBufferCount.Value = 1;
  freeCBCmd.m_pCommandBuffers.Value = &kDummyCBFree;
  freeCBCmd.m_pCommandBuffers.Size = 1;
  freeCBCmd.m_pCommandBuffers.Keys = {kContentCBKey};
  freeCBCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkFreeCommandBuffersSerializer(freeCBCmd));

  vkDestroyBufferCommand destroyBufCmd;
  destroyBufCmd.m_device.Key = deviceKey;
  destroyBufCmd.m_buffer.Key = kStagingBufKey;
  destroyBufCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkDestroyBufferSerializer(destroyBufCmd));

  vkFreeMemoryCommand freeMemCmd;
  freeMemCmd.m_device.Key = deviceKey;
  freeMemCmd.m_memory.Key = kStagingMemKey;
  freeMemCmd.m_Key = recorder.CreateStateRestoreKey();
  recorder.Record(vkFreeMemorySerializer(freeMemCmd));
}

// ---------------------------------------------------------------------------
// Emit stream commands that create a staging buffer holding a serialized acceleration
// structure blob, then deserialize it into dstAsKey via
// vkCmdCopyMemoryToAccelerationStructureKHR.
//
// Both the buffer- and memory-side captured opaque addresses are re-supplied, so the
// driver assigns the buffer the same device address it had at analysis time. That is
// what lets capturedDeviceAddress be hardcoded into the copy command's src.deviceAddress
// even though the buffer does not exist yet when the stream is authored.
// ---------------------------------------------------------------------------

void StateTrackingService::EmitAccelerationStructureDeserialize(
    uint64_t deviceKey,
    uint64_t queueKey,
    uint64_t commandPoolKey,
    uint64_t dstAsKey,
    VkDeviceSize dataSize,
    VkDeviceSize stagingAllocationSize,
    uint32_t stagingMemTypeIndex,
    VkDeviceAddress capturedDeviceAddress,
    uint64_t capturedOpaqueCaptureAddress,
    uint64_t capturedMemoryOpaqueCaptureAddress,
    const std::vector<uint8_t>& data) {
  // Fresh, unique keys for this call's staging buffer/memory/CB - see the comment
  // above this function's forward declarations for why these are minted per-call
  // instead of reused from fixed sentinel constants.
  const uint64_t kStagingBufKey = AllocateSyntheticKey();
  const uint64_t kStagingMemKey = AllocateSyntheticKey();
  const uint64_t kContentCBKey = AllocateSyntheticKey();

  // --- Create staging buffer (capture/replay-stable address) ---
  VkBufferOpaqueCaptureAddressCreateInfo opaqueAddrCI{};
  opaqueAddrCI.sType = VK_STRUCTURE_TYPE_BUFFER_OPAQUE_CAPTURE_ADDRESS_CREATE_INFO;
  opaqueAddrCI.opaqueCaptureAddress = capturedOpaqueCaptureAddress;

  VkBufferCreateInfo bci = MakeCaptureReplayBufferCreateInfo(
      dataSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, &opaqueAddrCI);

  vkCreateBufferCommand createBufCmd;
  createBufCmd.m_device.Key = deviceKey;
  createBufCmd.m_pCreateInfo.Value = &bci;
  createBufCmd.m_pBuffer.Key = kStagingBufKey;
  createBufCmd.m_Return.Value = VK_SUCCESS;
  createBufCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkCreateBufferSerializer(createBufCmd));

  VkMemoryOpaqueCaptureAddressAllocateInfo memOpaqueAddrCI{};
  memOpaqueAddrCI.sType = VK_STRUCTURE_TYPE_MEMORY_OPAQUE_CAPTURE_ADDRESS_ALLOCATE_INFO;
  memOpaqueAddrCI.opaqueCaptureAddress = capturedMemoryOpaqueCaptureAddress;

  VkMemoryAllocateFlagsInfo allocFlagsInfo{};
  allocFlagsInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
  allocFlagsInfo.pNext = &memOpaqueAddrCI;
  allocFlagsInfo.flags =
      VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT | VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT;

  VkMemoryAllocateInfo mai{};
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.pNext = &allocFlagsInfo;
  mai.allocationSize = stagingAllocationSize;
  mai.memoryTypeIndex = stagingMemTypeIndex;

  vkAllocateMemoryCommand allocMemCmd;
  allocMemCmd.m_device.Key = deviceKey;
  allocMemCmd.m_pAllocateInfo.Value = &mai;
  allocMemCmd.m_pMemory.Key = kStagingMemKey;
  allocMemCmd.m_Return.Value = VK_SUCCESS;
  allocMemCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkAllocateMemorySerializer(allocMemCmd));

  vkBindBufferMemoryCommand bindCmd;
  bindCmd.m_device.Key = deviceKey;
  bindCmd.m_buffer.Key = kStagingBufKey;
  bindCmd.m_memory.Key = kStagingMemKey;
  bindCmd.m_memoryOffset.Value = 0;
  bindCmd.m_Return.Value = VK_SUCCESS;
  bindCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkBindBufferMemorySerializer(bindCmd));
  EmitGetBufferDeviceAddress(deviceKey, kStagingBufKey, capturedDeviceAddress);

  // --- Upload serialized bytes into staging via map + MappedDataMetaCommand ---
  vkMapMemoryCommand mapCmd;
  mapCmd.m_device.Key = deviceKey;
  mapCmd.m_memory.Key = kStagingMemKey;
  mapCmd.m_offset.Value = 0;
  mapCmd.m_size.Value = VK_WHOLE_SIZE;
  mapCmd.m_flags.Value = 0;
  mapCmd.m_Return.Value = VK_SUCCESS;
  mapCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkMapMemorySerializer(mapCmd));

  MappedDataMetaCommand mdc;
  mdc.m_Device.Key = deviceKey;
  mdc.m_Memory.Key = kStagingMemKey;
  MemoryRegions::Region region;
  region.Offset = 0;
  region.Size = dataSize;
  region.Data = const_cast<char*>(reinterpret_cast<const char*>(data.data()));
  mdc.m_Regions.Regions.push_back(region);
  mdc.m_Regions.Size = 1;
  mdc.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(MappedDataMetaSerializer(mdc));

  vkUnmapMemoryCommand unmapCmd;
  unmapCmd.m_device.Key = deviceKey;
  unmapCmd.m_memory.Key = kStagingMemKey;
  unmapCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkUnmapMemorySerializer(unmapCmd));

  // --- Allocate one-shot CB and issue the deserialize copy ---
  VkCommandBufferAllocateInfo cbai{};
  cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cbai.commandBufferCount = 1;
  cbai.commandPool = reinterpret_cast<VkCommandPool>(0x1ULL); // sentinel

  static VkCommandBuffer kDummyCB = VK_NULL_HANDLE;
  vkAllocateCommandBuffersCommand allocCBCmd;
  allocCBCmd.m_device.Key = deviceKey;
  allocCBCmd.m_pAllocateInfo.Value = &cbai;
  allocCBCmd.m_pAllocateInfo.HandleKeys = {commandPoolKey};
  allocCBCmd.m_pCommandBuffers.Value = &kDummyCB;
  allocCBCmd.m_pCommandBuffers.Size = 1;
  allocCBCmd.m_pCommandBuffers.Keys = {kContentCBKey};
  allocCBCmd.m_Return.Value = VK_SUCCESS;
  allocCBCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkAllocateCommandBuffersSerializer(allocCBCmd));

  VkCommandBufferBeginInfo cbbi{};
  cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBufferCommand beginCBCmd;
  beginCBCmd.m_commandBuffer.Key = kContentCBKey;
  beginCBCmd.m_pBeginInfo.Value = &cbbi;
  beginCBCmd.m_Return.Value = VK_SUCCESS;
  beginCBCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkBeginCommandBufferSerializer(beginCBCmd));

  // Barrier: staging buffer host-write -> the AS-build stage that performs the
  // deserialize copy, whose source reads use VK_ACCESS_TRANSFER_READ_BIT.
  VkBufferMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
  barrier.srcAccessMask = 0;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.buffer = reinterpret_cast<VkBuffer>(0x1ULL); // sentinel
  barrier.size = VK_WHOLE_SIZE;

  vkCmdPipelineBarrierCommand barrierCmd;
  barrierCmd.m_commandBuffer.Key = kContentCBKey;
  barrierCmd.m_srcStageMask.Value = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
  barrierCmd.m_dstStageMask.Value = VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
  barrierCmd.m_dependencyFlags.Value = 0;
  barrierCmd.m_memoryBarrierCount.Value = 0;
  barrierCmd.m_bufferMemoryBarrierCount.Value = 1;
  barrierCmd.m_pBufferMemoryBarriers.Value = &barrier;
  barrierCmd.m_pBufferMemoryBarriers.Size = 1;
  barrierCmd.m_pBufferMemoryBarriers.HandleKeys = {kStagingBufKey};
  barrierCmd.m_imageMemoryBarrierCount.Value = 0;
  barrierCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkCmdPipelineBarrierSerializer(barrierCmd));

  VkCopyMemoryToAccelerationStructureInfoKHR copyInfo{};
  copyInfo.sType = VK_STRUCTURE_TYPE_COPY_MEMORY_TO_ACCELERATION_STRUCTURE_INFO_KHR;
  copyInfo.src.deviceAddress = capturedDeviceAddress;
  copyInfo.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_DESERIALIZE_KHR;

  vkCmdCopyMemoryToAccelerationStructureKHRCommand copyCmd;
  copyCmd.m_commandBuffer.Key = kContentCBKey;
  copyCmd.m_pInfo.Value = &copyInfo;
  copyCmd.m_pInfo.HandleKeys = {dstAsKey};
  copyCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkCmdCopyMemoryToAccelerationStructureKHRSerializer(copyCmd));

  vkEndCommandBufferCommand endCBCmd;
  endCBCmd.m_commandBuffer.Key = kContentCBKey;
  endCBCmd.m_Return.Value = VK_SUCCESS;
  endCBCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkEndCommandBufferSerializer(endCBCmd));

  static VkCommandBuffer kDummyCBSlot = VK_NULL_HANDLE;
  kDummyCBSlot = reinterpret_cast<VkCommandBuffer>(kContentCBKey);
  VkSubmitInfo si{
      VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &kDummyCBSlot, 0, nullptr};
  vkQueueSubmitCommand submitCmd;
  submitCmd.m_queue.Key = queueKey;
  submitCmd.m_fence.Key = 0;
  submitCmd.m_Return.Value = VK_SUCCESS;
  submitCmd.m_submitCount.Value = 1;
  submitCmd.m_pSubmits.Value = &si;
  submitCmd.m_pSubmits.Size = 1;
  submitCmd.m_pSubmits.HandleKeys = {kContentCBKey};
  submitCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkQueueSubmitSerializer(submitCmd));

  vkQueueWaitIdleCommand waitCmd;
  waitCmd.m_queue.Key = queueKey;
  waitCmd.m_Return.Value = VK_SUCCESS;
  waitCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkQueueWaitIdleSerializer(waitCmd));

  static VkCommandBuffer kDummyCBFree = VK_NULL_HANDLE;
  vkFreeCommandBuffersCommand freeCBCmd;
  freeCBCmd.m_device.Key = deviceKey;
  freeCBCmd.m_commandPool.Key = commandPoolKey;
  freeCBCmd.m_commandBufferCount.Value = 1;
  freeCBCmd.m_pCommandBuffers.Value = &kDummyCBFree;
  freeCBCmd.m_pCommandBuffers.Size = 1;
  freeCBCmd.m_pCommandBuffers.Keys = {kContentCBKey};
  freeCBCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkFreeCommandBuffersSerializer(freeCBCmd));

  vkDestroyBufferCommand destroyBufCmd;
  destroyBufCmd.m_device.Key = deviceKey;
  destroyBufCmd.m_buffer.Key = kStagingBufKey;
  destroyBufCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkDestroyBufferSerializer(destroyBufCmd));

  vkFreeMemoryCommand freeMemCmd2;
  freeMemCmd2.m_device.Key = deviceKey;
  freeMemCmd2.m_memory.Key = kStagingMemKey;
  freeMemCmd2.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkFreeMemorySerializer(freeMemCmd2));
}

// The single definition of what a capture/replay transient buffer looks like. Both
// EmitCaptureReplayBufferCreate and QueryCaptureReplayBufferRequirements must go through
// here, because the driver's requirements depend on these fields: the capture/replay flag
// can raise the reported alignment, so probing without it under-reports req.size and the
// buffer's tail ends up unbacked.
static VkBufferCreateInfo MakeCaptureReplayBufferCreateInfo(
    VkDeviceSize size,
    VkBufferUsageFlags usage,
    const VkBufferOpaqueCaptureAddressCreateInfo* opaqueAddrCI) {
  VkBufferCreateInfo bci{};
  bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bci.pNext = opaqueAddrCI;
  bci.flags = VK_BUFFER_CREATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT;
  bci.size = size;
  bci.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
  bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  return bci;
}

// Create a buffer at a specific capture/replay address (buffer- and memory-side
// opaque capture addresses), under caller-supplied synthetic keys, so a replayed build
// resolves the same device addresses.
void StateTrackingService::EmitCaptureReplayBufferCreate(uint64_t deviceKey,
                                                         uint64_t bufKey,
                                                         uint64_t memKey,
                                                         VkDeviceSize bufferSize,
                                                         VkDeviceSize allocationSize,
                                                         uint32_t memTypeIndex,
                                                         VkBufferUsageFlags usage,
                                                         uint64_t opaqueCaptureAddress,
                                                         uint64_t memoryOpaqueCaptureAddress,
                                                         VkDeviceAddress deviceAddress) {
  GITS_ASSERT(deviceKey);
  GITS_ASSERT(bufKey);
  GITS_ASSERT(memKey);
  GITS_ASSERT(bufKey != memKey);

  VkBufferOpaqueCaptureAddressCreateInfo opaqueAddrCI{};
  opaqueAddrCI.sType = VK_STRUCTURE_TYPE_BUFFER_OPAQUE_CAPTURE_ADDRESS_CREATE_INFO;
  opaqueAddrCI.opaqueCaptureAddress = opaqueCaptureAddress;

  VkBufferCreateInfo bci = MakeCaptureReplayBufferCreateInfo(bufferSize, usage, &opaqueAddrCI);

  vkCreateBufferCommand createBufCmd;
  createBufCmd.m_device.Key = deviceKey;
  createBufCmd.m_pCreateInfo.Value = &bci;
  createBufCmd.m_pBuffer.Key = bufKey;
  createBufCmd.m_Return.Value = VK_SUCCESS;
  createBufCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkCreateBufferSerializer(createBufCmd));

  VkMemoryOpaqueCaptureAddressAllocateInfo memOpaqueAddrCI{};
  memOpaqueAddrCI.sType = VK_STRUCTURE_TYPE_MEMORY_OPAQUE_CAPTURE_ADDRESS_ALLOCATE_INFO;
  memOpaqueAddrCI.opaqueCaptureAddress = memoryOpaqueCaptureAddress;

  VkMemoryAllocateFlagsInfo allocFlagsInfo{};
  allocFlagsInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
  allocFlagsInfo.pNext = &memOpaqueAddrCI;
  allocFlagsInfo.flags =
      VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT | VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT;

  VkMemoryAllocateInfo mai{};
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.pNext = &allocFlagsInfo;
  mai.allocationSize = allocationSize;
  mai.memoryTypeIndex = memTypeIndex;

  vkAllocateMemoryCommand allocMemCmd;
  allocMemCmd.m_device.Key = deviceKey;
  allocMemCmd.m_pAllocateInfo.Value = &mai;
  allocMemCmd.m_pMemory.Key = memKey;
  allocMemCmd.m_Return.Value = VK_SUCCESS;
  allocMemCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkAllocateMemorySerializer(allocMemCmd));

  vkBindBufferMemoryCommand bindCmd;
  bindCmd.m_device.Key = deviceKey;
  bindCmd.m_buffer.Key = bufKey;
  bindCmd.m_memory.Key = memKey;
  bindCmd.m_memoryOffset.Value = 0;
  bindCmd.m_Return.Value = VK_SUCCESS;
  bindCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkBindBufferMemorySerializer(bindCmd));
  EmitGetBufferDeviceAddress(deviceKey, bufKey, deviceAddress);
}

void StateTrackingService::EmitCaptureReplayBufferDestroy(uint64_t deviceKey,
                                                          uint64_t bufKey,
                                                          uint64_t memKey) {
  GITS_ASSERT(deviceKey);
  GITS_ASSERT(bufKey);
  GITS_ASSERT(memKey);
  GITS_ASSERT(bufKey != memKey);

  vkDestroyBufferCommand destroyBufCmd;
  destroyBufCmd.m_device.Key = deviceKey;
  destroyBufCmd.m_buffer.Key = bufKey;
  destroyBufCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkDestroyBufferSerializer(destroyBufCmd));

  vkFreeMemoryCommand freeMemCmd;
  freeMemCmd.m_device.Key = deviceKey;
  freeMemCmd.m_memory.Key = memKey;
  freeMemCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkFreeMemorySerializer(freeMemCmd));
}

void StateTrackingService::EmitAccelerationStructureRebuild(
    uint64_t deviceKey,
    uint64_t physDevKey,
    uint64_t queueKey,
    uint64_t poolKey,
    const AccelerationStructureState& asState) {
  // The per-AS last-build path replays the AS's single stored build command. No source
  // map: only that one op is retained, so nothing produced the contents an update would
  // refit from, and an update-mode info aborts the run instead of becoming a build.
  EmitAccelerationStructureRebuildBytes(deviceKey, physDevKey, queueKey, poolKey,
                                        asState.LastBuildCommandBytes, asState.CapturedBuildInputs,
                                        asState.Key, {asState.Key});
}

bool StateTrackingService::QueryCaptureReplayBufferRequirements(uint64_t deviceKey,
                                                                VkDeviceSize size,
                                                                VkBufferUsageFlags usage,
                                                                VkMemoryRequirements& outReq) {
  // Probe without the opaque-address pNext: the requirements do not depend on *which*
  // address is requested, and naming one would transiently claim an address we are about
  // to hand to the real buffer. Everything that does affect them is identical.
  VkBufferCreateInfo bci = MakeCaptureReplayBufferCreateInfo(size, usage, nullptr);
  return m_GpuReadbackHelper->QueryBufferRequirements(deviceKey, bci, outReq);
}

VkBufferUsageFlags StateTrackingService::BuildInputBufferUsage(uint64_t deviceKey,
                                                               bool forMicromap) {
  VkBufferUsageFlags usage =
      VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  if (!forMicromap) {
    usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
  }
  // The opacity micromap index buffer is an acceleration structure input that a micromap reads,
  // and which of the two read-only bits it needs is not established - ORing both is
  // validation-clean, but only where the extension makes the bit legal.
  auto* devState = GetState<DeviceState>(deviceKey);
  if (devState && devState->HasOpacityMicromapEXT) {
    usage |= VK_BUFFER_USAGE_MICROMAP_BUILD_INPUT_READ_ONLY_BIT_EXT;
  }
  return usage;
}

// Allocate/begin/<body>/end/submit/wait/free.
void StateTrackingService::EmitOneShotCommandBuffer(uint64_t deviceKey,
                                                    uint64_t queueKey,
                                                    uint64_t poolKey,
                                                    uint64_t cbKey,
                                                    const std::function<void()>& recordBody) {
  VkCommandBufferAllocateInfo cbai{};
  cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cbai.commandBufferCount = 1;
  cbai.commandPool = reinterpret_cast<VkCommandPool>(0x1ULL); // sentinel

  static VkCommandBuffer kDummyCB = VK_NULL_HANDLE;
  vkAllocateCommandBuffersCommand allocCBCmd;
  allocCBCmd.m_device.Key = deviceKey;
  allocCBCmd.m_pAllocateInfo.Value = &cbai;
  allocCBCmd.m_pAllocateInfo.HandleKeys = {poolKey};
  allocCBCmd.m_pCommandBuffers.Value = &kDummyCB;
  allocCBCmd.m_pCommandBuffers.Size = 1;
  allocCBCmd.m_pCommandBuffers.Keys = {cbKey};
  allocCBCmd.m_Return.Value = VK_SUCCESS;
  allocCBCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkAllocateCommandBuffersSerializer(allocCBCmd));

  VkCommandBufferBeginInfo cbbi{};
  cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBufferCommand beginCBCmd;
  beginCBCmd.m_commandBuffer.Key = cbKey;
  beginCBCmd.m_pBeginInfo.Value = &cbbi;
  beginCBCmd.m_Return.Value = VK_SUCCESS;
  beginCBCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkBeginCommandBufferSerializer(beginCBCmd));

  recordBody();

  vkEndCommandBufferCommand endCBCmd;
  endCBCmd.m_commandBuffer.Key = cbKey;
  endCBCmd.m_Return.Value = VK_SUCCESS;
  endCBCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkEndCommandBufferSerializer(endCBCmd));

  static VkCommandBuffer kDummyCBSlot = VK_NULL_HANDLE;
  kDummyCBSlot = reinterpret_cast<VkCommandBuffer>(cbKey);
  VkSubmitInfo si{
      VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &kDummyCBSlot, 0, nullptr};
  vkQueueSubmitCommand submitCmd;
  submitCmd.m_queue.Key = queueKey;
  submitCmd.m_fence.Key = 0;
  submitCmd.m_Return.Value = VK_SUCCESS;
  submitCmd.m_submitCount.Value = 1;
  submitCmd.m_pSubmits.Value = &si;
  submitCmd.m_pSubmits.Size = 1;
  submitCmd.m_pSubmits.HandleKeys = {cbKey};
  submitCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkQueueSubmitSerializer(submitCmd));

  vkQueueWaitIdleCommand waitCmd;
  waitCmd.m_queue.Key = queueKey;
  waitCmd.m_Return.Value = VK_SUCCESS;
  waitCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkQueueWaitIdleSerializer(waitCmd));

  static VkCommandBuffer kDummyCBFree = VK_NULL_HANDLE;
  vkFreeCommandBuffersCommand freeCBCmd;
  freeCBCmd.m_device.Key = deviceKey;
  freeCBCmd.m_commandPool.Key = poolKey;
  freeCBCmd.m_commandBufferCount.Value = 1;
  freeCBCmd.m_pCommandBuffers.Value = &kDummyCBFree;
  freeCBCmd.m_pCommandBuffers.Size = 1;
  freeCBCmd.m_pCommandBuffers.Keys = {cbKey};
  freeCBCmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkFreeCommandBuffersSerializer(freeCBCmd));
}

// ---------------------------------------------------------------------------
// EmitCapturedBuildInputs
//
// Shared by the acceleration structure and micromap rebuilds. Nothing here is acceleration
// structure specific - the region math that produced capturedInputs already ran, and the only
// per-path inputs are the buffer usage bits and the diagnostic strings.
// ---------------------------------------------------------------------------
void StateTrackingService::EmitCapturedBuildInputs(
    uint64_t deviceKey,
    uint64_t physDevKey,
    uint64_t queueKey,
    uint64_t poolKey,
    const std::vector<CapturedBuildInputBuffer>& capturedInputs,
    VkBufferUsageFlags inputUsage,
    uint64_t logObjectKey,
    const char* logObjectKind,
    std::vector<std::pair<uint64_t, uint64_t>>& outTransients,
    std::vector<BuildInputRemap>& outRemaps) {
  // Capture/replay address ranges already owned by objects restored this pass. An app may
  // free an AS build input and the driver later hand that same range to a different object
  // that is live at the cut, so recreating the input at its captured address would be
  // rejected with VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS - detect the recycling and
  // relocate the input instead.
  //
  // Buffer- and memory-side opaque addresses come out of one shared linear address space,
  // so they go into a single set and either kind is tested against all of it. Ranges are
  // compared by overlap, not equal base: a recycled input typically lands in the middle of
  // a larger live allocation.
  struct ClaimedRange {
    uint64_t Begin;
    uint64_t End; // exclusive
  };
  std::vector<ClaimedRange> claimedRanges;
  auto rangeEnd = [](uint64_t base, VkDeviceSize size) {
    // A zero/unknown size still reserves its base address.
    const VkDeviceSize span = size ? size : 1;
    return (span > UINT64_MAX - base) ? UINT64_MAX : base + span;
  };
  auto addClaimedRange = [&claimedRanges, &rangeEnd](uint64_t base, VkDeviceSize size) {
    if (base == 0) {
      return;
    }
    claimedRanges.push_back({base, rangeEnd(base, size)});
  };
  auto collidesWithClaimed = [&claimedRanges, &rangeEnd](uint64_t base, VkDeviceSize size) {
    if (base == 0) {
      return false;
    }
    const uint64_t end = rangeEnd(base, size);
    for (const auto& r : claimedRanges) {
      if (base < r.End && r.Begin < end) {
        return true;
      }
    }
    return false;
  };
  for (const auto& [key, sp] : m_States) {
    if (sp->Destroyed || !m_RestoredThisPass.count(key)) {
      continue;
    }
    if (auto* b = dynamic_cast<BufferState*>(sp.get())) {
      addClaimedRange(b->OpaqueCaptureAddress, b->BufferSize);
    } else if (auto* m = dynamic_cast<DeviceMemoryState*>(sp.get())) {
      addClaimedRange(m->OpaqueCaptureAddress, m->AllocationSize);
    }
  }

  // Captured inputs are accumulated once per destination (see ApplyAsInputReadbacksAfterSubmit).
  // Merge them by buffer key before anything below acts on them.
  std::vector<CapturedBuildInputBuffer> mergedInputs;
  std::unordered_map<uint64_t, size_t> mergedInputIndexByBufferKey;
  mergedInputs.reserve(capturedInputs.size());
  for (const auto& in : capturedInputs) {
    auto [it, isNew] = mergedInputIndexByBufferKey.emplace(in.BufferKey, mergedInputs.size());
    if (isNew) {
      mergedInputs.push_back(in);
      continue;
    }
    CapturedBuildInputBuffer& into = mergedInputs[it->second];
    for (const auto& region : in.Regions) {
      // Both entries were read back from the same buffer at the same submit, so an
      // identical range carries identical bytes and only needs uploading once.
      const bool alreadyKnown =
          std::any_of(into.Regions.begin(), into.Regions.end(), [&region](const auto& r) {
            return r.SrcOffset == region.SrcOffset && r.RangeSize == region.RangeSize &&
                   r.Hash == region.Hash;
          });
      if (!alreadyKnown) {
        into.Regions.push_back(region);
      }
    }
  }
  for (auto& in : mergedInputs) {
    // Keep CapturedBuildInputBuffer::Regions sorted by offset as documented.
    std::sort(in.Regions.begin(), in.Regions.end(),
              [](const auto& a, const auto& b) { return a.SrcOffset < b.SrcOffset; });
  }

  // Inputs that shared one backing allocation cannot each be recreated as a dedicated
  // allocation at its captured address - the second would request an address the first
  // already took. Count the uses so those are relocated instead.
  std::unordered_map<uint64_t, uint32_t> capturedInputsPerAllocation;
  for (const auto& in : mergedInputs) {
    if (in.Size && in.MemoryOpaqueCaptureAddress) {
      ++capturedInputsPerAllocation[in.MemoryOpaqueCaptureAddress];
    }
  }
  auto sharesCapturedAllocation = [&capturedInputsPerAllocation](uint64_t memOpaque) {
    auto it = capturedInputsPerAllocation.find(memOpaque);
    return it != capturedInputsPerAllocation.end() && it->second > 1;
  };

  // --- Recreate/refill build-input buffers from captured content ---
  // The app may have destroyed the vertex/index/transform/instances buffers right after the
  // build. Recreate each at its original capture/replay device address (so the build's baked
  // geometry addresses resolve unchanged) and upload the snapshotted bytes. An input still
  // restored as a normal object this pass is reused instead - its address is already claimed
  // - and only refilled, since RestoreBufferContents runs later than the build.
  for (const auto& in : mergedInputs) {
    if (in.Size == 0) {
      continue;
    }
    uint64_t dstBufKey = in.BufferKey;
    const bool reuseExisting = m_RestoredThisPass.count(in.BufferKey) != 0;
    if (!reuseExisting) {
      const VkBufferUsageFlags usage = inputUsage;
      VkMemoryRequirements req{};
      if (!QueryCaptureReplayBufferRequirements(deviceKey, in.Size, usage, req)) {
        // The input buffer would be missing entirely from the replay, leaving the
        // op's baked geometry addresses pointing at nothing.
        FatalSubcaptureError(
            std::string("failed to query requirements for a recreated build input of ") +
            logObjectKind + " key=" + std::to_string(logObjectKey) +
            " (input buffer key=" + std::to_string(in.BufferKey) + ")");
      }

      // Can this input be recreated verbatim, at its captured address? Not if
      //  - its captured range (req.size, the span the driver reserves) collides with one a
      //    live restored object already claimed, or
      //  - it was suballocated at a non-zero offset of its backing allocation, or shared
      //    that allocation with another input of this build, so a dedicated allocation
      //    based at the captured allocation address reproduces neither, or
      //  - nothing pins its address at all (neither opaque address was captured), or
      //  - the live driver refuses to hold its captured address (see below).
      // Each case is relocated to a freshly reserved address instead, with the build's
      // baked geometry addresses patched to match.
      const bool addressRecycled = collidesWithClaimed(in.BufferOpaqueCaptureAddress, req.size) ||
                                   collidesWithClaimed(in.MemoryOpaqueCaptureAddress, req.size);
      const bool allocationNotReproducible =
          in.MemoryOffset != 0 || sharesCapturedAllocation(in.MemoryOpaqueCaptureAddress);
      const bool addressUnpinned =
          in.BufferOpaqueCaptureAddress == 0 && in.MemoryOpaqueCaptureAddress == 0;
      bool addressTakenLive = false;

      uint64_t bufOpaque = in.BufferOpaqueCaptureAddress;
      uint64_t memOpaque = in.MemoryOpaqueCaptureAddress;
      uint32_t memType = UINT32_MAX;
      VkDeviceSize allocSize = req.size;
      VkDeviceAddress replayDeviceAddress = in.BaseDeviceAddress;

      if (!addressRecycled && !allocationNotReproducible && !addressUnpinned) {
        memType = in.MemoryTypeIndex;
        if (memType == UINT32_MAX || !((req.memoryTypeBits >> memType) & 1u)) {
          memType = UINT32_MAX;
          for (uint32_t t = 0; t < 32; ++t) {
            if ((req.memoryTypeBits >> t) & 1u) {
              memType = t;
              break;
            }
          }
        }
        if (memType == UINT32_MAX) {
          LOG_WARNING << "Vulkan subcapture: no memory type for recreated " << logObjectKind
                      << " input buffer (orig key=" << in.BufferKey << ")";
          continue;
        }
        // The input exists only in the stream, so hold its captured addresses live to keep
        // later reservations off them. A refusal means a live object owns them: relocate.
        if (!m_GpuReadbackHelper->ReserveCapturedBufferAddress(deviceKey, in.Size, usage, allocSize,
                                                               memType, bufOpaque, memOpaque)) {
          addressTakenLive = true;
          memType = UINT32_MAX;
        }
      }
      const bool mustRelocate =
          addressRecycled || allocationNotReproducible || addressUnpinned || addressTakenLive;

      if (mustRelocate) {
        // Reserve a brand-new address and record a remap so the build command's baked
        // geometry addresses into this buffer are relocated below. Relocation needs the
        // original base address. Without it the build cannot be patched.
        VkDeviceAddress freshDeviceAddress = 0;
        VkMemoryRequirements freshReq{};
        if (in.BaseDeviceAddress != 0 &&
            m_GpuReadbackHelper->ReserveFreshBufferAddress(
                deviceKey, physDevKey, in.Size, freshDeviceAddress, bufOpaque, memOpaque) &&
            QueryCaptureReplayBufferRequirements(deviceKey, in.Size, usage, freshReq)) {
          memType = m_GpuReadbackHelper->FindStagingMemoryType(physDevKey, freshReq.memoryTypeBits);
          allocSize = freshReq.size;
        }
        if (memType == UINT32_MAX) {
          LOG_WARNING << "Vulkan subcapture: could not relocate " << logObjectKind
                      << " build input buffer that cannot be recreated at its captured address "
                         "(orig key="
                      << in.BufferKey << ", " << logObjectKind << " key=" << logObjectKey
                      << ", recycled=" << addressRecycled
                      << ", suballocated=" << allocationNotReproducible
                      << ", unpinned=" << addressUnpinned << ", takenLive=" << addressTakenLive
                      << "); the rebuild is emitted without this input";
          continue;
        }
        outRemaps.push_back({in.BaseDeviceAddress, in.Size, freshDeviceAddress});
        replayDeviceAddress = freshDeviceAddress;
      }
      const uint64_t bufKey = AllocateSyntheticKey();
      const uint64_t memKey = AllocateSyntheticKey();
      EmitCaptureReplayBufferCreate(deviceKey, bufKey, memKey, in.Size, allocSize, memType, usage,
                                    bufOpaque, memOpaque, replayDeviceAddress);
      // The addresses this input just took are claimed for the rest of the
      // rebuild, so a later input of the same build is tested against them too.
      addClaimedRange(bufOpaque, allocSize);
      addClaimedRange(memOpaque, allocSize);
      outTransients.emplace_back(bufKey, memKey);
      dstBufKey = bufKey;
    }

    // Upload each referenced sub-range from the content store via a host-visible staging
    // buffer, in two steps.
    //
    // Every referenced range is uploaded. Skipping one because an earlier rebuild this pass put
    // identical bytes at the same (buffer, offset) is not safe: the replayed builds in between
    // write their destinations' storage, which an application may have suballocated from this
    // same buffer, so the record of what a range holds cannot be trusted across them.
    // Deduplication happens where it is sound instead - by content hash in m_AsBuildInputContent
    // and by dropping non-retained destinations' inputs in RetainedBuildInputsFor.
    //
    // Uploads go out in runs. Regions are sorted, so consecutive ones are often contiguous, and
    // one staging buffer per run rather than per region saves the
    // create/allocate/map/submit/wait round-trip on each.
    std::vector<const CapturedBuildInputRegion*> pendingUpload;
    pendingUpload.reserve(in.Regions.size());
    for (const auto& region : in.Regions) {
      if (region.RangeSize == 0) {
        continue;
      }
      if (!GetAsBuildInputContent(region.Hash)) {
        // Replaying the op without this range builds the structure over whatever the
        // recreated input buffer happens to contain - for instance data, addresses that
        // point nowhere.
        FatalSubcaptureError(std::string("no captured content for a build input of ") +
                             logObjectKind + " key=" + std::to_string(logObjectKey) +
                             " (input buffer key=" + std::to_string(in.BufferKey) +
                             ", offset=" + std::to_string(region.SrcOffset) + ", " +
                             std::to_string(region.RangeSize) +
                             " bytes), so its build cannot be replayed");
      }
      pendingUpload.push_back(&region);
    }

    for (size_t first = 0; first < pendingUpload.size();) {
      // Extend the run while the next region starts exactly where this one ends. Sizes are
      // summed rather than derived from offsets so a short final block still adds up.
      size_t last = first;
      VkDeviceSize runSize = pendingUpload[first]->RangeSize;
      while (last + 1 < pendingUpload.size() &&
             pendingUpload[last + 1]->SrcOffset ==
                 pendingUpload[last]->SrcOffset + pendingUpload[last]->RangeSize) {
        ++last;
        runSize += pendingUpload[last]->RangeSize;
      }

      std::vector<uint8_t> runBytes;
      if (first == last) {
        runBytes = *GetAsBuildInputContent(pendingUpload[first]->Hash);
      } else {
        runBytes.reserve(static_cast<size_t>(runSize));
        for (size_t i = first; i <= last; ++i) {
          // Non-null: every region was probed above before reaching pendingUpload.
          const std::vector<uint8_t>& part = *GetAsBuildInputContent(pendingUpload[i]->Hash);
          runBytes.insert(runBytes.end(), part.begin(), part.end());
        }
      }

      const VkDeviceSize runOffset = pendingUpload[first]->SrcOffset;
      // As above: skipping the upload would leave this range of the input buffer
      // holding whatever it holds, and the replayed op would build over it.
      VkMemoryRequirements stagingReq{};
      if (!m_GpuReadbackHelper->QueryStagingBufferRequirements(
              deviceKey, runBytes.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, stagingReq)) {
        FatalSubcaptureError(
            std::string("failed to query staging requirements for a build input of ") +
            logObjectKind + " key=" + std::to_string(logObjectKey) +
            " (input buffer key=" + std::to_string(in.BufferKey) + ")");
      }
      const uint32_t stagingMemType =
          m_GpuReadbackHelper->FindStagingMemoryType(physDevKey, stagingReq.memoryTypeBits);
      if (stagingMemType == UINT32_MAX) {
        FatalSubcaptureError(std::string("no HOST_VISIBLE memory type for a build input of ") +
                             logObjectKind + " key=" + std::to_string(logObjectKey) +
                             " (input buffer key=" + std::to_string(in.BufferKey) +
                             ", memoryTypeBits=" + std::to_string(stagingReq.memoryTypeBits) + ")");
      }
      EmitStagingUploadAndCopyBuffer(m_Recorder, deviceKey, queueKey, poolKey, dstBufKey, runOffset,
                                     runBytes.size(), stagingReq.size, stagingMemType, runBytes);
      ++m_AsBuildInputStats.UploadsEmitted;
      m_AsBuildInputStats.RegionsUploaded += last - first + 1;
      m_AsBuildInputStats.BytesEmitted += runBytes.size();
      first = last + 1;
    }
  }
}

void StateTrackingService::EmitAccelerationStructureRebuildBytes(
    uint64_t deviceKey,
    uint64_t physDevKey,
    uint64_t queueKey,
    uint64_t poolKey,
    const std::vector<char>& commandBytes,
    const std::vector<CapturedBuildInputBuffer>& capturedInputs,
    uint64_t logAsKey,
    const std::unordered_set<uint64_t>& keepDstAsKeys,
    const std::unordered_map<uint64_t, uint64_t>* updateSourceByDstAs) {
  if (commandBytes.empty()) {
    return;
  }
  // Every address reserved from here on backs a transient this function also emits a destroy
  // for, so only those may be released at the end. Reservations already held belong to the
  // caller - the BLAS chain keeps a relocated structure alive across many rebuilds.
  const size_t reservationMark = m_GpuReadbackHelper->MarkReservedAddresses();

  // Decode mutates the source buffer (AddPtrs), so work on a copy. Its m_commandBuffer holds
  // the original app CB's key, dead by restore time, so it is patched to the one-shot CB below -
  // after the input uploads, which run their own submits and must not nest inside this recording.
  const uint64_t kContentCBKey = AllocateSyntheticKey();

  std::vector<char> scratch = commandBytes;
  vkCmdBuildAccelerationStructuresKHRCommand cmd;
  Decode(scratch.data(), cmd);
  cmd.m_commandBuffer.Key = kContentCBKey;
  cmd.m_Key = m_Recorder.CreateStateRestoreKey();

  // Drop the destinations this replay is not for, before anything below walks the infos.
  // A refusal means the handle key layout is not the one the recorder documents, which
  // leaves no safe way to tell one info's keys from the next.
  if (!RemoveUnreferencedAsBuildInfos(cmd, keepDstAsKeys)) {
    FatalSubcaptureError(
        "acceleration structure build command key=" + std::to_string(cmd.m_Key) +
        " carries an unexpected handle key layout, so the destinations this restore does not "
        "need cannot be dropped from it");
  }
  if (cmd.m_infoCount.Value == 0) {
    LOG_TRACE << "Vulkan subcapture: acceleration structure build command key=" << cmd.m_Key
              << " writes no needed destination, so it is not replayed";
    return;
  }

  // Synthetic (buffer,memory) keys for this rebuild's transients - recreated inputs and
  // fresh scratch - pulled from the shared allocator and destroyed after the build.
  auto newTransientKey = [this]() { return AllocateSyntheticKey(); };
  std::vector<std::pair<uint64_t, uint64_t>> transientBufs; // (bufKey, memKey)

  // A build input recreated at a freshly reserved address needs the build command's baked
  // geometry addresses that point into it relocated to the new base.
  std::vector<BuildInputRemap> inputRemaps;
  EmitCapturedBuildInputs(deviceKey, physDevKey, queueKey, poolKey, capturedInputs,
                          BuildInputBufferUsage(deviceKey, /*forMicromap=*/false), logAsKey,
                          "acceleration structure", transientBufs, inputRemaps);

  // Relocate the build command's baked geometry device addresses for any relocated input.
  // Mirrors CollectGeometryInputBufferKeys' field walk. TLAS-instance BLAS references live
  // in the buffer content, not these fields, and are unaffected.
  if (!inputRemaps.empty()) {
    auto relocate = [&inputRemaps](VkDeviceAddress& addr) {
      if (addr == 0) {
        return;
      }
      for (const auto& r : inputRemaps) {
        if (addr >= r.OldBase && addr < r.OldBase + r.Size) {
          addr = r.NewBase + (addr - r.OldBase);
          return;
        }
      }
    };
    for (uint32_t i = 0; i < cmd.m_infoCount.Value && cmd.m_pInfos.Value; ++i) {
      VkAccelerationStructureBuildGeometryInfoKHR& info = cmd.m_pInfos.Value[i];
      for (uint32_t g = 0; g < info.geometryCount; ++g) {
        VkAccelerationStructureGeometryKHR* geom = nullptr;
        if (info.pGeometries) {
          geom = const_cast<VkAccelerationStructureGeometryKHR*>(&info.pGeometries[g]);
        } else if (info.ppGeometries && info.ppGeometries[g]) {
          geom = const_cast<VkAccelerationStructureGeometryKHR*>(info.ppGeometries[g]);
        }
        if (!geom) {
          continue;
        }
        switch (geom->geometryType) {
        case VK_GEOMETRY_TYPE_TRIANGLES_KHR: {
          auto& tri = geom->geometry.triangles;
          relocate(tri.vertexData.deviceAddress);
          if (tri.indexType != VK_INDEX_TYPE_NONE_KHR) {
            relocate(tri.indexData.deviceAddress);
          }
          relocate(tri.transformData.deviceAddress);
          // The opacity micromap index buffer is captured as a build input too, so it must be
          // relocated in lockstep with ComputeGeometryInputRegions. This pNext is a decoded
          // chain in the scratch copy, so mutating it is safe.
          if (auto* omm = FindOpacityMicromapGeometry(const_cast<void*>(tri.pNext))) {
            if (omm->indexType != VK_INDEX_TYPE_NONE_KHR) {
              relocate(omm->indexBuffer.deviceAddress);
            }
          }
          break;
        }
        case VK_GEOMETRY_TYPE_AABBS_KHR:
          relocate(geom->geometry.aabbs.data.deviceAddress);
          break;
        case VK_GEOMETRY_TYPE_INSTANCES_KHR:
          if (!geom->geometry.instances.arrayOfPointers) {
            relocate(geom->geometry.instances.data.deviceAddress);
          }
          break;
        default:
          break;
        }
      }
    }
  }

  // --- Per info: keep the recorded mode, repoint the source, reserve fresh scratch ---
  // Scratch is pure working memory (never captured), so a new one is always allocated and
  // scratchData repointed at it. The mode is left exactly as recorded, so the emitted
  // stream performs the same operations the application did. Rewriting an update into a
  // build would also be invalid on a compacted destination, which
  // VUID-vkCmdBuildAccelerationStructuresKHR-pInfos-10126 allows to be as small as its
  // COMPACTED_SIZE query result while a build must satisfy the full build size.
  for (uint32_t i = 0; i < cmd.m_infoCount.Value && cmd.m_pInfos.Value &&
                       HasAsBuildKeys(cmd.m_pInfos.HandleKeys, i + 1);
       ++i) {
    VkAccelerationStructureBuildGeometryInfoKHR& info = cmd.m_pInfos.Value[i];
    const bool isUpdate = info.mode == VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
    const uint64_t dstAsKey = cmd.m_pInfos.HandleKeys[AsBuildDstKeyIndex(i)];

    // Repoint an update at the source the reduced chain actually produced. The recorded
    // one may be an intermediate the reduction dropped. Handles travel only via
    // HandleKeys (see UpdateHandle in handleArgumentUpdatersCustom.cpp), so that slot is
    // the one to write.
    if (isUpdate) {
      uint64_t chainSrcAsKey = 0;
      if (updateSourceByDstAs) {
        auto srcIt = updateSourceByDstAs->find(dstAsKey);
        if (srcIt != updateSourceByDstAs->end()) {
          chainSrcAsKey = srcIt->second;
        }
      }
      if (!chainSrcAsKey) {
        // Only destinations this replay is for reach here - the rest were dropped above - so
        // this is a structure the restore does need whose predecessor was never produced.
        FatalSubcaptureError(
            "acceleration structure key=" + std::to_string(dstAsKey) +
            " must be restored by replaying an update (command key=" + std::to_string(cmd.m_Key) +
            "), but the structure that update refits from is not known, so it cannot be replayed. "
            "Set Common.Player.Subcapture.Vulkan.CaptureASBuildInputs=false to restore all "
            "acceleration structures from serialized blobs instead (replayable only on this GPU "
            "and driver)");
      }
      cmd.m_pInfos.HandleKeys[AsBuildSrcKeyIndex(i)] = chainSrcAsKey;
    }

    std::vector<uint32_t> maxPrimitiveCounts(info.geometryCount, 0);
    if (i < cmd.m_ppBuildRangeInfos.Data.size()) {
      const auto& ranges = cmd.m_ppBuildRangeInfos.Data[i];
      for (uint32_t g = 0; g < info.geometryCount && g < ranges.size(); ++g) {
        maxPrimitiveCounts[g] = ranges[g].primitiveCount;
      }
    }

    // vkGetAccelerationStructureBuildSizesKHR ignores mode, srcAccelerationStructure and
    // dstAccelerationStructure, so one call yields the sizes for either mode. They are
    // still neutralized in a local copy: the decoded handles belong to the recorded
    // process and must not reach the driver.
    VkAccelerationStructureBuildGeometryInfoKHR sizeQueryInfo = info;
    sizeQueryInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    sizeQueryInfo.srcAccelerationStructure = VK_NULL_HANDLE;
    sizeQueryInfo.dstAccelerationStructure = VK_NULL_HANDLE;

    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    if (!m_GpuReadbackHelper->QueryAccelerationStructureBuildSizes(
            deviceKey, sizeQueryInfo, maxPrimitiveCounts.data(), sizes) ||
        sizes.buildScratchSize == 0) {
      // Without the sizes there is no scratch to give the op. Emitting it against the
      // application's long-freed scratch address would fault on replay.
      FatalSubcaptureError(
          "failed to query build sizes for acceleration structure key=" + std::to_string(dstAsKey) +
          " (command key=" + std::to_string(cmd.m_Key) + "), so its build cannot be replayed");
    }

    // Sanity check, not a policy decision: the op replays in its recorded mode, so the size
    // the application satisfied is the size needed. A smaller destination means the size
    // query or the tracked create size is wrong.
    auto* dstAsState = GetState<AccelerationStructureState>(dstAsKey);
    if (!isUpdate && dstAsState && dstAsState->Size &&
        sizes.accelerationStructureSize > dstAsState->Size) {
      FatalSubcaptureError("acceleration structure key=" + std::to_string(dstAsKey) +
                           " was created with size=" + std::to_string(dstAsState->Size) +
                           " but replaying its build (command key=" + std::to_string(cmd.m_Key) +
                           ") needs " + std::to_string(sizes.accelerationStructureSize));
    }

    // An update needs only updateScratchSize. Reserve whatever the replayed mode
    // requires, never less than the driver asked for.
    const VkDeviceSize scratchSize =
        isUpdate && sizes.updateScratchSize ? sizes.updateScratchSize : sizes.buildScratchSize;

    VkDeviceAddress scratchAddress = 0;
    uint64_t scratchOpaqueAddress = 0;
    uint64_t scratchMemOpaqueAddress = 0;
    VkMemoryRequirements scratchReq{};
    uint32_t scratchMemType = UINT32_MAX;
    if (m_GpuReadbackHelper->ReserveFreshBufferAddress(deviceKey, physDevKey, scratchSize,
                                                       scratchAddress, scratchOpaqueAddress,
                                                       scratchMemOpaqueAddress) &&
        QueryCaptureReplayBufferRequirements(deviceKey, scratchSize,
                                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, scratchReq)) {
      scratchMemType =
          m_GpuReadbackHelper->FindStagingMemoryType(physDevKey, scratchReq.memoryTypeBits);
    }
    if (scratchMemType == UINT32_MAX) {
      // Same reasoning as the size query above: the alternative is an op pointed at
      // the application's freed scratch address.
      FatalSubcaptureError("could not reserve a scratch buffer for acceleration structure key=" +
                           std::to_string(dstAsKey) + " (command key=" + std::to_string(cmd.m_Key) +
                           "), so its build cannot be replayed");
    }
    const uint64_t scratchBufKey = newTransientKey();
    const uint64_t scratchMemKey = newTransientKey();
    EmitCaptureReplayBufferCreate(deviceKey, scratchBufKey, scratchMemKey, scratchSize,
                                  scratchReq.size, scratchMemType,
                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, scratchOpaqueAddress,
                                  scratchMemOpaqueAddress, scratchAddress);
    transientBufs.emplace_back(scratchBufKey, scratchMemKey);
    info.scratchData.deviceAddress = scratchAddress;
  }

  // Allocate and begin the build's one-shot command buffer only now - after all
  // input uploads have run and freed their own use of kContentCBKey.
  EmitOneShotCommandBuffer(deviceKey, queueKey, poolKey, kContentCBKey, [this, &cmd]() {
    m_Recorder.Record(vkCmdBuildAccelerationStructuresKHRSerializer(cmd));
  });

  // Tear down every transient (recreated input + fresh scratch) now the build
  // has completed and its results live in the AS backing buffer.
  for (const auto& [bufKey, memKey] : transientBufs) {
    EmitCaptureReplayBufferDestroy(deviceKey, bufKey, memKey);
  }

  // All transient addresses for this rebuild have been authored and destroyed above, so a
  // later reservation may reuse them. Anything reserved before the mark is still live in
  // the stream and stays held.
  m_GpuReadbackHelper->ReleaseReservedAddressesSince(reservationMark);
}

// Restore TLAS asKey's content by replaying the last build command against re-uploaded inputs.
void StateTrackingService::RestoreAccelerationStructureByRebuild(
    uint64_t asKey, uint64_t deviceKey, uint64_t physDevKey, uint64_t queueKey, uint64_t poolKey) {
  if (m_RebuiltAsKeys.count(asKey)) {
    return;
  }
  const std::string useBlobs =
      ". Set Common.Player.Subcapture.Vulkan.CaptureASBuildInputs=false to restore all "
      "acceleration structures from serialized blobs instead (replayable only on this GPU and "
      "driver)";

  auto* asState = GetState<AccelerationStructureState>(asKey);
  if (!asState || asState->LastBuildCommandBytes.empty()) {
    FatalSubcaptureError("acceleration structure key=" + std::to_string(asKey) +
                         " must be restored, but no acceleration structure build that writes "
                         "it was recorded before the subcapture range, so it cannot be rebuilt" +
                         useBlobs);
  }

  // An array-of-pointers TLAS cannot be rebuilt from inputs: its instance structs are
  // scattered behind a pointer table whose values are only known at build execution, so the
  // recording pass captures no instance content for it.
  if (asState->ArrayOfPointersInstances) {
    FatalSubcaptureError(
        "acceleration structure key=" + std::to_string(asKey) +
        " is built from array-of-pointers instances, whose instance structs are only reachable "
        "at build execution, so the recording pass captured no content to rebuild it from" +
        useBlobs);
  }

  // An update-mode build's source AS (src != dst) is carried in DependencyKeys. Rebuild it
  // first so this AS does not refit from uninitialized source content.
  for (uint64_t dep : asState->DependencyKeys) {
    if (GetState<AccelerationStructureState>(dep)) {
      RestoreAccelerationStructureByRebuild(dep, deviceKey, physDevKey, queueKey, poolKey);
    }
  }

  // The build (emitted below) regenerates the AS backing-buffer content.
  MarkAccelerationStructureBackingContentRestored(asKey);

  // The rebuild is self-contained: it recreates the build inputs from the captured content
  // and reserves a fresh scratch, so no live input buffers are required here. A batched build
  // is replayed filtered to this AS, so each sibling that needs restoring gets its own call.
  EmitAccelerationStructureRebuild(deviceKey, physDevKey, queueKey, poolKey, *asState);
  m_RebuiltAsKeys.insert(asKey);
  LOG_TRACE << "Vulkan subcapture: restored acceleration structure content via rebuild, key="
            << asKey;
}

void StateTrackingService::EmitAccelerationStructureCopyReplay(
    uint64_t deviceKey,
    uint64_t queueKey,
    uint64_t poolKey,
    const std::vector<char>& commandBytes) {
  if (commandBytes.empty()) {
    return;
  }
  // Fresh, unique key for this call's one-shot command buffer - see the comment above
  // this function's forward declarations for why these are minted per-call instead of
  // reused from a fixed sentinel constant.
  const uint64_t kContentCBKey = AllocateSyntheticKey();

  // Decode mutates the buffer in place (AddPtrs), so work on a copy. The stored
  // bytes carry the original app CB key, which is patched to the one-shot CB.
  std::vector<char> scratch = commandBytes;
  vkCmdCopyAccelerationStructureKHRCommand cmd;
  Decode(scratch.data(), cmd);
  cmd.m_commandBuffer.Key = kContentCBKey;
  cmd.m_Key = m_Recorder.CreateStateRestoreKey();

  EmitOneShotCommandBuffer(deviceKey, queueKey, poolKey, kContentCBKey, [this, &cmd]() {
    m_Recorder.Record(vkCmdCopyAccelerationStructureKHRSerializer(cmd));
  });
}

bool StateTrackingService::EmitRelocatedAccelerationStructureCreate(
    uint64_t deviceKey,
    uint64_t physDevKey,
    const AccelerationStructureState& asState,
    uint64_t bufKey,
    uint64_t memKey,
    VkDeviceAddress& outReservedAddress) {
  GITS_ASSERT(m_GpuReadbackHelper);

  if (asState.CreationCommandBuffer.empty() || asState.Size == 0 ||
      asState.CreationCommandId != CommandId::ID_VKCREATEACCELERATIONSTRUCTUREKHR) {
    return false;
  }

  // A dedicated storage buffer sized exactly to the acceleration structure, on a
  // capture/replay address the driver has just told us is free.
  const VkBufferUsageFlags usage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                                   VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
  VkDeviceAddress freshDeviceAddress = 0;
  uint64_t bufOpaque = 0;
  uint64_t memOpaque = 0;
  VkMemoryRequirements req{};
  if (!m_GpuReadbackHelper->ReserveFreshBufferAddress(deviceKey, physDevKey, asState.Size,
                                                      freshDeviceAddress, bufOpaque, memOpaque) ||
      !QueryCaptureReplayBufferRequirements(deviceKey, asState.Size, usage, req)) {
    return false;
  }
  const uint32_t memType =
      m_GpuReadbackHelper->FindStagingMemoryType(physDevKey, req.memoryTypeBits);
  if (memType == UINT32_MAX) {
    return false;
  }

  // Re-emit the original create against the relocated buffer. The captured deviceAddress is
  // dropped along with the create flag that gives it meaning - that address is taken, which
  // is the whole reason for relocating.
  std::vector<char> scratch = asState.CreationCommandBuffer;
  vkCreateAccelerationStructureKHRCommand cmd;
  Decode(scratch.data(), cmd);
  if (!cmd.m_pCreateInfo.Value || cmd.m_pCreateInfo.HandleKeys.empty()) {
    return false;
  }

  EmitCaptureReplayBufferCreate(deviceKey, bufKey, memKey, asState.Size, req.size, memType, usage,
                                bufOpaque, memOpaque, freshDeviceAddress);

  // Handle members travel exclusively via HandleKeys (see generator_coders.py).
  cmd.m_pCreateInfo.HandleKeys[0] = bufKey;
  cmd.m_pCreateInfo.Value->offset = 0;
  cmd.m_pCreateInfo.Value->deviceAddress = 0;
  cmd.m_pCreateInfo.Value->createFlags &= ~static_cast<VkAccelerationStructureCreateFlagsKHR>(
      VK_ACCELERATION_STRUCTURE_CREATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT_KHR);
  cmd.m_Return.Value = VK_SUCCESS;
  cmd.m_Key = m_Recorder.CreateStateRestoreKey();
  m_Recorder.Record(vkCreateAccelerationStructureKHRSerializer(cmd));
  outReservedAddress = freshDeviceAddress;
  return true;
}

void StateTrackingService::RestoreBlasChain() {
  if (!m_AnalyzerResults) {
    return;
  }
  const std::vector<BlasChainOp>& chain = m_AnalyzerResults->GetBlasChain();
  if (chain.empty()) {
    return;
  }
  GITS_ASSERT(m_GpuReadbackHelper);
  // Catches reservations the per-structure teardown did not release.
  const size_t chainReservationMark = m_GpuReadbackHelper->MarkReservedAddresses();

  // Per-device queue/pool/physDev context, resolved lazily and cached.
  struct DevCtx {
    uint64_t PhysDev{};
    uint64_t Queue{};
    uint64_t Pool{};
    bool Ok{};
  };
  std::unordered_map<uint64_t, DevCtx> devCtxByDevice;
  auto resolveDev = [&](uint64_t deviceKey) -> const DevCtx* {
    auto it = devCtxByDevice.find(deviceKey);
    if (it != devCtxByDevice.end()) {
      return it->second.Ok ? &it->second : nullptr;
    }
    DevCtx ctx{};
    uint64_t queueKey = 0, poolKey = 0;
    if (::gits::vulkan::FindQueueAndPool(m_States, deviceKey, queueKey, poolKey) &&
        m_RestoredThisPass.count(queueKey) && m_RestoredThisPass.count(poolKey)) {
      auto* devState = GetState<ObjectState>(deviceKey);
      if (devState && devState->ParentKey) {
        ctx = {devState->ParentKey, queueKey, poolKey, true};
      }
    }
    const DevCtx& stored = (devCtxByDevice[deviceKey] = ctx);
    return stored.Ok ? &stored : nullptr;
  };

  // Reduced-chain source AS per (command key, destination AS), handed to
  // EmitAccelerationStructureRebuildBytes so it can repoint each retained update at the
  // structure this chain really produces. Multi-info commands contribute one entry per
  // destination.
  std::unordered_map<uint64_t, std::unordered_map<uint64_t, uint64_t>> updateSourceByCmd;
  // Destinations the reduction kept, per command. A captured command writes every structure
  // the application batched into it, of which the chain usually needs only some. The rest are
  // dropped before the command is emitted, so they neither need a live handle here nor get
  // written by the replay.
  std::unordered_map<uint64_t, std::unordered_set<uint64_t>> retainedDstByCmd;
  for (const BlasChainOp& op : chain) {
    if (op.IsCopy) {
      continue;
    }
    retainedDstByCmd[op.CommandKey].insert(op.DstAsKey);
    if (op.SrcAsKey) {
      updateSourceByCmd[op.CommandKey][op.DstAsKey] = op.SrcAsKey;
    }
  }

  // Acceleration-structure handles a retained command references when it replays, i.e. the
  // set the player resolves through HandleMapService. Destinations are the retained ones only,
  // matching what RemoveUnreferencedAsBuildInfos leaves in the emitted command. Sources come
  // from the reduced chain rather than the bytes, because that is what the emit patches the
  // source slot to. A copy is replayed verbatim and reads both [src, dst] by handle.
  //
  // Micromap keys are deliberately NOT returned, even though a retained build may name one.
  // This list drives the lastUse teardown below, and micromaps stay live for the whole
  // acceleration structure restore - adding them would destroy one a later chain op still reads.
  auto referencedAsKeys = [&updateSourceByCmd, &retainedDstByCmd](const RetainedAsCommand& rc,
                                                                  uint64_t commandKey) {
    std::vector<uint64_t> keys;
    std::vector<char> scratch = rc.CommandBytes;
    if (rc.IsCopy) {
      vkCmdCopyAccelerationStructureKHRCommand cmd;
      Decode(scratch.data(), cmd);
      for (uint64_t key : cmd.m_pInfo.HandleKeys) {
        if (key) {
          keys.push_back(key);
        }
      }
    } else {
      vkCmdBuildAccelerationStructuresKHRCommand cmd;
      Decode(scratch.data(), cmd);
      const auto& handleKeys = cmd.m_pInfos.HandleKeys;
      const uint32_t infoCount = cmd.m_infoCount.Value;
      auto dstIt = retainedDstByCmd.find(commandKey);
      // Only the leading pair block holds destinations - the pNext payload follows it
      for (uint32_t i = 0; i < infoCount && HasAsBuildKeys(handleKeys, i + 1); ++i) {
        const uint64_t dstAsKey = handleKeys[AsBuildDstKeyIndex(i)];
        if (dstAsKey && dstIt != retainedDstByCmd.end() && dstIt->second.count(dstAsKey)) {
          keys.push_back(dstAsKey);
        }
      }
      auto cmdIt = updateSourceByCmd.find(commandKey);
      if (cmdIt != updateSourceByCmd.end()) {
        for (const auto& [dstAsKey, srcAsKey] : cmdIt->second) {
          if (srcAsKey && srcAsKey != dstAsKey) {
            keys.push_back(srcAsKey);
          }
        }
      }
    }
    return keys;
  };

  // Resolve the required handles per chain entry once, then note the last entry that needs
  // each one. A transiently re-created acceleration structure is torn down as soon as the
  // chain stops reading it, reproducing the lifetime the application gave it: it freed each
  // intermediate BLAS before allocating the next, so keeping them all alive at once would
  // collide on a recycled capture/replay address.
  std::vector<std::vector<uint64_t>> requiredByOp(chain.size());
  std::unordered_map<uint64_t, size_t> lastUse;
  for (size_t i = 0; i < chain.size(); ++i) {
    auto rcIt = m_RetainedAsCommands.find(chain[i].CommandKey);
    if (rcIt == m_RetainedAsCommands.end() || rcIt->second.CommandBytes.empty()) {
      // The analysis says this op is needed but the recording pass never captured it.
      // Usually a stale analysis file whose command keys no longer match this run.
      FatalSubcaptureError(
          "no captured command bytes for retained acceleration structure chain op (command key=" +
          std::to_string(chain[i].CommandKey) +
          ", destination AS key=" + std::to_string(chain[i].DstAsKey) + "); delete '" +
          AnalyzerResults::GetAnalysisFileName() +
          "' and re-run so the analysis pass regenerates it");
    }
    requiredByOp[i] = referencedAsKeys(rcIt->second, chain[i].CommandKey);
    for (uint64_t key : requiredByOp[i]) {
      lastUse[key] = i;
    }
  }

  // Resources we created for an acceleration structure the application had
  // already destroyed, to be released again after its last chain use.
  struct TransientAs {
    uint64_t DeviceKey{};
    uint64_t BufferKey{};
    uint64_t MemoryKey{};
    VkDeviceAddress ReservedAddress{};
    VkDeviceSize Size{};
  };
  std::unordered_map<uint64_t, TransientAs> transientAs;
  // Player-side reservation footprint of the re-created structures, reported after the chain.
  struct {
    uint64_t Count{};
    VkDeviceSize TotalBytes{};
    VkDeviceSize LiveBytes{};
    VkDeviceSize PeakBytes{};
  } transientStats;

  // Destroy the storage buffer and allocation created for a transient acceleration structure.
  auto releaseTransientStorage = [&](uint64_t deviceKey, uint64_t bufKey, uint64_t memKey) {
    if (bufKey) {
      vkDestroyBufferCommand destroyBuf;
      destroyBuf.m_device.Key = deviceKey;
      destroyBuf.m_buffer.Key = bufKey;
      destroyBuf.m_Key = m_Recorder.CreateStateRestoreKey();
      m_Recorder.Record(vkDestroyBufferSerializer(destroyBuf));
      m_RestoredThisPass.erase(bufKey);
    }
    if (memKey) {
      vkFreeMemoryCommand freeMem;
      freeMem.m_device.Key = deviceKey;
      freeMem.m_memory.Key = memKey;
      freeMem.m_Key = m_Recorder.CreateStateRestoreKey();
      m_Recorder.Record(vkFreeMemorySerializer(freeMem));
      m_RestoredThisPass.erase(memKey);
    }
  };

  // Give a Destroyed acceleration structure a live handle again for the duration of the chain
  // ops that read it, on a freshly reserved capture/replay address. Re-using the captured
  // one fails with VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS, because the driver hands the
  // freed intermediate's address out again - observed both against objects live at the cut
  // and between two intermediates of the same chain. Relocating is safe because every chain
  // op that reads an intermediate BLAS names it by handle, never by address.
  auto resurrect = [&](uint64_t asKey) -> bool {
    auto* as = GetState<AccelerationStructureState>(asKey);
    if (!as) {
      LOG_WARNING << "Vulkan subcapture: acceleration structure key=" << asKey
                  << " needed by the BLAS chain is not tracked";
      return false;
    }
    if (!as->Destroyed) {
      // Still live at the cut, just not restored yet. Bring it up, but never enrol it for
      // teardown: only structures the application itself destroyed may be destroyed again.
      RestoreOne(as);
      return m_RestoredThisPass.count(asKey) != 0;
    }
    const uint64_t bufKey = AllocateSyntheticKey();
    const uint64_t memKey = AllocateSyntheticKey();
    const DevCtx* dev = resolveDev(as->ParentKey);
    VkDeviceAddress reservedAddress = 0;
    if (!dev || !EmitRelocatedAccelerationStructureCreate(as->ParentKey, dev->PhysDev, *as, bufKey,
                                                          memKey, reservedAddress)) {
      LOG_WARNING << "Vulkan subcapture: failed to re-create destroyed acceleration structure key="
                  << asKey << " (" << as->Size << " bytes, " << transientAs.size()
                  << " other re-created structures live) needed by the BLAS chain";
      return false;
    }
    TransientAs transient{};
    transient.DeviceKey = as->ParentKey;
    transient.BufferKey = bufKey;
    transient.MemoryKey = memKey;
    transient.ReservedAddress = reservedAddress;
    transient.Size = as->Size;
    ++transientStats.Count;
    transientStats.TotalBytes += as->Size;
    transientStats.LiveBytes += as->Size;
    transientStats.PeakBytes = std::max(transientStats.PeakBytes, transientStats.LiveBytes);
    // EmitRelocatedAccelerationStructureCreate emitted the create directly rather
    // than going through RestoreOne, so register the handle as restored by hand.
    m_RestoredThisPass.insert(asKey);
    transientAs[asKey] = transient;
    return true;
  };

  // Release a transiently re-created acceleration structure, and the storage buffer and
  // allocation created with it, once the chain no longer reads it. Each op ends in a
  // vkQueueWaitIdle, so the work that used it has completed.
  auto teardown = [&](uint64_t asKey) {
    auto it = transientAs.find(asKey);
    if (it == transientAs.end()) {
      return;
    }
    const TransientAs transient = it->second;
    transientAs.erase(it);

    vkDestroyAccelerationStructureKHRCommand destroyAs;
    destroyAs.m_device.Key = transient.DeviceKey;
    destroyAs.m_accelerationStructure.Key = asKey;
    destroyAs.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkDestroyAccelerationStructureKHRSerializer(destroyAs));
    m_RestoredThisPass.erase(asKey);

    releaseTransientStorage(transient.DeviceKey, transient.BufferKey, transient.MemoryKey);
    // The stream destroyed the buffer at this address, so its reservation can go.
    m_GpuReadbackHelper->ReleaseReservedAddress(transient.DeviceKey, transient.ReservedAddress);
    transientStats.LiveBytes -= transient.Size;
  };

  // Replay the reduced chain in the analyzer's execution (Id) order. A multi-info build is
  // replayed once (dedup by command key) since it rebuilds all its destinations. Copies
  // replay verbatim, their source AS already produced by an earlier op in this order.
  std::unordered_set<uint64_t> replayedBuildCmds;

  for (size_t i = 0; i < chain.size(); ++i) {
    const BlasChainOp& op = chain[i];
    // Wrapped so the emit block still falls through to the teardown below. Every failure in
    // here is fatal: dropping an op the analysis determined is needed leaves its destination
    // holding uninitialized memory.
    [&]() {
      auto rcIt = m_RetainedAsCommands.find(op.CommandKey);
      GITS_ASSERT(rcIt != m_RetainedAsCommands.end()); // checked when building requiredByOp
      auto* dstState = GetState<AccelerationStructureState>(op.DstAsKey);
      if (!dstState) {
        FatalSubcaptureError(
            "destination acceleration structure key=" + std::to_string(op.DstAsKey) +
            " of retained chain op (command key=" + std::to_string(op.CommandKey) +
            ") is not tracked, so the op cannot be replayed");
      }
      const DevCtx* dev = resolveDev(dstState->ParentKey);
      if (!dev) {
        FatalSubcaptureError(
            "no restored queue and command pool with matching queue family indices on device key=" +
            std::to_string(dstState->ParentKey) +
            ", so retained acceleration structure chain op (command key=" +
            std::to_string(op.CommandKey) + ") cannot be replayed");
      }

      // Give every acceleration structure this command references a live handle, re-creating
      // the ones the application already destroyed (build-then-compact destroys the
      // uncompacted intermediate right after the copy that reads it).
      for (uint64_t key : requiredByOp[i]) {
        if (m_RestoredThisPass.count(key)) {
          continue;
        }
        if (!resurrect(key)) {
          FatalSubcaptureError(
              "acceleration structure key=" + std::to_string(key) +
              " is required by retained chain op (command key=" + std::to_string(op.CommandKey) +
              ") but cannot be given a live handle, so the op cannot be replayed");
        }
      }

      if (op.IsCopy) {
        EmitAccelerationStructureCopyReplay(dstState->ParentKey, dev->Queue, dev->Pool,
                                            rcIt->second.CommandBytes);
      } else if (replayedBuildCmds.insert(op.CommandKey).second) {
        // Replayed in its recorded mode, reduced to the destinations the chain kept.
        // updateSourceByCmd repoints each retained update info at the structure this chain
        // produces, which the loop above has already made live.
        auto srcMapIt = updateSourceByCmd.find(op.CommandKey);
        // Same destination set as the RemoveUnreferencedAsBuildInfos inside the call, so the
        // inputs uploaded are exactly the ones the reduced command reads.
        const std::unordered_set<uint64_t>& keepDst = retainedDstByCmd[op.CommandKey];
        EmitAccelerationStructureRebuildBytes(
            dstState->ParentKey, dev->PhysDev, dev->Queue, dev->Pool, rcIt->second.CommandBytes,
            RetainedBuildInputsFor(op.CommandKey, keepDst), op.DstAsKey, keepDst,
            srcMapIt != updateSourceByCmd.end() ? &srcMapIt->second : nullptr);
      }
    }();

    for (uint64_t key : requiredByOp[i]) {
      auto lastIt = lastUse.find(key);
      if (lastIt != lastUse.end() && lastIt->second == i) {
        teardown(key);
      }
    }
  }

  // Every key has a last use, so nothing should be left. Belt and braces so no
  // transient handle stays parked on a capture/replay address after the chain.
  while (!transientAs.empty()) {
    teardown(transientAs.begin()->first);
  }

  // Every relocated structure is torn down by now, so their addresses are free again.
  m_GpuReadbackHelper->ReleaseReservedAddressesSince(chainReservationMark);

  if (transientStats.Count) {
    LOG_INFO << "Vulkan subcapture: BLAS chain re-created " << transientStats.Count
             << " destroyed acceleration structures (" << transientStats.TotalBytes
             << " bytes total, " << transientStats.PeakBytes << " bytes peak live)";
  }
}

// An acceleration structure's storage is opaque: the only spec-sanctioned way to populate it
// from bytes is vkCmdCopyMemoryToAccelerationStructureKHR after a
// vkGetDeviceAccelerationStructureCompatibilityKHR check. The plain vkCmdCopyBuffer that
// RestoreBufferContents emits would leave the buffer out of sync with the structure the
// driver just built on the player, its captured internal references still pointing at the
// original process's input addresses. The first trace then traverses a malformed BVH and
// hangs the GPU.
void StateTrackingService::MarkAccelerationStructureBackingContentRestored(uint64_t asKey) {
  auto* asState = GetState<AccelerationStructureState>(asKey);
  if (!asState) {
    return;
  }
  if (auto* backing = GetState<BufferState>(asState->BufferKey)) {
    backing->ContentRestored = true;
  }
}

void StateTrackingService::RestoreAccelerationStructureContents() {
  // Two mutually exclusive paths: chain (Optimize + Vulkan.CaptureASBuildInputs), serialized blobs.
  const bool useChain = m_AnalyzerResults && m_AnalyzerResults->UseAsChainRestore();
  LOG_INFO << "Vulkan subcapture: restoring acceleration structure content by "
           << (useChain ? "replaying captured build operations (portable)"
                        : "deserializing content at the state restore dump (not portable "
                          "and stream playback may fail on different GPU or driver)");

  std::unordered_set<uint64_t> chainDestinationAsKeys;
  if (useChain) {
    RestoreBlasChain();
    for (const BlasChainOp& op : m_AnalyzerResults->GetBlasChain()) {
      chainDestinationAsKeys.insert(op.DstAsKey);
    }
  }

  // Group acceleration structures by device.
  std::unordered_map<uint64_t, std::vector<uint64_t>> asByDevice;
  for (const auto& [key, sp] : m_States) {
    if (sp->Destroyed) {
      continue;
    }
    if (sp->CreationCommandId != CommandId::ID_VKCREATEACCELERATIONSTRUCTUREKHR) {
      continue;
    }
    if (!m_RestoredThisPass.count(key)) {
      continue;
    }
    asByDevice[sp->ParentKey].push_back(key);
    // Claim the backing buffer for the acceleration-structure restore paths before
    // RestoreBufferContents runs. Done here rather than in each path so none can forget it,
    // and unconditional on the restore succeeding - a raw byte copy is not a valid fallback
    // for an acceleration structure either.
    MarkAccelerationStructureBackingContentRestored(key);
  }

  for (auto& [deviceKey, asKeys] : asByDevice) {
    // Every restore mechanism below needs a queue and pool to submit through, so
    // without one the structures on this device would all stay uninitialized.
    uint64_t queueKey = 0, poolKey = 0;
    if (!::gits::vulkan::FindQueueAndPool(m_States, deviceKey, queueKey, poolKey)) {
      FatalSubcaptureError(
          "no queue and command pool with matching queue family indices on device key=" +
          std::to_string(deviceKey) +
          ", so acceleration structure content cannot be restored there");
    }
    if (!m_RestoredThisPass.count(queueKey) || !m_RestoredThisPass.count(poolKey)) {
      FatalSubcaptureError("queue key=" + std::to_string(queueKey) +
                           " or command pool key=" + std::to_string(poolKey) +
                           " was not restored on device key=" + std::to_string(deviceKey) +
                           ", so acceleration structure content cannot be restored there");
    }

    auto* devState = GetState<ObjectState>(deviceKey);
    uint64_t physDevKey = devState ? devState->ParentKey : 0;
    if (!physDevKey) {
      FatalSubcaptureError("device key=" + std::to_string(deviceKey) +
                           " has no physical device, so acceleration structure content cannot be "
                           "restored there");
    }

    for (uint64_t asKey : asKeys) {
      // The chain path (RestoreBlasChain) has already reconstructed every BLAS,
      // so the per-AS rebuild below handles only TLAS.
      if (useChain) {
        auto* as = GetState<AccelerationStructureState>(asKey);
        if (as && as->Type == VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR) {
          // No chain op writes this structure, so it is restored with no contents. That means
          // no pre-range submitted build or copy targeted it, which is legitimate and common:
          // its builds may all be in range, it may not have been built yet, or its build may
          // sit in a command buffer that was never submitted - in each case uninitialized *is*
          // its state at the cut. Trace level, since only the analysis pass can tell whether
          // something fills it before the first trace.
          if (!chainDestinationAsKeys.count(asKey)) {
            LOG_TRACE << "Vulkan subcapture: bottom-level acceleration structure key=" << asKey
                      << " is restored with no contents - no retained chain operation writes it";
          }
          continue;
        }
      }
      if (useChain) {
        if (auto* as = GetState<AccelerationStructureState>(asKey);
            as && as->Type != VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR) {
          FatalSubcaptureError(
              "acceleration structure key=" + std::to_string(asKey) + " has type " +
              std::to_string(static_cast<int>(as->Type)) +
              ", which is neither top- nor bottom-level, so subcapture cannot restore it");
        }
        // A live TLAS may have no contents at the subcapture boundary
        if (auto* as = GetState<AccelerationStructureState>(asKey);
            as && as->Type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR &&
            as->LastBuildCommandBytes.empty()) {
          LOG_TRACE << "Vulkan subcapture: TLAS (key=" << asKey
                    << ") is restored with no contents - no pre-range build writes it";
          continue;
        }

        // Aborts the run if it cannot be rebuilt.
        RestoreAccelerationStructureByRebuild(asKey, deviceKey, physDevKey, queueKey, poolKey);
        continue;
      }

      std::vector<uint8_t> data;
      VkDeviceAddress stagingDeviceAddress = 0;
      uint64_t stagingOpaqueCaptureAddress = 0;
      uint64_t stagingMemoryOpaqueCaptureAddress = 0;
      if (!m_GpuReadbackHelper->ReadAccelerationStructureSerialized(
              deviceKey, physDevKey, queueKey, poolKey, asKey, data, stagingDeviceAddress,
              stagingOpaqueCaptureAddress, stagingMemoryOpaqueCaptureAddress)) {
        // Skipping leaves the structure uninitialized - its backing buffer is claimed, so
        // nothing else fills it either - and the first trace over it loses the device.
        FatalSubcaptureError("GPU readback failed for acceleration structure key=" +
                             std::to_string(asKey) + ", so its content cannot be restored");
      }

      // EmitAccelerationStructureDeserialize creates this staging buffer at a capture/replay
      // address, so it must be probed as such.
      VkBufferUsageFlags stagingUsage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;
      VkMemoryRequirements stagingReq{};
      if (!QueryCaptureReplayBufferRequirements(deviceKey, data.size(), stagingUsage, stagingReq)) {
        FatalSubcaptureError(
            "failed to query staging buffer requirements for acceleration structure key=" +
            std::to_string(asKey) + ", so its content cannot be restored");
      }
      uint32_t stagingMemType =
          m_GpuReadbackHelper->FindStagingMemoryType(physDevKey, stagingReq.memoryTypeBits);
      if (stagingMemType == UINT32_MAX) {
        FatalSubcaptureError("no HOST_VISIBLE memory type satisfying staging memoryTypeBits=" +
                             std::to_string(stagingReq.memoryTypeBits) +
                             " for acceleration structure key=" + std::to_string(asKey) +
                             ", so its content cannot be restored");
      }

      EmitAccelerationStructureDeserialize(deviceKey, queueKey, poolKey, asKey, data.size(),
                                           stagingReq.size, stagingMemType, stagingDeviceAddress,
                                           stagingOpaqueCaptureAddress,
                                           stagingMemoryOpaqueCaptureAddress, data);
      LOG_TRACE << "Vulkan subcapture: restored acceleration structure content, key=" << asKey
                << " size=" << data.size() << " allocSize=" << stagingReq.size;
    }
  }
}

void StateTrackingService::LogAsBuildInputStats() {
  const auto& stats = m_AsBuildInputStats;
  if (stats.RegionsUploaded == 0) {
    return;
  }
  uint64_t capturedBytes = 0;
  for (const auto& [hash, bytes] : m_AsBuildInputContent) {
    capturedBytes += bytes.size();
  }
  // The kept/dropped destination split is the number to watch. A batched build can name
  // thousands of destinations while the chain keeps a handful, and emitting the inputs of the
  // ones it drops costs orders of magnitude more stream than the restore needs.
  const uint64_t dsts = stats.DestinationsKept + stats.DestinationsDropped;
  LOG_INFO << "Vulkan subcapture: build inputs - kept " << stats.DestinationsKept << " of " << dsts
           << " destination(s); resolved to " << m_AsBuildInputContent.size()
           << " distinct blob(s) (" << capturedBytes << " B captured); emitted "
           << stats.RegionsUploaded << " region(s) in " << stats.UploadsEmitted
           << " upload(s) totalling " << stats.BytesEmitted << " B";
}

void StateTrackingService::RestoreSparseBufferBinds() {
  // Group by device: the queue and the family properties are per device.
  std::unordered_map<uint64_t, std::vector<uint64_t>> buffersByDevice;
  for (auto& [key, statePtr] : m_States) {
    ObjectState* state = statePtr.get();
    if (state->Destroyed || state->CreationCommandId != CommandId::ID_VKCREATEBUFFER) {
      continue;
    }
    if (!m_RestoredThisPass.count(key)) {
      continue;
    }
    auto* buf = static_cast<BufferState*>(state);
    if (!buf->SparseBinding || buf->SparseRanges.empty() || buf->ParentKey == 0) {
      continue;
    }
    buffersByDevice[buf->ParentKey].push_back(key);
  }

  for (const auto& [deviceKey, bufKeys] : buffersByDevice) {
    auto* devState = GetState(deviceKey);
    if (devState == nullptr) {
      continue;
    }
    std::vector<VkQueueFamilyProperties> families;
    if (!m_GpuReadbackHelper->GetQueueFamilyProperties(devState->ParentKey, families)) {
      FatalSubcaptureError("could not query queue family properties of physical device key=" +
                           std::to_string(devState->ParentKey) +
                           ", needed to pick a sparse binding queue for " +
                           std::to_string(bufKeys.size()) + " sparse buffer(s)");
    }
    const uint64_t queueKey =
        FindSparseBindingQueue(m_States, deviceKey, families, m_RestoredThisPass);
    if (queueKey == 0) {
      // Nothing to fall back on: without a sparse-capable queue the pages cannot
      // be bound, and the buffer would replay unbacked.
      FatalSubcaptureError("device key=" + std::to_string(deviceKey) + " has " +
                           std::to_string(bufKeys.size()) +
                           " sparse buffer(s) to restore but no restored queue on a family with "
                           "VK_QUEUE_SPARSE_BINDING_BIT, so their pages cannot be bound");
    }

    for (uint64_t bufKey : bufKeys) {
      auto* buf = static_cast<BufferState*>(GetState(bufKey));
      if (buf == nullptr) {
        continue;
      }

      std::vector<VkSparseMemoryBind> binds;
      std::vector<uint64_t> handleKeys;
      binds.reserve(buf->SparseRanges.size());
      handleKeys.reserve(buf->SparseRanges.size() + 1);
      handleKeys.push_back(bufKey); // VkSparseBufferMemoryBindInfo::buffer comes first

      for (const auto& [offset, range] : buf->SparseRanges) {
        // A range with unrestorable memory means the page would replay unbound.
        if (!m_RestoredThisPass.count(range.MemoryKey)) {
          FatalSubcaptureError("sparse buffer key=" + std::to_string(bufKey) +
                               " has a range at offset " + std::to_string(offset) + " size " +
                               std::to_string(range.Size) + " backed by memory key=" +
                               std::to_string(range.MemoryKey) + " that could not be restored");
        }
        VkSparseMemoryBind bind{};
        bind.resourceOffset = offset;
        bind.size = range.Size;
        bind.memoryOffset = range.MemoryOffset;
        // memory is resolved from handleKeys by the player, so the encoded value
        // is irrelevant - only the key order matters.
        binds.push_back(bind);
        handleKeys.push_back(range.MemoryKey);
      }

      if (binds.empty()) {
        continue;
      }

      VkSparseBufferMemoryBindInfo bufferBind{};
      bufferBind.bindCount = static_cast<uint32_t>(binds.size());
      bufferBind.pBinds = binds.data();

      VkBindSparseInfo info{};
      info.sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO;
      info.bufferBindCount = 1;
      info.pBufferBinds = &bufferBind;

      vkQueueBindSparseCommand cmd;
      cmd.m_queue.Key = queueKey;
      cmd.m_fence.Key = 0;
      cmd.m_Return.Value = VK_SUCCESS;
      cmd.m_bindInfoCount.Value = 1;
      cmd.m_pBindInfo.Value = &info;
      cmd.m_pBindInfo.Size = 1;
      // Key order must match CollectHandleKeys(const VkBindSparseInfo&): no wait
      // semaphores, then the buffer followed by one memory key per bind, then no
      // image binds and no signal semaphores.
      cmd.m_pBindInfo.HandleKeys = std::move(handleKeys);
      cmd.m_Key = m_Recorder.CreateStateRestoreKey();
      m_Recorder.Record(vkQueueBindSparseSerializer(cmd));

      LOG_TRACE << "Vulkan subcapture: restored sparse binding, buffer key=" << bufKey
                << " ranges=" << binds.size();
    }

    // The binds must complete before RestoreBufferContents copies into these
    // pages - the per-device vkDeviceWaitIdle only runs after content restore.
    vkQueueWaitIdleCommand waitCmd;
    waitCmd.m_queue.Key = queueKey;
    waitCmd.m_Return.Value = VK_SUCCESS;
    waitCmd.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(vkQueueWaitIdleSerializer(waitCmd));
  }
}

void StateTrackingService::RestoreBufferContents() {
  // Group buffers by device.
  std::unordered_map<uint64_t, std::vector<uint64_t>> buffersByDevice;
  for (const auto& [key, sp] : m_States) {
    if (sp->Destroyed) {
      continue;
    }
    if (sp->CreationCommandId != CommandId::ID_VKCREATEBUFFER) {
      continue;
    }
    if (!m_RestoredThisPass.count(key)) {
      continue;
    }

    auto* buf = static_cast<BufferState*>(sp.get());
    if (buf->ContentRestored) {
      continue;
    }
    // A sparse buffer is backed through SparseRanges instead of BoundMemoryKey,
    // so gating on the latter alone would skip its content entirely.
    const bool sparse = buf->SparseBinding && !buf->SparseRanges.empty();
    if (buf->BufferSize == 0 || (buf->BoundMemoryKey == 0 && !sparse)) {
      continue;
    }
    // RestoreBuffer inserts the buffer into m_RestoredThisPass and returns true
    // even when its bound memory could not be restored, so that dependent
    // buffer views are not skipped.  In that case no vkBindBufferMemory was
    // emitted and the buffer has no memory at all on replay: a copy into it
    // would be invalid, and the compare-and-skip below would drop it silently
    // on the false premise that the mapped-memory restore covers it (that
    // memory was never restored either).  Neither path can restore the
    // contents, so exclude the buffer outright.
    // For a sparse buffer the equivalent check is per range, in the manifest loop
    // below: an unrestored allocation costs that range, not the whole buffer.
    if (!sparse && !m_RestoredThisPass.count(buf->BoundMemoryKey)) {
      LOG_WARNING << "Vulkan subcapture: skipping buffer content restore for buffer key=" << key
                  << " because bound memory key=" << buf->BoundMemoryKey << " was not restored";
      continue;
    }
    // As for images, there is no VK_BUFFER_USAGE_TRANSFER_DST_BIT check to go
    // with this one even though vkCmdCopyBuffer needs that bit on the
    // destination (VUID-vkCmdCopyBuffer-dstBuffer-00120): RestoreBuffer ORs it
    // into the vkCreateBuffer it re-emits, so the buffer the second player
    // copies into always has it, whatever the application requested.
    if (!(buf->UsageFlags & VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) {
      continue;
    }
    // Diagnostic only. If this buffer really does back an acceleration structure the copy
    // below will corrupt it, but the usage bit alone does not prove that: applications
    // over-declare usage, and may sub-allocate structures out of a buffer that also holds
    // ordinary data which must still be restored. So warn and continue rather than skip.
    if (buf->UsageFlags & VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR) {
      LOG_WARNING << "Vulkan subcapture: restoring raw content of buffer key=" << key
                  << " which declares ACCELERATION_STRUCTURE_STORAGE usage; if it backs an "
                     "acceleration structure, its content restore path failed to claim it";
    }
    if (buf->UsageFlags & VK_BUFFER_USAGE_MICROMAP_STORAGE_BIT_EXT) {
      LOG_WARNING << "Vulkan subcapture: restoring raw content of buffer key=" << key
                  << " which declares MICROMAP_STORAGE usage - if it backs a micromap, its "
                     "content restore path failed to claim it";
    }

    // Host-visible buffers are NOT skipped here: the CPU shadow only captures
    // CPU writes, so GPU-written host-visible content (e.g. ReBAR render
    // targets) must be restored via the live readback path too.  The
    // compare-and-skip optimization in the data loop below still avoids the
    // player-side GPU copy when the shadow already holds the exact content.
    buffersByDevice[buf->ParentKey].push_back(key);
  }

  for (auto& [deviceKey, bufKeys] : buffersByDevice) {
    uint64_t queueKey = 0, poolKey = 0;
    if (!::gits::vulkan::FindQueueAndPool(m_States, deviceKey, queueKey, poolKey)) {
      LOG_WARNING << "Vulkan subcapture: skipping buffer content restore for device key="
                  << deviceKey << " (no queue and command pool with matching queue family indices)";
      continue;
    }
    if (!m_RestoredThisPass.count(queueKey) || !m_RestoredThisPass.count(poolKey)) {
      LOG_WARNING << "Vulkan subcapture: queue or pool was not restored, skipping buffer "
                     "content restore for device key="
                  << deviceKey;
      continue;
    }

    auto* devState = GetState<ObjectState>(deviceKey);
    uint64_t physDevKey = devState ? devState->ParentKey : 0;
    if (!physDevKey) {
      continue;
    }
    uint32_t readbackFamily = UINT32_MAX;
    if (auto* poolState = GetState<CommandPoolState>(poolKey)) {
      readbackFamily = poolState->QueueFamilyIndex;
    }

    // Build the manifest: every candidate buffer that actually needs a GPU
    // copy, in a dense index order the data tokens will reference.  The player
    // sizes and batches its own staging from these sizes at replay time.
    //
    // Compare-and-skip is decided HERE (phase 1) rather than in the data pass so
    // that a skipped buffer is fully omitted: it never enters the manifest,
    // never gets a data token, and never inflates the player's staging size or
    // batch count.  A HOST_VISIBLE buffer whose live content is already fully
    // covered by, and byte-for-byte matches, the CPU shadow is excluded because
    // RestoreMappedMemory restores it on replay with a cheap host memcpy;
    // including it would only schedule a redundant player-side vkCmdCopyBuffer.
    // Any uncertainty (device-local, missing memory, partial coverage,
    // mismatch, or a probe readback failure) falls back to inclusion (copy).
    RestoreContentManifestCommand manifest;
    manifest.m_DeviceKey = deviceKey;
    manifest.m_PhysDevKey = physDevKey;
    manifest.m_QueueKey = queueKey;
    manifest.m_CommandPoolKey = poolKey;

    // One entry per resource the data pass will stream. A non-sparse buffer
    // contributes exactly one covering the whole buffer, a sparse one contributes
    // one per resident run of pages - reading the holes would fault, and reading
    // whole buffers here would stage the full virtual size instead of what is
    // actually backed.
    struct ContentSlice {
      uint64_t BufKey{};
      VkDeviceSize Offset{};
      VkDeviceSize Size{};
    };
    std::vector<ContentSlice> slices;
    for (uint64_t bufKey : bufKeys) {
      auto* buf = static_cast<BufferState*>(GetState(bufKey));
      if (!buf) {
        continue;
      }

      if (buf->SparseBinding && !buf->SparseRanges.empty()) {
        // Merge ranges that are adjacent in the buffer into one slice: a copy
        // does not care which allocation backs which page, and fewer, larger
        // slices mean fewer manifest entries and fewer readbacks.
        VkDeviceSize runBegin = 0;
        VkDeviceSize runEnd = 0;
        bool inRun = false;
        // Every range here is backed and bound - RestoreSparseBufferBinds ran
        // first and aborts otherwise - so the whole map is readable.
        for (const auto& [offset, range] : buf->SparseRanges) {
          if (inRun && offset == runEnd) {
            runEnd = offset + range.Size;
            continue;
          }
          if (inRun) {
            slices.push_back({bufKey, runBegin, runEnd - runBegin});
          }
          runBegin = offset;
          runEnd = offset + range.Size;
          inRun = true;
        }
        if (inRun) {
          slices.push_back({bufKey, runBegin, runEnd - runBegin});
        }
        continue;
      }

      // Only host-visible buffers are skip-eligible; probe their live content
      // now and exclude them when the CPU shadow already covers and matches it.
      // The probe bytes are discarded; the data pass below re-reads the live
      // bytes of the buffers that survive (recorder-side readback cost is
      // acceptable and peak host memory stays bounded to one resource).
      auto* mem = GetState<DeviceMemoryState>(buf->BoundMemoryKey);
      const bool hostVisible =
          mem != nullptr && m_GpuReadbackHelper->IsHostVisible(physDevKey, mem->MemoryTypeIndex);
      if (hostVisible) {
        std::vector<uint8_t> probe;
        if (m_GpuReadbackHelper->ReadBuffer(deviceKey, physDevKey, queueKey, poolKey, bufKey,
                                            /*srcOffset=*/0, buf->BufferSize,
                                            GetExternalOwnership(*buf, readbackFamily), probe) &&
            ShadowFullyCoversAndMatches(*buf, *mem, probe)) {
          LOG_TRACE << "Vulkan subcapture: buffer key=" << bufKey
                    << " matches CPU shadow - excluded from content manifest "
                       "(mapped-memory restore covers it)";
          m_RestoredBufferContents.insert(bufKey);
          continue; // omit entirely: no manifest entry, no token, no staging
        }
      }

      slices.push_back({bufKey, 0, buf->BufferSize});
    }

    for (const auto& slice : slices) {
      RestoreContentManifestCommand::BufferEntry entry;
      entry.DstBufferKey = slice.BufKey;
      entry.DstOffset = slice.Offset;
      entry.Size = slice.Size;
      manifest.m_Buffers.push_back(entry);
      manifest.m_TotalBytes += slice.Size;
    }
    if (manifest.m_Buffers.empty()) {
      continue;
    }
    manifest.m_Key = m_Recorder.CreateStateRestoreKey();
    m_Recorder.Record(RestoreContentManifestSerializer(manifest));

    // Stream each surviving buffer's bytes one at a time so peak host RAM stays
    // bounded.  The manifest and the data tokens are 1:1 (compare-and-skip
    // already excluded the redundant buffers above), so emit exactly one token
    // per manifest entry.  A zero-length region is emitted only if a phase-2
    // readback unexpectedly fails after the phase-1 probe succeeded: the token
    // is still emitted so the player's token count matches the manifest and the
    // stream terminates cleanly without a separate end token.
    static char sEmptyByte = 0;
    std::unordered_set<uint64_t> failed;
    for (size_t i = 0; i < slices.size(); ++i) {
      const uint64_t bufKey = slices[i].BufKey;
      std::vector<uint8_t> data;
      auto* buf = static_cast<BufferState*>(GetState(bufKey));
      if (buf) {
        if (!m_GpuReadbackHelper->ReadBuffer(deviceKey, physDevKey, queueKey, poolKey, bufKey,
                                             slices[i].Offset, slices[i].Size,
                                             GetExternalOwnership(*buf, readbackFamily), data)) {
          LOG_WARNING << "Vulkan subcapture: GPU readback failed for buffer key=" << bufKey;
          data.clear();
          failed.insert(bufKey);
          m_RestoredBufferContents.erase(bufKey);
        } else if (!failed.contains(bufKey)) {
          m_RestoredBufferContents.insert(bufKey);
        }
      }

      RestoreContentDataCommand dataCmd;
      dataCmd.m_DeviceKey = deviceKey;
      MemoryRegions::Region region;
      region.Offset = static_cast<uint64_t>(i); // resource index, not a byte offset
      region.Size = static_cast<uint64_t>(data.size());
      region.Data = data.empty() ? &sEmptyByte : reinterpret_cast<char*>(data.data());
      dataCmd.m_Regions.Regions.push_back(region);
      dataCmd.m_Regions.Size = 1;
      dataCmd.m_Key = m_Recorder.CreateStateRestoreKey();
      m_Recorder.Record(RestoreContentDataSerializer(dataCmd));

      LOG_TRACE << "Vulkan subcapture: streamed buffer content, key=" << bufKey
                << " size=" << data.size();
    }
  }
}

void StateTrackingService::RestoreImageContents() {
  // Images are ALWAYS restored via GPU copy (see policy note above): there is no
  // configuration switch; only the technical skips below apply.
  std::unordered_map<uint64_t, std::vector<uint64_t>> imagesByDevice;

  for (const auto& [key, sp] : m_States) {
    if (sp->Destroyed) {
      continue;
    }
    if (sp->CreationCommandId != CommandId::ID_VKCREATEIMAGE) {
      continue;
    }
    if (!m_RestoredThisPass.count(key)) {
      continue;
    }

    auto* img = static_cast<ImageState*>(sp.get());
    // Skip undefined/preinitialized — nothing to copy.
    if (img->CurrentLayout == VK_IMAGE_LAYOUT_UNDEFINED ||
        img->CurrentLayout == VK_IMAGE_LAYOUT_PREINITIALIZED) {
      continue;
    }
    // Skip unbound images.
    if (img->BoundMemoryKey == 0) {
      continue;
    }
    // Disjoint multi-planar images bind each plane separately; only the last bind
    // is tracked in BoundMemoryKey, so content restore cannot verify all planes.
    if (img->Disjoint) {
      continue;
    }
    // RestoreImage has the same shape as RestoreBuffer: the image is marked
    // restored and reported as success even when its bound memory could not be
    // restored, in which case no vkBindImageMemory was emitted and the image
    // has no memory on replay.  vkCmdCopyBufferToImage into it would be
    // invalid, so exclude it from content restore.
    if (!m_RestoredThisPass.count(img->BoundMemoryKey)) {
      LOG_WARNING << "Vulkan subcapture: skipping image content restore for image key=" << key
                  << " because bound memory key=" << img->BoundMemoryKey << " was not restored";
      continue;
    }
    // Multisampled images cannot be copied with vkCmdCopyImageToBuffer.
    if (img->Samples != VK_SAMPLE_COUNT_1_BIT) {
      continue;
    }
    // Skip images without VK_IMAGE_USAGE_TRANSFER_SRC_BIT -- cannot use as copy source.
    // UsageFlags is the usage as recorded, which is the application's plus the
    // TRANSFER_SRC that CaptureCustomizationLayer::Pre(vkCreateImageCommand&) promotes onto
    // every image allowed to carry it.  That guard skips transient attachments
    // (VUID-VkImageCreateInfo-usage-00963), so this test keeps them out of content restore
    // too, which is what lets RestoreImage skip the TRANSFER_DST promotion for them; the
    // two sides must stay in step, and an explicit transient test here would be
    // unreachable.
    // There is deliberately no matching VK_IMAGE_USAGE_TRANSFER_DST_BIT check,
    // even though the player's upload needs that bit
    // (VUID-vkCmdCopyBufferToImage-dstImage-00177,
    // VUID-VkImageMemoryBarrier-oldLayout-01213): RestoreImage ORs TRANSFER_DST
    // into the vkCreateImage it re-emits, so the image the second player copies
    // into always has it.  Testing UsageFlags here would skip images that restore
    // correctly.
    if (!(img->UsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
      continue;
    }
    // Skip zero-size images.
    if (img->Extent.width == 0 || img->Extent.height == 0) {
      continue;
    }

    // Images are ALWAYS GPU-copied regardless of host-visibility: an
    // OPTIMAL-tiled image cannot be reconstructed from raw host bytes (the
    // shadow / mapped-memory path), and GPU-written content is invisible to the
    // CPU-write tracker.  This matches the legacy backend's always-copy policy.
    imagesByDevice[img->ParentKey].push_back(key);
  }

  for (auto& [deviceKey, imgKeys] : imagesByDevice) {
    uint64_t queueKey = 0, poolKey = 0;
    if (!::gits::vulkan::FindQueueAndPool(m_States, deviceKey, queueKey, poolKey)) {
      LOG_WARNING << "Vulkan subcapture: skipping image content restore for device key="
                  << deviceKey << " (no queue and command pool with matching queue family indices)";
      continue;
    }
    if (!m_RestoredThisPass.count(queueKey) || !m_RestoredThisPass.count(poolKey)) {
      LOG_WARNING << "Vulkan subcapture: queue or pool was not restored, skipping image "
                     "content restore for device key="
                  << deviceKey;
      continue;
    }

    auto* devState = GetState<ObjectState>(deviceKey);
    uint64_t physDevKey = devState ? devState->ParentKey : 0;
    if (!physDevKey) {
      continue;
    }

    // FindQueueAndPool returns the first family that pairs a queue with a pool,
    // which need not be a graphics one, and a depth/stencil
    // vkCmdCopyImageToBuffer is only legal when the family the readback command
    // pool was created on supports graphics
    // (VUID-vkCmdCopyImageToBuffer-commandBuffer-10216).  Resolve that family's
    // capabilities once here so the image loop below can route what it must not
    // read back on this pair.  When the family cannot be identified we cannot
    // show the copy to be illegal, and the readback family is almost always a
    // universal one, so nothing is rerouted on a suspicion.
    uint32_t readbackFamily = UINT32_MAX;
    if (auto* poolState = GetState<CommandPoolState>(poolKey)) {
      readbackFamily = poolState->QueueFamilyIndex;
    }
    std::vector<VkQueueFamilyProperties> queueFamilyProps;
    if (!m_GpuReadbackHelper->GetQueueFamilyProperties(physDevKey, queueFamilyProps)) {
      queueFamilyProps.clear();
    }
    bool readbackFamilyHasGraphics = true;
    if (readbackFamily != UINT32_MAX && readbackFamily < queueFamilyProps.size()) {
      readbackFamilyHasGraphics =
          (queueFamilyProps[readbackFamily].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
    }

    // A graphics-capable restored pair is used when the default readback family
    // lacks graphics (depth/stencil copies) or when an image cannot legally be
    // submitted on the readback family due to sharing mode / ownership.
    uint64_t graphicsQueueKey = 0, graphicsPoolKey = 0;
    uint32_t graphicsFamily = UINT32_MAX;
    if (FindGraphicsQueueAndPool(m_States, deviceKey, queueFamilyProps, m_RestoredThisPass,
                                 graphicsQueueKey, graphicsPoolKey, graphicsFamily)) {
      if (!readbackFamilyHasGraphics) {
        LOG_INFO << "Vulkan subcapture: content-restore queue family=" << readbackFamily
                 << " on device key=" << deviceKey
                 << " does not support VK_QUEUE_GRAPHICS_BIT, so depth/stencil images are read "
                    "back and restored through graphics-capable queue family="
                 << graphicsFamily << " instead";
      }
    }
    const bool haveGraphicsPair = graphicsQueueKey != 0 && graphicsPoolKey != 0;

    // Every other restored (queueKey, poolKey) pair on this device, keyed by
    // family, for images that the default readback pair and the graphics
    // fallback pair both cannot legally read (e.g. a color image EXCLUSIVE to
    // some other restored transfer-family pair, or a CONCURRENT image that
    // does not list either family).  readbackFamily / graphicsFamily are
    // tried first below and are not special-cased out of this map: looking
    // them up here again is harmless, it just repeats a check already done.
    const std::map<uint32_t, std::pair<uint64_t, uint64_t>> allFamilyPairs =
        FindAllRestoredQueueAndPools(m_States, deviceKey, m_RestoredThisPass);

    // Group images by the restored family each will use for *both* the
    // recorder's own readback and the manifest the player later replays the
    // upload through, so the two can never disagree about which family does
    // the copy.  Depth/stencil aspects additionally require the chosen family
    // to support VK_QUEUE_GRAPHICS_BIT (VUID-vkCmdCopyImageToBuffer-
    // commandBuffer-10216); color aspects do not.
    std::map<uint32_t, std::vector<uint64_t>> groupsByFamily;
    for (uint64_t imgKey : imgKeys) {
      auto* img = static_cast<ImageState*>(GetState(imgKey));
      if (!img) {
        continue;
      }
      const VkImageAspectFlags aspectMask = AspectMaskForFormat(img->Format, img->Disjoint);
      const bool depthStencil =
          (aspectMask & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;

      // An EXCLUSIVE image released to an external queue family belongs to no Vulkan family, so
      // the readback acquires it on whichever family reads it.
      const bool acquiredForReadback =
          img->SharingMode == VK_SHARING_MODE_EXCLUSIVE && IsReleasedToExternal(*img);
      auto familyIsUsable = [&](uint32_t family) {
        if (family == UINT32_MAX ||
            (!acquiredForReadback && !MaySubmitImageOperationOnQueueFamily(*img, family))) {
          return false;
        }
        // Family properties are required regardless of aspect: a
        // video-decode/encode- or sparse-binding-only family owning the
        // image must not be selected just because MaySubmit allowed it.
        if (family >= queueFamilyProps.size()) {
          return false;
        }
        const VkQueueFlags flags = queueFamilyProps[family].queueFlags;
        // GRAPHICS and COMPUTE queues implicitly support transfer commands
        // even without VK_QUEUE_TRANSFER_BIT set (Vulkan spec, "Queues"),
        // so any of the three makes the family usable for the copy itself.
        constexpr VkQueueFlags kImpliesTransfer =
            VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
        if ((flags & kImpliesTransfer) == 0) {
          return false;
        }
        return !depthStencil || (flags & VK_QUEUE_GRAPHICS_BIT) != 0;
      };

      uint32_t chosenFamily = UINT32_MAX;
      if (familyIsUsable(readbackFamily)) {
        chosenFamily = readbackFamily;
      } else if (haveGraphicsPair && familyIsUsable(graphicsFamily)) {
        chosenFamily = graphicsFamily;
      } else {
        for (const auto& entry : allFamilyPairs) {
          if (familyIsUsable(entry.first)) {
            chosenFamily = entry.first;
            break;
          }
        }
      }

      if (chosenFamily == UINT32_MAX) {
        std::ostringstream reason;
        reason << "Vulkan subcapture: image key=" << imgKey
               << " cannot be read back on any restored queue family compatible with its "
                  "sharing mode/ownership on device key="
               << deviceKey;
        if (depthStencil) {
          reason << " (depth/stencil aspect additionally requires a graphics-capable family)";
        }
        // Without the ownership state there is no way to tell an unrestored owner family from a
        // mid-transfer image, and the two need completely different fixes.
        reason << " [sharingMode=" << static_cast<uint32_t>(img->SharingMode)
               << " exclusiveOwnerFamily=" << img->ExclusiveOwnerFamily
               << " pending=" << img->ExclusiveOwnershipPending
               << " mixed=" << img->ExclusiveOwnershipMixed
               << " concurrentFamilies=" << img->ConcurrentFamilies.size() << "]";
        reason << " - excluded from content restore, its contents will not be restored";
        LOG_WARNING << reason.str();
        continue;
      }
      groupsByFamily[chosenFamily].push_back(imgKey);
    }

    // Builds one manifest naming (targetQueueKey, targetPoolKey) for every
    // image in `keys`, then streams each image's readback bytes as one data
    // token per manifest entry (zero-length on failure), so the player can
    // detect stream completion by counting tokens without a separate end
    // token.  Because the manifest and the readback below always use the
    // same pair, the player's upload copy runs on a family known to support
    // it.
    static char sEmptyByte = 0;
    auto emitGroup = [&](const std::vector<uint64_t>& keys, uint64_t targetQueueKey,
                         uint64_t targetPoolKey, uint32_t family) {
      if (keys.empty()) {
        return;
      }
      RestoreContentManifestCommand manifest;
      manifest.m_DeviceKey = deviceKey;
      manifest.m_PhysDevKey = physDevKey;
      manifest.m_QueueKey = targetQueueKey;
      manifest.m_CommandPoolKey = targetPoolKey;

      std::vector<uint64_t> orderedKeys;
      for (uint64_t imgKey : keys) {
        auto* img = static_cast<ImageState*>(GetState(imgKey));
        if (!img) {
          continue;
        }
        RestoreContentManifestCommand::ImageEntry entry;
        entry.Size = m_GpuReadbackHelper->GetImageStagingLayout(
            img->Format, img->Extent, img->MipLevels, img->ArrayLayers, entry.Regions);
        if (entry.Size == 0 || entry.Regions.empty()) {
          continue;
        }
        entry.DstImageKey = imgKey;
        entry.Format = static_cast<uint32_t>(img->Format);
        entry.FinalLayout = static_cast<uint32_t>(img->CurrentLayout);
        entry.AspectMask = static_cast<uint32_t>(AspectMaskForFormat(img->Format, img->Disjoint));
        manifest.m_Images.push_back(std::move(entry));
        manifest.m_TotalBytes += manifest.m_Images.back().Size;
        orderedKeys.push_back(imgKey);
      }
      if (manifest.m_Images.empty()) {
        return;
      }
      manifest.m_Key = m_Recorder.CreateStateRestoreKey();
      m_Recorder.Record(RestoreContentManifestSerializer(manifest));

      // One request per manifest entry, read back in batches. The sink fires once per
      // request in manifest order, so the one-data-token-per-entry pairing the player
      // relies on holds whether or not an individual image could be read.
      std::vector<IGpuReadbackHelper::ImageReadbackRequest> requests;
      requests.reserve(orderedKeys.size());
      for (uint64_t imgKey : orderedKeys) {
        auto* img = static_cast<ImageState*>(GetState(imgKey));
        IGpuReadbackHelper::ImageReadbackRequest req;
        req.ImageKey = imgKey;
        if (img) {
          req.Format = img->Format;
          req.Extent = img->Extent;
          req.MipLevels = img->MipLevels;
          req.ArrayLayers = img->ArrayLayers;
          req.Samples = img->Samples;
          req.CurrentLayout = img->CurrentLayout;
          req.Disjoint = img->Disjoint;
          req.Ownership = GetExternalOwnership(*img, family);
        } else {
          req.Extent = {}; // zero extent - the helper reports it as unreadable
        }
        requests.push_back(req);
      }

      m_GpuReadbackHelper->ReadImages(
          deviceKey, physDevKey, targetQueueKey, targetPoolKey, requests,
          [&](size_t i, const uint8_t* data, VkDeviceSize size) {
            const uint64_t imgKey = orderedKeys[i];
            if (data == nullptr) {
              LOG_WARNING << "Vulkan subcapture: GPU readback failed for image key=" << imgKey;
              size = 0;
            } else if (auto* img = static_cast<ImageState*>(GetState(imgKey))) {
              // The player's upload leaves the image in its tracked layout, owned by
              // `family`, so EmitImageLayoutTransitions must skip it unless it
              // releases it to an external queue family.
              img->ContentRestored = true;
              img->ContentRestoreFamily = family;
            }

            RestoreContentDataCommand dataCmd;
            dataCmd.m_DeviceKey = deviceKey;
            MemoryRegions::Region region;
            region.Offset = static_cast<uint64_t>(i); // resource index, not a byte offset
            region.Size = static_cast<uint64_t>(size);
            // The serializer copies the bytes in its constructor, so pointing straight at
            // the staging mapping is safe and saves a copy of every image.
            region.Data = (data == nullptr)
                              ? &sEmptyByte
                              : const_cast<char*>(reinterpret_cast<const char*>(data));
            dataCmd.m_Regions.Regions.push_back(region);
            dataCmd.m_Regions.Size = 1;
            dataCmd.m_Key = m_Recorder.CreateStateRestoreKey();
            m_Recorder.Record(RestoreContentDataSerializer(dataCmd));

            LOG_TRACE << "Vulkan subcapture: streamed image content, key=" << imgKey
                      << " size=" << size;
          });
    };

    for (const auto& [family, keys] : groupsByFamily) {
      uint64_t targetQueueKey = 0, targetPoolKey = 0;
      if (family == readbackFamily) {
        targetQueueKey = queueKey;
        targetPoolKey = poolKey;
      } else if (haveGraphicsPair && family == graphicsFamily) {
        targetQueueKey = graphicsQueueKey;
        targetPoolKey = graphicsPoolKey;
      } else if (auto it = allFamilyPairs.find(family); it != allFamilyPairs.end()) {
        targetQueueKey = it->second.first;
        targetPoolKey = it->second.second;
      } else {
        continue; // unreachable: chosenFamily always came from one of the above
      }
      emitGroup(keys, targetQueueKey, targetPoolKey, family);
    }
  }
}

void StateTrackingService::CheckReportedContentsRestored() const {
  for (const ReportedContents& reported : m_ReportedContents) {
    const auto state = m_States.find(reported.ResourceKey);
    if (state == m_States.end()) {
      continue;
    }
    const bool buffer = state->second->CreationCommandId == CommandId::ID_VKCREATEBUFFER;
    const bool restored = buffer
                              ? static_cast<const BufferState&>(*state->second).ContentRestored ||
                                    m_RestoredBufferContents.contains(reported.ResourceKey)
                              : static_cast<const ImageState&>(*state->second).ContentRestored;
    if (restored ||
        !stream::SubcaptureSession::Get().IsContentRequired(
            stream::MakeObjectId(stream::VulkanObjectKind::DeviceMemory, reported.MemoryKey),
            {reported.Offset, reported.Size})) {
      continue;
    }
    throw std::runtime_error(
        "Subcapture of this range is not supported: the contents of the Vulkan " +
        std::string(buffer ? "buffer " : "image ") + std::to_string(reported.ResourceKey) +
        ", bound at bytes " + std::to_string(reported.Offset) + " to " +
        std::to_string(reported.Offset + reported.Size) + " of the exported memory " +
        std::to_string(reported.MemoryKey) +
        ", could not be restored, and OpenGL objects with storage in that memory rely on them. "
        "The warnings above name the cause.");
  }
}

// ---------------------------------------------------------------------------
// EmitRawCommand
// ---------------------------------------------------------------------------

void StateTrackingService::EmitRawCommand(CommandId id,
                                          const std::vector<char>& encoded,
                                          bool keepRecordedKey) {
  if (encoded.empty()) {
    return;
  }
  // Every generated Command's Encode()/Decode() writes m_Key (a GITSKey, i.e. a plain
  // 8-byte scalar with no variable-length encoding) as the very first field, followed
  // by m_ThreadId - see e.g. Encode(const vkCmdDrawCommand&, char*) and
  // Encode(const vkCmdBindVertexBuffersCommand&, char*) in commandCodersAuto.cpp, which
  // both start with Encode(dest, offset, command.m_Key) at offset 0. That layout is
  // universal across every CommandId, so the original captured key - which belongs to a
  // different stream position/thread and is misleading on a command now being replayed
  // during state restore (see EMIT_DECODED above for the same reasoning) - can be
  // overwritten in place here without a per-type decode/re-encode round trip.
  std::vector<char> rekeyed = encoded;
  if (!keepRecordedKey && rekeyed.size() >= sizeof(GITSKey)) {
    GITSKey freshKey = m_Recorder.CreateStateRestoreKey();
    std::memcpy(rekeyed.data(), &freshKey, sizeof(GITSKey));
  }
  class RawSerializer : public stream::CommandSerializer {
  public:
    RawSerializer(CommandId cmdId, const std::vector<char>& data) : m_CmdId(cmdId) {
      // Base class m_DataSize is uint64_t; preserve full size to avoid
      // silently truncating very large encoded blobs.
      m_DataSize = static_cast<uint64_t>(data.size());
      m_Data.reset(new char[data.size()]);
      std::memcpy(m_Data.get(), data.data(), data.size());
    }
    uint32_t Id() const override {
      return static_cast<uint32_t>(m_CmdId);
    }

  private:
    CommandId m_CmdId;
  };
  m_Recorder.Record(RawSerializer(id, rekeyed));
}

} // namespace vulkan
} // namespace gits

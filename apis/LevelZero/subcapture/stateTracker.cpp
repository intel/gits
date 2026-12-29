// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "stateTracker.h"
#include "imageService.h"

#include <algorithm>
#include <cstring>
#include <string_view>
#include <type_traits>

namespace gits::levelzero {

namespace {

bool Contains(std::string_view text, std::string_view part) {
  return text.find(part) != std::string_view::npos;
}

// Whether the command finds drivers, devices or functions, whose handles the player learns from
// it.
bool IsDiscovery(std::string_view name) {
  // Of Sysman only the calls that give handles: the others, which an application may poll, give
  // nothing a later command of the stream uses.
  if (name.starts_with("zes")) {
    return name == "zesInit" || name == "zesDriverGet" || name == "zesDeviceGet" ||
           name.starts_with("zesDeviceEnum") || name == "zesDriverEnumInfoLogsExt" ||
           name == "zesDeviceGetCardPowerDomain" || name == "zesDriverGetDeviceByUuidExp" ||
           name == "zesDriverGetExtensionFunctionAddress";
  }
  return name == "zeInit" || name == "zeInitDrivers" || name == "zeDriverGet" ||
         name == "zeDeviceGet" || name == "zeDeviceGetSubDevices" ||
         name == "zeDeviceGetRootDevice" || name == "zeDriverGetDefaultContext" ||
         name == "zerGetDefaultContext" || name == "zeDeviceGetFabricVertexExp" ||
         name == "zeFabricVertexGetExp" || name == "zeFabricVertexGetSubVerticesExp" ||
         name == "zeFabricEdgeGetExp" || name == "zeFabricEdgeGetVerticesExp" ||
         name == "zetMetricGroupGet" || name == "zetMetricGet" ||
         name == "zetMetricProgrammableGetExp" || name == "zeDriverGetExtensionFunctionAddress" ||
         name == "zerTranslateDeviceHandleToIdentifier" ||
         name == "zerTranslateIdentifierToDeviceHandle";
}

// Whether the command changes no state that a later command of the stream sees.
bool IsStateless(std::string_view name) {
  // A later command may open the handle an export gave, which the restore cannot export again,
  // or use the object a command created, which the restore does not create.
  if (Contains(name, "GetIpcHandle") || Contains(name, "Create")) {
    return false;
  }
  // A setting of Sysman, such as a power limit, changes how the device runs what follows, and
  // the restore does not set it again.
  if (name.starts_with("zes") && !Contains(name, "Get")) {
    for (const std::string_view part : {"Set", "Reset", "Clear", "Flash", "RunTests", "Update"}) {
      if (Contains(name, part)) {
        return false;
      }
    }
  }
  // The launches and copies of an immediate list change memory and events, which the restore
  // reads from the replay.
  for (const std::string_view part :
       {"Get", "Query", "Suggest", "Synchronize", "Status", "CanAccessPeer", "Validate",
        "IsImmediate", "IsMutable", "IsGraphCapture", "IsEmpty", "Check"}) {
    if (Contains(name, part)) {
      return true;
    }
  }
  return name.starts_with("zes") || name == "zeCommandListImmediateAppendCommandListsExp" ||
         name == "zeCommandListImmediateAppendCommandListsWithParameters" ||
         name == "zeCommandQueueExecuteCommandLists" || name == "zeContextSystemBarrier" ||
         name == "zeEventHostSignal" || name == "zeEventHostReset" || name == "zeFenceReset" ||
         name == "zeMemPutIpcHandle" || name == "zeEventPoolPutIpcHandle" ||
         name == "zeContextMakeImageResident" || name == "zeContextEvictImage";
}

template <typename T>
GITSKey KeyOf(const HandleArrayArgument<T>& handles) {
  return handles.Key.empty() ? 0 : handles.Key[0];
}

template <typename T>
void* HandleOf(const HandleArrayArgument<T>& handles) {
  return handles.Value.empty() ? nullptr : handles.Value[0];
}

class ExternalHandleFinder : public HandleVisitor {
public:
  bool Imports{};
  bool Exports{};

  void Visit(std::type_index, const void*, GITSKey&) override {}
  void Visit(ExternalHandleArgument&) override {
    Imports = true;
  }
  void Visit(ExportedHandleArgument& arg) override {
    Exports = Exports || arg.HasValue;
  }
};

// Whether the description of an allocation imports memory from a handle.
template <typename T>
bool ImportsMemory(StructArrayArgument<T> desc) {
  ExternalHandleFinder finder;
  VisitHandles(finder, desc);
  return finder.Imports;
}

// Whether the driver exported a Windows handle of memory through its properties.
bool ExportsMemory(StructArrayArgument<ze_memory_allocation_properties_t> properties) {
  ExternalHandleFinder finder;
  VisitHandles(finder, properties);
  return finder.Exports;
}

// The 8-byte words of the bytes of a kernel argument, each of which may be an address.
std::vector<uint64_t> Words(const std::vector<uint8_t>& bytes) {
  std::vector<uint64_t> words(bytes.size() / sizeof(uint64_t));
  if (!words.empty()) {
    std::memcpy(words.data(), bytes.data(), words.size() * sizeof(uint64_t));
  }
  return words;
}

// The kernels an appended command launches, and the objects and addresses it uses.
template <typename CommandT>
MemoryAdvice AdviceOf(const CommandT& command) {
  return {{command.m_hDevice.Key, command.m_hDevice.Value},
          command.m_ptr.Value,
          command.m_size.Value,
          command.m_advice.Value};
}

template <typename CommandT>
void CollectUses(const CommandT& command, std::vector<GITSKey>& kernels, ListCommand& appended) {
  const auto add = [&](GITSKey key) {
    if (key != 0) {
      appended.Uses.push_back(key);
    }
  };
  // `bytes` is 0 where the command does not tell how many it uses.
  const auto address = [&](const MemoryArgument& memory, uint64_t bytes) {
    appended.Addresses.push_back(memory.Value);
    if (bytes != 0) {
      appended.Ranges.emplace_back(memory.Value, bytes);
    }
  };
  // The address of a copy of a region, and the bytes of the region from it.
  const auto region = [&](const MemoryArgument& memory, const auto& regions, uint32_t pitch,
                          uint32_t slicePitch) {
    appended.Addresses.push_back(memory.Value);
    if (!regions.Value.empty()) {
      const auto [offset, bytes] = CopyRegionHostBytes(regions.Value[0].m_Value, pitch, slicePitch);
      // The region may start where memory was freed, past what was allocated there since.
      appended.Addresses.push_back(memory.Value + offset);
      appended.Ranges.emplace_back(memory.Value + offset, bytes);
    }
  };
  // The size of a copy, a fill or an advice.
  uint64_t size = 0;
  if constexpr (requires { command.m_size; }) {
    size = command.m_size.Value;
  } else if constexpr (std::is_same_v<CommandT, zeCommandListAppendWriteGlobalTimestampCommand>) {
    size = sizeof(uint64_t);
  }
  if constexpr (requires { command.m_dstRegion; }) {
    region(command.m_dstptr, command.m_dstRegion, command.m_dstPitch.Value,
           command.m_dstSlicePitch.Value);
    region(command.m_srcptr, command.m_srcRegion, command.m_srcPitch.Value,
           command.m_srcSlicePitch.Value);
  } else if constexpr (requires { command.m_pOffsets; }) {
    // The timestamps of events, written one after another or at the offsets.
    const uint64_t events = command.m_numEvents.Value;
    address(command.m_dstptr,
            command.m_pOffsets.Value == 0 ? events * sizeof(ze_kernel_timestamp_result_t) : 0);
    address(command.m_pOffsets, events * sizeof(size_t));
  } else {
    if constexpr (requires { command.m_dstptr; }) {
      address(command.m_dstptr, size);
    }
    if constexpr (requires { command.m_srcptr; }) {
      address(command.m_srcptr, size);
    }
  }
  if constexpr (requires { command.m_ptr; }) {
    address(command.m_ptr, size);
  }
  if constexpr (requires { command.m_pCountBuffer; }) {
    address(command.m_pCountBuffer, sizeof(uint32_t));
  }
  if constexpr (requires { command.m_pLaunchArgumentsBuffer; }) {
    uint64_t launches = 1;
    if constexpr (requires { command.m_numKernels; }) {
      launches = command.m_numKernels.Value;
    }
    address(command.m_pLaunchArgumentsBuffer, launches * sizeof(ze_group_count_t));
  }
  if constexpr (requires { command.m_pRanges; }) {
    const std::vector<uint64_t>& sizes = command.m_pRangeSizes.Data;
    for (size_t i = 0; i < command.m_pRanges.Value.size(); ++i) {
      appended.Addresses.push_back(command.m_pRanges.Value[i]);
      if (i < sizes.size()) {
        appended.Ranges.emplace_back(command.m_pRanges.Value[i], sizes[i]);
      }
    }
  }
  if constexpr (requires { command.m_hKernel; }) {
    kernels.push_back(command.m_hKernel.Key);
  }
  if constexpr (requires { command.m_phKernels; }) {
    kernels.insert(kernels.end(), command.m_phKernels.Key.begin(), command.m_phKernels.Key.end());
  }
  if constexpr (requires { command.m_hEvent; }) {
    add(command.m_hEvent.Key);
  }
  if constexpr (requires { command.m_hSignalEvent; }) {
    add(command.m_hSignalEvent.Key);
  }
  if constexpr (requires { command.m_phEvents; }) {
    std::ranges::for_each(command.m_phEvents.Key, add);
  }
  if constexpr (requires { command.m_phWaitEvents; }) {
    std::ranges::for_each(command.m_phWaitEvents.Key, add);
  }
  if constexpr (requires { command.m_hDstImage; }) {
    add(command.m_hDstImage.Key);
  }
  if constexpr (requires { command.m_hSrcImage; }) {
    add(command.m_hSrcImage.Key);
  }
  if constexpr (requires { command.m_hContextSrc; }) {
    appended.SourceContext = command.m_hContextSrc.Key;
  }
  if constexpr (requires { command.m_advice; }) {
    appended.Advice = AdviceOf(command);
  }
  std::ranges::for_each(kernels, add);
}

} // namespace

#define GITS_APPEND_COMMANDS(X)                                                                    \
  X(zeCommandListAppendWriteGlobalTimestamp)                                                       \
  X(zeCommandListAppendBarrier)                                                                    \
  X(zeCommandListAppendMemoryRangesBarrier)                                                        \
  X(zeCommandListAppendMemoryCopy)                                                                 \
  X(zeCommandListAppendMemoryCopyWithParameters)                                                   \
  X(zeCommandListAppendMemoryFill)                                                                 \
  X(zeCommandListAppendMemoryFillWithParameters)                                                   \
  X(zeCommandListAppendMemoryCopyRegion)                                                           \
  X(zeCommandListAppendMemoryCopyFromContext)                                                      \
  X(zeCommandListAppendImageCopy)                                                                  \
  X(zeCommandListAppendImageCopyRegion)                                                            \
  X(zeCommandListAppendImageCopyToMemory)                                                          \
  X(zeCommandListAppendImageCopyFromMemory)                                                        \
  X(zeCommandListAppendImageCopyToMemoryExt)                                                       \
  X(zeCommandListAppendImageCopyFromMemoryExt)                                                     \
  X(zeCommandListAppendMemoryPrefetch)                                                             \
  X(zeCommandListAppendMemAdvise)                                                                  \
  X(zeCommandListAppendSignalEvent)                                                                \
  X(zeCommandListAppendSignalEventWithParameters)                                                  \
  X(zeCommandListAppendWaitOnEvents)                                                               \
  X(zeCommandListAppendWaitOnEventsWithParameters)                                                 \
  X(zeCommandListAppendEventReset)                                                                 \
  X(zeCommandListAppendQueryKernelTimestamps)                                                      \
  X(zeCommandListAppendLaunchKernel)                                                               \
  X(zeCommandListAppendLaunchKernelWithParameters)                                                 \
  X(zeCommandListAppendLaunchCooperativeKernel)                                                    \
  X(zeCommandListAppendLaunchKernelIndirect)                                                       \
  X(zeCommandListAppendLaunchMultipleKernelsIndirect)

void StateTracker::Track(const Command& command, const char* data, uint64_t size) {
  const std::string_view name = command.GetName();
  switch (command.GetId()) {
  case CommandId::ID_META_MEMORY_UPDATE:
  case CommandId::ID_META_BLOCKING_CALL_RETURNED:
    return;
  case CommandId::ID_META_UNSUPPORTED_COMMAND:
    SetUnsupported(command);
    return;
  default:
    break;
  }
  const std::optional<ze_result_t> result = command.GetResult();
  if (result && *result != ZE_RESULT_SUCCESS) {
    // A module that failed to build gives its log all the same, which no restore creates.
    if (command.GetId() == CommandId::ID_ZEMODULECREATE) {
      const auto& create = static_cast<const zeModuleCreateCommand&>(command);
      if (const GITSKey log = KeyOf(create.m_phBuildLog); log != 0) {
        Add(log, ObjectType::BuildLog, HandleOf(create.m_phBuildLog), nullptr).Context =
            Context(create.m_hContext);
      }
    }
    return;
  }

  if (name.starts_with("zeCommandListAppend")) {
    // A copy from another context may be what first names the default context of a driver.
    if (command.GetId() == CommandId::ID_ZECOMMANDLISTAPPENDMEMORYCOPYFROMCONTEXT) {
      Context(static_cast<const zeCommandListAppendMemoryCopyFromContextCommand&>(command)
                  .m_hContextSrc);
    }
#define GITS_APPEND_TRACK(NAME)                                                                    \
  if (name == #NAME) {                                                                             \
    const auto& append = static_cast<const NAME##Command&>(command);                               \
    std::vector<GITSKey> kernels;                                                                  \
    ListCommand appended;                                                                          \
    CollectUses(append, kernels, appended);                                                        \
    Appended(append.m_hCommandList.Key, command, data, size, kernels, std::move(appended));        \
    return;                                                                                        \
  }
    GITS_APPEND_COMMANDS(GITS_APPEND_TRACK)
#undef GITS_APPEND_TRACK
  }

  switch (command.GetId()) {
  case CommandId::ID_ZEDEVICEGET: {
    const auto& get = static_cast<const zeDeviceGetCommand&>(command);
    if (!get.m_phDevices.Value.empty() && !get.m_phDevices.Key.empty()) {
      const TrackedDevice first{get.m_phDevices.Key[0], get.m_phDevices.Value[0]};
      m_DriverDevices.try_emplace(get.m_hDriver.Value, first);
      if (!m_Device) {
        m_Device = first;
      }
    }
    break;
  }
  case CommandId::ID_ZEDRIVERGETDEFAULTCONTEXT: {
    const auto& get = static_cast<const zeDriverGetDefaultContextCommand&>(command);
    m_ContextDrivers[get.m_Return.Key] = get.m_hDriver.Value;
    break;
  }
  case CommandId::ID_ZECONTEXTCREATE: {
    const auto& create = static_cast<const zeContextCreateCommand&>(command);
    AddContext(KeyOf(create.m_phContext), HandleOf(create.m_phContext), Keep(command, data, size));
    m_ContextDrivers[KeyOf(create.m_phContext)] = create.m_hDriver.Value;
    return;
  }
  case CommandId::ID_ZECONTEXTCREATEEX: {
    const auto& create = static_cast<const zeContextCreateExCommand&>(command);
    AddContext(KeyOf(create.m_phContext), HandleOf(create.m_phContext), Keep(command, data, size));
    m_ContextDrivers[KeyOf(create.m_phContext)] = create.m_hDriver.Value;
    // The context may be of some devices of the driver only.
    if (TrackedObject* context = Find(KeyOf(create.m_phContext));
        context != nullptr && !create.m_phDevices.Value.empty() &&
        !create.m_phDevices.Key.empty()) {
      context->Device = {create.m_phDevices.Key[0], create.m_phDevices.Value[0]};
    }
    return;
  }
  case CommandId::ID_ZECONTEXTDESTROY:
    Remove(static_cast<const zeContextDestroyCommand&>(command).m_hContext.Key);
    return;
  case CommandId::ID_ZECOMMANDQUEUECREATE: {
    const auto& create = static_cast<const zeCommandQueueCreateCommand&>(command);
    TrackedObject& queue = Add(KeyOf(create.m_phCommandQueue), ObjectType::Queue,
                               HandleOf(create.m_phCommandQueue), Keep(command, data, size));
    queue.Context = Context(create.m_hContext);
    queue.Device = {create.m_hDevice.Key, create.m_hDevice.Value};
    if (!create.m_desc.Value.empty()) {
      queue.Ordinal = create.m_desc.Value[0].m_ordinal.Value;
    }
    return;
  }
  case CommandId::ID_ZECOMMANDQUEUEDESTROY:
    Remove(static_cast<const zeCommandQueueDestroyCommand&>(command).m_hCommandQueue.Key);
    return;
  case CommandId::ID_ZECOMMANDLISTCREATE: {
    const auto& create = static_cast<const zeCommandListCreateCommand&>(command);
    TrackedObject& list = Add(KeyOf(create.m_phCommandList), ObjectType::CommandList,
                              HandleOf(create.m_phCommandList), Keep(command, data, size));
    list.Context = Context(create.m_hContext);
    list.Device = {create.m_hDevice.Key, create.m_hDevice.Value};
    return;
  }
  case CommandId::ID_ZECOMMANDLISTCREATEIMMEDIATE: {
    const auto& create = static_cast<const zeCommandListCreateImmediateCommand&>(command);
    TrackedObject& object = Add(KeyOf(create.m_phCommandList), ObjectType::CommandList,
                                HandleOf(create.m_phCommandList), Keep(command, data, size));
    object.Context = Context(create.m_hContext);
    object.Device = {create.m_hDevice.Key, create.m_hDevice.Value};
    object.Immediate = true;
    return;
  }
  case CommandId::ID_ZECOMMANDLISTCREATECLONEEXP: {
    // The restore cannot clone. The clone is tracked for what is appended to it later.
    SetUnsupported(command);
    const auto& clone = static_cast<const zeCommandListCreateCloneExpCommand&>(command);
    const auto source = m_Objects.find(clone.m_hCommandList.Key);
    const GITSKey key = KeyOf(clone.m_phClonedCommandList);
    if (source != m_Objects.end() && key != 0) {
      TrackedObject copy = source->second;
      copy.Handle = HandleOf(clone.m_phClonedCommandList);
      m_Objects[key] = std::move(copy);
    }
    return;
  }
  case CommandId::ID_ZECOMMANDLISTDESTROY:
    Remove(static_cast<const zeCommandListDestroyCommand&>(command).m_hCommandList.Key);
    return;
  case CommandId::ID_ZECOMMANDLISTCLOSE:
    SetState(static_cast<const zeCommandListCloseCommand&>(command).m_hCommandList.Key,
             StateSlot::Closed, 0, Keep(command, data, size));
    return;
  case CommandId::ID_ZECOMMANDLISTRESET: {
    const GITSKey key = static_cast<const zeCommandListResetCommand&>(command).m_hCommandList.Key;
    if (TrackedObject* list = Find(key)) {
      list->Contents.clear();
      list->Mutable = false;
      list->State.erase({StateSlot::Closed, 0});
    }
    return;
  }
  case CommandId::ID_ZECOMMANDLISTGETNEXTCOMMANDIDEXP:
    MarkMutable(
        static_cast<const zeCommandListGetNextCommandIdExpCommand&>(command).m_hCommandList.Key);
    return;
  case CommandId::ID_ZECOMMANDLISTGETNEXTCOMMANDIDWITHKERNELSEXP:
    MarkMutable(static_cast<const zeCommandListGetNextCommandIdWithKernelsExpCommand&>(command)
                    .m_hCommandList.Key);
    return;
  case CommandId::ID_ZECOMMANDLISTGETNEXTCOMMANDIDEXT:
    MarkMutable(
        static_cast<const zeCommandListGetNextCommandIdExtCommand&>(command).m_hCommandList.Key);
    return;
  case CommandId::ID_ZECOMMANDLISTGETNEXTCOMMANDIDWITHKERNELSEXT:
    MarkMutable(static_cast<const zeCommandListGetNextCommandIdWithKernelsExtCommand&>(command)
                    .m_hCommandList.Key);
    return;
  case CommandId::ID_ZEMODULECREATE: {
    const auto& create = static_cast<const zeModuleCreateCommand&>(command);
    const GITSKey module = KeyOf(create.m_phModule);
    const RecordedPtr creation = Keep(command, data, size);
    const GITSKey context = Context(create.m_hContext);
    Add(module, ObjectType::Module, HandleOf(create.m_phModule), creation).Context = context;
    if (const GITSKey log = KeyOf(create.m_phBuildLog); log != 0) {
      TrackedObject& object =
          Add(log, ObjectType::BuildLog, HandleOf(create.m_phBuildLog), creation);
      object.Context = context;
      object.Parent = module;
    }
    return;
  }
  case CommandId::ID_ZEMODULEDESTROY:
    Remove(static_cast<const zeModuleDestroyCommand&>(command).m_hModule.Key);
    return;
  case CommandId::ID_ZEMODULEBUILDLOGDESTROY: {
    const GITSKey key =
        static_cast<const zeModuleBuildLogDestroyCommand&>(command).m_hModuleBuildLog.Key;
    if (const TrackedObject* log = Find(key)) {
      // The restore creates a log with its module, so without one it has nothing to destroy.
      if (m_Objects.contains(log->Parent)) {
        m_Releases.emplace_back(log->Parent, Keep(command, data, size));
      }
      Remove(key);
    }
    return;
  }
  case CommandId::ID_ZEMODULEGETFUNCTIONPOINTER: {
    if (Repeated(command, data, size)) {
      return;
    }
    const RecordedPtr kept = Keep(command, data, size);
    SetState(static_cast<const zeModuleGetFunctionPointerCommand&>(command).m_hModule.Key,
             StateSlot::FunctionPointer, kept->Order, kept);
    return;
  }
  case CommandId::ID_ZEMODULEGETGLOBALPOINTER: {
    if (Repeated(command, data, size)) {
      return;
    }
    // The player learns from it where the global variable is in the replay.
    const RecordedPtr kept = Keep(command, data, size);
    SetState(static_cast<const zeModuleGetGlobalPointerCommand&>(command).m_hModule.Key,
             StateSlot::GlobalPointer, kept->Order, kept);
    return;
  }
  case CommandId::ID_ZEKERNELCREATE: {
    const auto& create = static_cast<const zeKernelCreateCommand&>(command);
    const TrackedObject* module = Find(create.m_hModule.Key);
    const GITSKey context = module != nullptr ? module->Context : 0;
    TrackedObject& kernel = Add(KeyOf(create.m_phKernel), ObjectType::Kernel,
                                HandleOf(create.m_phKernel), Keep(command, data, size));
    kernel.Context = context;
    kernel.Parent = create.m_hModule.Key;
    return;
  }
  case CommandId::ID_ZEKERNELDESTROY:
    Remove(static_cast<const zeKernelDestroyCommand&>(command).m_hKernel.Key);
    return;
  case CommandId::ID_ZEKERNELSETARGUMENTVALUE: {
    const auto& set = static_cast<const zeKernelSetArgumentValueCommand&>(command);
    ObjectState state{Keep(command, data, size)};
    if (set.m_pArgValue.Object != KernelArgumentObject::None) {
      state.Refers = set.m_pArgValue.Key;
    } else {
      state.Addresses = Words(set.m_pArgValue.Bytes.Data);
    }
    SetState(set.m_hKernel.Key, StateSlot::Argument, set.m_argIndex.Value, std::move(state));
    return;
  }
  case CommandId::ID_ZEKERNELSETGROUPSIZE:
    SetState(static_cast<const zeKernelSetGroupSizeCommand&>(command).m_hKernel.Key,
             StateSlot::GroupSize, 0, Keep(command, data, size));
    return;
  case CommandId::ID_ZEKERNELSETINDIRECTACCESS:
    SetState(static_cast<const zeKernelSetIndirectAccessCommand&>(command).m_hKernel.Key,
             StateSlot::IndirectAccess, 0, Keep(command, data, size));
    return;
  case CommandId::ID_ZEKERNELSETCACHECONFIG:
    SetState(static_cast<const zeKernelSetCacheConfigCommand&>(command).m_hKernel.Key,
             StateSlot::CacheConfig, 0, Keep(command, data, size));
    return;
  case CommandId::ID_ZEKERNELSETGLOBALOFFSETEXP:
    SetState(static_cast<const zeKernelSetGlobalOffsetExpCommand&>(command).m_hKernel.Key,
             StateSlot::GlobalOffset, 0, Keep(command, data, size));
    return;
  case CommandId::ID_ZEKERNELSCHEDULINGHINTEXP:
    SetState(static_cast<const zeKernelSchedulingHintExpCommand&>(command).m_hKernel.Key,
             StateSlot::SchedulingHint, 0, Keep(command, data, size));
    return;
  case CommandId::ID_ZECOMMANDQUEUESETPRIORITYEXT:
    SetState(static_cast<const zeCommandQueueSetPriorityExtCommand&>(command).m_hCommandQueue.Key,
             StateSlot::Priority, 0, Keep(command, data, size));
    return;
  case CommandId::ID_ZECOMMANDQUEUESETQOSEXT:
    SetState(static_cast<const zeCommandQueueSetQosExtCommand&>(command).m_hCommandQueue.Key,
             StateSlot::Qos, 0, Keep(command, data, size));
    return;
  case CommandId::ID_ZEEVENTPOOLCREATE: {
    const auto& create = static_cast<const zeEventPoolCreateCommand&>(command);
    TrackedObject& pool = Add(KeyOf(create.m_phEventPool), ObjectType::EventPool,
                              HandleOf(create.m_phEventPool), Keep(command, data, size));
    pool.Context = Context(create.m_hContext);
    if (!create.m_phDevices.Value.empty() && !create.m_phDevices.Key.empty()) {
      pool.Device = {create.m_phDevices.Key[0], create.m_phDevices.Value[0]};
    }
    return;
  }
  case CommandId::ID_ZEEVENTPOOLDESTROY:
    Remove(static_cast<const zeEventPoolDestroyCommand&>(command).m_hEventPool.Key);
    return;
  case CommandId::ID_ZEEVENTCREATE: {
    const auto& create = static_cast<const zeEventCreateCommand&>(command);
    const TrackedObject* pool = Find(create.m_hEventPool.Key);
    const GITSKey context = pool != nullptr ? pool->Context : 0;
    TrackedObject& event = Add(KeyOf(create.m_phEvent), ObjectType::Event,
                               HandleOf(create.m_phEvent), Keep(command, data, size));
    event.Context = context;
    event.Parent = create.m_hEventPool.Key;
    return;
  }
  case CommandId::ID_ZEEVENTDESTROY:
    Remove(static_cast<const zeEventDestroyCommand&>(command).m_hEvent.Key);
    return;
  case CommandId::ID_ZEMEMGETALLOCPROPERTIES: {
    const auto& get = static_cast<const zeMemGetAllocPropertiesCommand&>(command);
    if (ExportsMemory(get.m_pMemAllocProperties)) {
      const auto next = m_Allocations.upper_bound(get.m_ptr.Value);
      if (next != m_Allocations.begin() &&
          get.m_ptr.Value - std::prev(next)->first < std::prev(next)->second.Size) {
        std::prev(next)->second.Exported = true;
      }
    }
    return;
  }
  case CommandId::ID_ZEFENCECREATE: {
    const auto& create = static_cast<const zeFenceCreateCommand&>(command);
    const TrackedObject* queue = Find(create.m_hCommandQueue.Key);
    const GITSKey context = queue != nullptr ? queue->Context : 0;
    TrackedObject& fence = Add(KeyOf(create.m_phFence), ObjectType::Fence,
                               HandleOf(create.m_phFence), Keep(command, data, size));
    fence.Context = context;
    fence.Parent = create.m_hCommandQueue.Key;
    return;
  }
  case CommandId::ID_ZEFENCEDESTROY:
    Remove(static_cast<const zeFenceDestroyCommand&>(command).m_hFence.Key);
    return;
  case CommandId::ID_ZEIMAGECREATE: {
    const auto& create = static_cast<const zeImageCreateCommand&>(command);
    Add(KeyOf(create.m_phImage), ObjectType::Image, HandleOf(create.m_phImage),
        Keep(command, data, size))
        .Context = Context(create.m_hContext);
    return;
  }
  case CommandId::ID_ZEIMAGEVIEWCREATEEXT: {
    const auto& create = static_cast<const zeImageViewCreateExtCommand&>(command);
    Add(KeyOf(create.m_phImageView), ObjectType::Image, HandleOf(create.m_phImageView),
        Keep(command, data, size))
        .Context = Context(create.m_hContext);
    return;
  }
  case CommandId::ID_ZEIMAGEVIEWCREATEEXP: {
    const auto& create = static_cast<const zeImageViewCreateExpCommand&>(command);
    Add(KeyOf(create.m_phImageView), ObjectType::Image, HandleOf(create.m_phImageView),
        Keep(command, data, size))
        .Context = Context(create.m_hContext);
    return;
  }
  case CommandId::ID_ZEIMAGEDESTROY:
    Remove(static_cast<const zeImageDestroyCommand&>(command).m_hImage.Key);
    return;
  case CommandId::ID_ZESAMPLERCREATE: {
    const auto& create = static_cast<const zeSamplerCreateCommand&>(command);
    Add(KeyOf(create.m_phSampler), ObjectType::Sampler, HandleOf(create.m_phSampler),
        Keep(command, data, size))
        .Context = Context(create.m_hContext);
    return;
  }
  case CommandId::ID_ZESAMPLERDESTROY:
    Remove(static_cast<const zeSamplerDestroyCommand&>(command).m_hSampler.Key);
    return;
  case CommandId::ID_ZEMEMALLOCDEVICE: {
    const auto& alloc = static_cast<const zeMemAllocDeviceCommand&>(command);
    Allocated(alloc.m_pptr.Value,
              {alloc.m_size.Value, ZE_MEMORY_TYPE_DEVICE, Context(alloc.m_hContext),
               alloc.m_hContext.Value, alloc.m_hDevice.Key, alloc.m_hDevice.Value,
               Keep(command, data, size)});
    if (ImportsMemory(alloc.m_device_desc)) {
      MarkImported(alloc.m_pptr.Value);
    }
    return;
  }
  case CommandId::ID_ZEMEMALLOCHOST: {
    const auto& alloc = static_cast<const zeMemAllocHostCommand&>(command);
    Allocated(alloc.m_pptr.Value,
              {alloc.m_size.Value, ZE_MEMORY_TYPE_HOST, Context(alloc.m_hContext),
               alloc.m_hContext.Value, 0, nullptr, Keep(command, data, size)});
    if (ImportsMemory(alloc.m_host_desc)) {
      MarkImported(alloc.m_pptr.Value);
    }
    return;
  }
  case CommandId::ID_ZEMEMALLOCSHARED: {
    const auto& alloc = static_cast<const zeMemAllocSharedCommand&>(command);
    Allocated(alloc.m_pptr.Value,
              {alloc.m_size.Value, ZE_MEMORY_TYPE_SHARED, Context(alloc.m_hContext),
               alloc.m_hContext.Value, alloc.m_hDevice.Key, alloc.m_hDevice.Value,
               Keep(command, data, size)});
    if (ImportsMemory(alloc.m_device_desc) || ImportsMemory(alloc.m_host_desc)) {
      MarkImported(alloc.m_pptr.Value);
    }
    return;
  }
  case CommandId::ID_ZEMEMFREE:
    Freed(static_cast<const zeMemFreeCommand&>(command).m_ptr.Value);
    return;
  case CommandId::ID_ZEMEMFREEEXT:
    Freed(static_cast<const zeMemFreeExtCommand&>(command).m_ptr.Value);
    return;
  case CommandId::ID_ZECONTEXTMAKEMEMORYRESIDENT: {
    const auto& resident = static_cast<const zeContextMakeMemoryResidentCommand&>(command);
    if (TrackedAllocation* allocation = AllocationAt(resident.m_ptr.Value)) {
      allocation->Residency[{resident.m_hDevice.Key, resident.m_ptr.Value, resident.m_size.Value}] =
          Keep(command, data, size);
    } else {
      SetUnsupported("zeContextMakeMemoryResident for memory the application did not allocate");
    }
    return;
  }
  case CommandId::ID_ZECONTEXTEVICTMEMORY: {
    const auto& evict = static_cast<const zeContextEvictMemoryCommand&>(command);
    if (TrackedAllocation* allocation = AllocationAt(evict.m_ptr.Value)) {
      Evicted(*allocation, evict.m_hDevice.Key, evict.m_ptr.Value, evict.m_size.Value);
    }
    return;
  }
  default:
    break;
  }

  if (IsDiscovery(name)) {
    if (!Repeated(command, data, size)) {
      m_Discovery.push_back(Keep(command, data, size));
    }
  } else if (!IsStateless(name)) {
    SetUnsupported(command);
  }
}

std::optional<TrackedDevice> StateTracker::DriverDevice(GITSKey context) const {
  const auto driver = m_ContextDrivers.find(context);
  if (driver == m_ContextDrivers.end()) {
    return std::nullopt;
  }
  const auto device = m_DriverDevices.find(driver->second);
  return device != m_DriverDevices.end() ? std::optional(device->second) : std::nullopt;
}

RecordedPtr StateTracker::Keep(const Command& command, const char* data, uint64_t size) {
  auto kept = std::make_shared<RecordedCommand>();
  kept->Order = ++m_Order;
  kept->Id = command.GetId();
  kept->Data.assign(data, data + size);
  return kept;
}

bool StateTracker::Repeated(const Command& command, const char* data, uint64_t size) {
  // The bytes start with the key and the thread of the call, which differ between calls.
  constexpr uint64_t HEADER = sizeof(command.m_Key) + sizeof(command.m_ThreadId);
  const uint64_t skipped = size > HEADER ? HEADER : 0;
  return !m_Seen.emplace(command.GetId(), std::string(data + skipped, data + size)).second;
}

TrackedObject& StateTracker::Add(GITSKey key, ObjectType type, void* handle, RecordedPtr creation) {
  TrackedObject& object = m_Objects[key];
  object = {};
  object.Type = type;
  object.Handle = handle;
  object.Creation = std::move(creation);
  return object;
}

TrackedObject* StateTracker::Find(GITSKey key) {
  const auto found = m_Objects.find(key);
  return found != m_Objects.end() ? &found->second : nullptr;
}

void StateTracker::AddContext(GITSKey key, void* handle, RecordedPtr creation) {
  Add(key, ObjectType::Context, handle, std::move(creation)).Context = key;
  m_Contexts[key] = static_cast<ze_context_handle_t>(handle);
}

void StateTracker::MarkMutable(GITSKey list) {
  if (TrackedObject* object = Find(list)) {
    object->Mutable = true;
  }
}

void StateTracker::Remove(GITSKey key) {
  const auto found = m_Objects.find(key);
  if (found == m_Objects.end()) {
    return;
  }
  const ObjectType type = found->second.Type;
  m_Objects.erase(found);
  if (type == ObjectType::Context) {
    m_Contexts.erase(key);
    std::erase_if(m_Objects, [key](const auto& entry) { return entry.second.Context == key; });
    for (const auto& [address, allocation] : m_Allocations) {
      if (allocation.Context == key) {
        MarkFreed(address, allocation.Size);
      }
    }
    std::erase_if(m_Allocations, [key](const auto& entry) { return entry.second.Context == key; });
  }
  // Of a module that is gone, on its own or with its context, nothing is left to release.
  if (type == ObjectType::Module || type == ObjectType::Context) {
    std::erase_if(m_Releases,
                  [&](const auto& release) { return !m_Objects.contains(release.first); });
  }
}

void StateTracker::SetState(GITSKey key, StateSlot slot, uint64_t index, ObjectState state) {
  if (TrackedObject* object = Find(key)) {
    object->State[{slot, index}] = std::move(state);
  }
}

void StateTracker::SetState(GITSKey key, StateSlot slot, uint64_t index, RecordedPtr command) {
  SetState(key, slot, index, ObjectState{std::move(command)});
}

void StateTracker::Allocated(uint64_t address, const TrackedAllocation& allocation) {
  if (address != 0) {
    m_Allocations[address] = allocation;
  }
}

void StateTracker::MarkImported(uint64_t address) {
  if (const auto found = m_Allocations.find(address); found != m_Allocations.end()) {
    found->second.Imported = true;
  }
}

GITSKey StateTracker::Context(const HandleArgument<ze_context_handle_t>& context) {
  m_Contexts[context.Key] = context.Value;
  return context.Key;
}

void StateTracker::Appended(GITSKey list,
                            const Command& command,
                            const char* data,
                            uint64_t size,
                            const std::vector<GITSKey>& kernels,
                            ListCommand appended) {
  TrackedObject* object = Find(list);
  if (object == nullptr || object->Immediate) {
    return;
  }
  appended.Command = Keep(command, data, size);
  for (const GITSKey key : kernels) {
    const TrackedObject* kernel = Find(key);
    if (kernel == nullptr) {
      continue;
    }
    for (const auto& [slot, state] : kernel->State) {
      // An argument that names an image or a sampler the application destroyed is not set.
      if (state.Refers != 0 && !m_Objects.contains(state.Refers)) {
        continue;
      }
      appended.KernelState.push_back(state.Command);
      appended.Addresses.insert(appended.Addresses.end(), state.Addresses.begin(),
                                state.Addresses.end());
      if (state.Refers != 0) {
        appended.Uses.push_back(state.Refers);
      }
    }
  }
  std::ranges::sort(appended.KernelState, {}, &RecordedCommand::Order);
  object->Contents.push_back(std::move(appended));
  if (std::string_view(command.GetName()).starts_with("zeCommandListAppendLaunch")) {
    ++m_RegularLaunches;
    m_LastRegularLaunchList = list;
  }
}

void StateTracker::Freed(uint64_t address) {
  if (const auto found = m_Allocations.find(address); found != m_Allocations.end()) {
    MarkFreed(address, found->second.Size);
    m_Allocations.erase(found);
  }
}

void StateTracker::TrackAdvice(const Command& command) {
  if (command.GetResult() != ZE_RESULT_SUCCESS) {
    return;
  }
  switch (command.GetId()) {
  case CommandId::ID_ZECOMMANDLISTAPPENDMEMADVISE: {
    const auto& advise = static_cast<const zeCommandListAppendMemAdviseCommand&>(command);
    // A regular list gives it when it is executed.
    const TrackedObject* list = Find(advise.m_hCommandList.Key);
    if (list != nullptr && list->Immediate) {
      Advised(AdviceOf(advise), *list);
    }
    return;
  }
  case CommandId::ID_ZECOMMANDQUEUEEXECUTECOMMANDLISTS:
    Executed(
        static_cast<const zeCommandQueueExecuteCommandListsCommand&>(command).m_phCommandLists.Key);
    return;
  case CommandId::ID_ZECOMMANDLISTIMMEDIATEAPPENDCOMMANDLISTSEXP:
    Executed(static_cast<const zeCommandListImmediateAppendCommandListsExpCommand&>(command)
                 .m_phCommandLists.Key);
    return;
  case CommandId::ID_ZECOMMANDLISTIMMEDIATEAPPENDCOMMANDLISTSWITHPARAMETERS:
    Executed(
        static_cast<const zeCommandListImmediateAppendCommandListsWithParametersCommand&>(command)
            .m_phCommandLists.Key);
    return;
  default:
    return;
  }
}

void StateTracker::Advised(const MemoryAdvice& advice, const TrackedObject& list) {
  if (const TrackedAllocation* memory = AllocationAt(advice.Address)) {
    m_Advice[{advice.Address, advice.Size, advice.Device.Key, advice.Advice}] = {
        advice, memory->Context, memory->ContextHandle, list.Device, ++m_Order};
    return;
  }
  // Advice for freed memory, as a regular list may still give, is for no memory.
  const auto freed = m_Freed.upper_bound(advice.Address);
  if (freed == m_Freed.begin() ||
      advice.Address - std::prev(freed)->first >= std::prev(freed)->second) {
    SetUnsupported("zeCommandListAppendMemAdvise for memory the application did not allocate");
  }
}

void StateTracker::Executed(const std::vector<GITSKey>& lists) {
  for (const GITSKey key : lists) {
    const TrackedObject* list = Find(key);
    if (list == nullptr) {
      continue;
    }
    for (const ListCommand& command : list->Contents) {
      if (command.Advice) {
        Advised(*command.Advice, *list);
      }
    }
  }
}

std::vector<AppliedAdvice> StateTracker::Advice() const {
  std::vector<AppliedAdvice> advice;
  advice.reserve(m_Advice.size());
  for (const auto& [key, applied] : m_Advice) {
    advice.push_back(applied);
  }
  std::ranges::sort(advice, {}, &AppliedAdvice::Order);
  return advice;
}

void StateTracker::MarkFreed(uint64_t address, size_t size) {
  if (size == 0) {
    return;
  }
  for (auto advice = m_Advice.lower_bound({address, 0, 0, ze_memory_advice_t{}});
       advice != m_Advice.end() && std::get<0>(advice->first) - address < size;) {
    advice = m_Advice.erase(advice);
  }
  uint64_t begin = address;
  uint64_t end = address + size;
  auto it = m_Freed.upper_bound(begin);
  if (it != m_Freed.begin() && std::prev(it)->first + std::prev(it)->second > begin) {
    --it;
  }
  while (it != m_Freed.end() && it->first < end) {
    begin = std::min(begin, it->first);
    end = std::max<uint64_t>(end, it->first + it->second);
    it = m_Freed.erase(it);
  }
  m_Freed[begin] = end - begin;
}

bool StateTracker::CanAppendAgain(const ListCommand& command) const {
  if (std::ranges::any_of(command.Uses, [&](GITSKey key) { return !m_Objects.contains(key); })) {
    return false;
  }
  // A destroyed context is forgotten.
  if (command.SourceContext != 0 && !m_Contexts.contains(command.SourceContext)) {
    return false;
  }
  // Whether the address is within one of the ranges, which `size` gives the sizes of.
  const auto within = [](const auto& ranges, uint64_t address, const auto& size) {
    const auto next = ranges.upper_bound(address);
    return next != ranges.begin() &&
           address - std::prev(next)->first < size(std::prev(next)->second);
  };
  // Whether the bytes run past the allocation they start in, or into one they start before,
  // as where smaller or other memory was allocated since.
  const auto overruns = [&](const std::pair<uint64_t, uint64_t>& range) {
    const auto [address, bytes] = range;
    const auto next = m_Allocations.upper_bound(address);
    if (next != m_Allocations.begin()) {
      const auto& [start, allocation] = *std::prev(next);
      if (address - start < allocation.Size) {
        return bytes > allocation.Size - (address - start);
      }
    }
    return next != m_Allocations.end() && next->first - address < bytes;
  };
  if (std::ranges::any_of(command.Ranges, overruns)) {
    return false;
  }
  // Whether the address is of memory that was freed and not allocated again.
  return std::ranges::none_of(command.Addresses, [&](uint64_t address) {
    return within(m_Freed, address, [](size_t size) { return size; }) &&
           !within(m_Allocations, address,
                   [](const TrackedAllocation& allocation) { return allocation.Size; });
  });
}

TrackedAllocation* StateTracker::AllocationAt(uint64_t address) {
  auto found = m_Allocations.upper_bound(address);
  if (found == m_Allocations.begin()) {
    return nullptr;
  }
  --found;
  return address - found->first < found->second.Size ? &found->second : nullptr;
}

void StateTracker::Evicted(TrackedAllocation& allocation,
                           GITSKey device,
                           uint64_t address,
                           uint64_t size) {
  std::erase_if(allocation.Residency, [&](const auto& entry) {
    const auto& [entryDevice, begin, length] = entry.first;
    if (entryDevice != device) {
      return false;
    }
    if (begin >= address && begin + length <= address + size) {
      return true;
    }
    // What stays resident of memory evicted in part is not known.
    if (begin < address + size && address < begin + length) {
      SetUnsupported("zeContextEvictMemory for a part of memory made resident");
    }
    return false;
  });
}

void StateTracker::SetUnsupported(const Command& command) {
  SetUnsupported(command.GetName());
}

void StateTracker::SetUnsupported(std::string_view what) {
  if (m_Unsupported.empty()) {
    m_Unsupported = what;
  }
}

} // namespace gits::levelzero

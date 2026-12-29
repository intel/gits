// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "stateRestorer.h"

#include "commandSerializersAuto.h"
#include "commandsCustom.h"
#include "log.h"
#include "subcaptureSession.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace gits::levelzero {

namespace {

// The bytes of one memory update or copy of the restore.
constexpr size_t CHUNK_SIZE = size_t{16} << 20;
// The addresses of the stream the restore gives its staging memory: a range no driver returns,
// for each context one.
constexpr uint64_t STAGING_ADDRESS = 0xFFFF'8000'0000'0000;
constexpr uint64_t STAGING_STRIDE = uint64_t{1} << 32;
// The timeout of the waits the restore runs and writes.
constexpr uint64_t NO_TIMEOUT = std::numeric_limits<uint64_t>::max();

void Check(ze_result_t result, const char* call) {
  if (result != ZE_RESULT_SUCCESS) {
    throw std::runtime_error("Subcapture: " + std::string(call) + " failed with the result " +
                             std::to_string(result) + ".");
  }
}

ze_command_queue_desc_t ListDesc() {
  ze_command_queue_desc_t desc{ZE_STRUCTURE_TYPE_COMMAND_QUEUE_DESC};
  desc.mode = ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS;
  desc.flags = ZE_COMMAND_QUEUE_FLAG_IN_ORDER;
  return desc;
}

// The commands the restore writes of its own, at keys of the state restore.
class Writer {
public:
  Writer(uint32_t threadId, const RestoreOutput& output) : m_ThreadId(threadId), m_Output(output) {}

  uint32_t ThreadId() const {
    return m_ThreadId;
  }

  void Record(const RecordedCommand& command) const {
    m_Output(RecordedSerializer(command.Id, command.Data.data(), command.Data.size()));
  }

  template <typename SerializerT, typename CommandT>
  void Write(CommandT& command) const {
    command.m_Key = stream::SubcaptureSession::Get().CreateStateRestoreKey();
    command.m_Return.Value = ZE_RESULT_SUCCESS;
    m_Output(SerializerT(command));
  }

  // The player runs a call that may block in a thread of its own, up to where the stream says
  // it returned.
  void Returned(uint64_t call) const {
    BlockingCallReturnedCommand command(m_ThreadId, call);
    command.m_Key = stream::SubcaptureSession::Get().CreateStateRestoreKey();
    m_Output(BlockingCallReturnedCommandSerializer(command));
  }

  void Update(uint64_t address, uint64_t offset, std::vector<uint8_t>&& data) const {
    MemoryUpdateCommand command(m_ThreadId);
    command.m_Key = stream::SubcaptureSession::Get().CreateStateRestoreKey();
    command.m_Address = address;
    command.m_Regions = {{offset, data.size()}};
    command.m_Data = std::move(data);
    m_Output(MemoryUpdateCommandSerializer(command));
  }

private:
  uint32_t m_ThreadId;
  const RestoreOutput& m_Output;
};

// Immediate command lists of the restore, in the replay and in the stream, and the staging
// memory the contents of device memory go through.
class RestoreLists {
public:
  struct List {
    ze_command_list_handle_t Replay{};
    GITSKey Key{};
  };

  struct Staging {
    ze_context_handle_t Context{};
    void* Replay{};
    uint64_t Recorded{};
  };

  RestoreLists(const RestoreDriver& driver, const Writer& writer)
      : m_Driver(driver), m_Writer(writer) {}

  RestoreLists(const RestoreLists&) = delete;
  RestoreLists& operator=(const RestoreLists&) = delete;

  ~RestoreLists() {
    // The replay releases what it made, also when the restore failed.
    for (auto& [key, list] : m_Lists) {
      m_Driver.zeCommandListDestroy(list.Replay);
    }
    for (auto& [key, staging] : m_Staging) {
      m_Driver.zeMemFree(staging.Context, staging.Replay);
    }
    for (auto& [queue, list] : m_QueueLists) {
      m_Driver.zeCommandListDestroy(list.Replay);
    }
  }

  // An empty closed list a queue can execute, to signal a fence of it.
  const List& GetClosed(GITSKey queue,
                        const TrackedObject& object,
                        ze_context_handle_t contextHandle) {
    const auto found = m_QueueLists.find(queue);
    if (found != m_QueueLists.end()) {
      return found->second;
    }
    ze_command_list_desc_t desc{ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC};
    desc.commandQueueGroupOrdinal = object.Ordinal;
    List list;
    Check(m_Driver.zeCommandListCreate(contextHandle, object.Device.Handle, &desc, &list.Replay),
          "zeCommandListCreate");
    list.Key = stream::SubcaptureSession::Get().CreateStateRestoreObjectKey();
    const List& added = m_QueueLists.emplace(queue, list).first->second;

    ze_command_list_handle_t handle = list.Replay;
    zeCommandListCreateCommand create(m_Writer.ThreadId(), contextHandle, object.Device.Handle,
                                      &desc, &handle);
    create.CaptureWritten(&handle);
    create.m_hContext.Key = object.Context;
    create.m_hDevice.Key = object.Device.Key;
    create.m_phCommandList.Key = {list.Key};
    m_Writer.Write<zeCommandListCreateCommandSerializer>(create);

    zeCommandListCloseCommand close(m_Writer.ThreadId(), list.Replay);
    close.m_hCommandList.Key = list.Key;
    m_Writer.Write<zeCommandListCloseCommandSerializer>(close);
    return added;
  }

  const List& Get(GITSKey context,
                  ze_context_handle_t contextHandle,
                  GITSKey device,
                  ze_device_handle_t deviceHandle) {
    const auto found = m_Lists.find({context, device});
    if (found != m_Lists.end()) {
      return found->second;
    }
    const ze_command_queue_desc_t desc = ListDesc();
    List list;
    Check(m_Driver.zeCommandListCreateImmediate(contextHandle, deviceHandle, &desc, &list.Replay),
          "zeCommandListCreateImmediate");
    list.Key = stream::SubcaptureSession::Get().CreateStateRestoreObjectKey();

    ze_command_list_handle_t handle = list.Replay;
    zeCommandListCreateImmediateCommand command(m_Writer.ThreadId(), contextHandle, deviceHandle,
                                                &desc, &handle);
    command.CaptureWritten(&handle);
    command.m_hContext.Key = context;
    command.m_hDevice.Key = device;
    command.m_phCommandList.Key = {list.Key};
    m_Writer.Write<zeCommandListCreateImmediateCommandSerializer>(command);
    return m_Lists.emplace(std::make_pair(context, device), list).first->second;
  }

  const Staging& GetStaging(GITSKey context, ze_context_handle_t contextHandle) {
    const auto found = m_Staging.find(context);
    if (found != m_Staging.end()) {
      return found->second;
    }
    const ze_host_mem_alloc_desc_t desc{ZE_STRUCTURE_TYPE_HOST_MEM_ALLOC_DESC};
    Staging staging;
    staging.Context = contextHandle;
    Check(m_Driver.zeMemAllocHost(contextHandle, &desc, CHUNK_SIZE, 0, &staging.Replay),
          "zeMemAllocHost");
    staging.Recorded = STAGING_ADDRESS + STAGING_STRIDE * m_Staging.size();

    void* recorded = reinterpret_cast<void*>(staging.Recorded);
    zeMemAllocHostCommand command(m_Writer.ThreadId(), contextHandle, &desc, CHUNK_SIZE, 0,
                                  &recorded);
    command.CaptureWritten(&recorded);
    command.m_hContext.Key = context;
    m_Writer.Write<zeMemAllocHostCommandSerializer>(command);
    return m_Staging.emplace(context, staging).first->second;
  }

  // Writes the wait for the work of a list of the restore.
  void Synchronize(const List& list) const {
    zeCommandListHostSynchronizeCommand command(m_Writer.ThreadId(), list.Replay, NO_TIMEOUT);
    command.m_hCommandList.Key = list.Key;
    m_Writer.Write<zeCommandListHostSynchronizeCommandSerializer>(command);
  }

  // Writes the destroys of the lists and the frees of the staging memory.
  void WriteReleases() {
    const auto destroy = [&](const List& list) {
      zeCommandListDestroyCommand command(m_Writer.ThreadId(), list.Replay);
      command.m_hCommandList.Key = list.Key;
      m_Writer.Write<zeCommandListDestroyCommandSerializer>(command);
    };
    for (const auto& [key, list] : m_Lists) {
      destroy(list);
    }
    for (const auto& [queue, list] : m_QueueLists) {
      destroy(list);
    }
    for (const auto& [context, staging] : m_Staging) {
      zeMemFreeCommand command(m_Writer.ThreadId(), staging.Context,
                               reinterpret_cast<void*>(staging.Recorded));
      command.m_hContext.Key = context;
      m_Writer.Write<zeMemFreeCommandSerializer>(command);
    }
  }

private:
  const RestoreDriver& m_Driver;
  const Writer& m_Writer;
  std::map<std::pair<GITSKey, GITSKey>, List> m_Lists;
  std::map<GITSKey, List> m_QueueLists;
  std::map<GITSKey, Staging> m_Staging;
};

void WriteObjects(const StateTracker& tracker, const Writer& writer) {
  // What creates the objects, then what sets their state, which may name any of them. Both in
  // the order of the stream. A command may create several objects, and is written once.
  std::map<uint64_t, const RecordedCommand*> creations;
  std::map<uint64_t, const RecordedCommand*> states;
  const auto add = [](auto& commands, const RecordedPtr& command) {
    if (command != nullptr) {
      commands.emplace(command->Order, command.get());
    }
  };
  for (const RecordedPtr& command : tracker.Discovery()) {
    add(creations, command);
  }
  for (const auto& [key, object] : tracker.Objects()) {
    // A build log is created with its module; that of a destroyed module is not restored.
    if (object.Type != ObjectType::BuildLog) {
      add(creations, object.Creation);
    }
    // The state of a kernel is set with what the lists hold, and a list is closed after it.
    for (const auto& [slot, state] : object.State) {
      if (object.Type != ObjectType::Kernel && slot.first != StateSlot::Closed) {
        add(states, state.Command);
      }
    }
  }
  for (const auto& [address, allocation] : tracker.Allocations()) {
    add(creations, allocation.Creation);
    for (const auto& [range, command] : allocation.Residency) {
      add(states, command);
    }
  }
  for (const auto& [module, release] : tracker.Releases()) {
    add(states, release);
  }
  for (const auto& [order, command] : creations) {
    writer.Record(*command);
  }
  for (const auto& [order, command] : states) {
    writer.Record(*command);
  }
}

// Gives the memory the advice it was given, on a list of its context and of the device whose
// list gave the advice.
void WriteAdvice(const StateTracker& tracker, const Writer& writer, RestoreLists& lists) {
  std::set<const RestoreLists::List*> used;
  for (const AppliedAdvice& applied : tracker.Advice()) {
    const RestoreLists::List& list = lists.Get(applied.Context, applied.ContextHandle,
                                               applied.ListDevice.Key, applied.ListDevice.Handle);
    const MemoryAdvice& advice = applied.Advice;
    zeCommandListAppendMemAdviseCommand command(
        writer.ThreadId(), list.Replay, advice.Device.Handle,
        reinterpret_cast<const void*>(advice.Address), advice.Size, advice.Advice);
    command.m_hCommandList.Key = list.Key;
    command.m_hDevice.Key = advice.Device.Key;
    writer.Write<zeCommandListAppendMemAdviseCommandSerializer>(command);
    used.insert(&list);
  }
  for (const RestoreLists::List* list : used) {
    lists.Synchronize(*list);
  }
}

// Appends to the regular lists what they hold, in the order of the stream, each append after
// the state its kernels had then. Then sets the state the kernels have now and closes the lists.
// Returns the lists left empty.
std::set<GITSKey> WriteListContents(const StateTracker& tracker, const Writer& writer) {
  std::set<GITSKey> empty;
  std::map<uint64_t, const ListCommand*> appends;
  for (const auto& [key, object] : tracker.Objects()) {
    if (!std::ranges::all_of(object.Contents, [&](const ListCommand& command) {
          return tracker.CanAppendAgain(command);
        })) {
      empty.insert(key);
      continue;
    }
    for (const ListCommand& command : object.Contents) {
      appends.emplace(command.Command->Order, &command);
    }
  }

  std::set<uint64_t> written;
  const auto setState = [&](const RecordedCommand& command) {
    if (written.insert(command.Order).second) {
      writer.Record(command);
    }
  };
  for (const auto& [order, append] : appends) {
    for (const RecordedPtr& state : append->KernelState) {
      setState(*state);
    }
    writer.Record(*append->Command);
  }

  std::map<uint64_t, const RecordedCommand*> states;
  for (const auto& [key, object] : tracker.Objects()) {
    for (const auto& [slot, state] : object.State) {
      // An argument that names an image or a sampler the application destroyed is not set.
      if ((object.Type == ObjectType::Kernel &&
           (state.Refers == 0 || tracker.Objects().contains(state.Refers))) ||
          slot.first == StateSlot::Closed) {
        states.emplace(state.Command->Order, state.Command.get());
      }
    }
  }
  for (const auto& [order, command] : states) {
    setState(*command);
  }
  return empty;
}

// Signals the fences that are signaled, with an empty list their queue executes.
void WriteSignaledFences(const StateTracker& tracker,
                         const RestoreDriver& driver,
                         const Writer& writer,
                         RestoreLists& lists) {
  for (const auto& [key, object] : tracker.Objects()) {
    if (object.Type != ObjectType::Fence) {
      continue;
    }
    const auto fence = static_cast<ze_fence_handle_t>(object.Handle);
    // Its creation may signal it, which the application may have reset since.
    zeFenceResetCommand reset(writer.ThreadId(), fence);
    reset.m_hFence.Key = key;
    writer.Write<zeFenceResetCommandSerializer>(reset);
    const ze_result_t status = driver.zeFenceQueryStatus(fence);
    if (status == ZE_RESULT_NOT_READY) {
      continue;
    }
    Check(status, "zeFenceQueryStatus");
    const auto queue = tracker.Objects().find(object.Parent);
    const auto context = tracker.Contexts().find(object.Context);
    if (queue == tracker.Objects().end() || context == tracker.Contexts().end()) {
      throw std::runtime_error("Subcapture: the queue or context of a signaled fence is not "
                               "known.");
    }
    const auto handle = static_cast<ze_command_queue_handle_t>(queue->second.Handle);
    const RestoreLists::List& list = lists.GetClosed(object.Parent, queue->second, context->second);

    ze_command_list_handle_t executed = list.Replay;
    zeCommandQueueExecuteCommandListsCommand execute(writer.ThreadId(), handle, 1, &executed,
                                                     fence);
    execute.m_hCommandQueue.Key = object.Parent;
    execute.m_phCommandLists.Key = {list.Key};
    execute.m_hFence.Key = key;
    writer.Write<zeCommandQueueExecuteCommandListsCommandSerializer>(execute);
    writer.Returned(execute.m_Key);

    zeCommandQueueSynchronizeCommand synchronize(writer.ThreadId(), handle, NO_TIMEOUT);
    synchronize.m_hCommandQueue.Key = object.Parent;
    writer.Write<zeCommandQueueSynchronizeCommandSerializer>(synchronize);
    writer.Returned(synchronize.m_Key);
  }
}

// The bytes at `replay`, in updates of the memory at `address` of the stream.
void WriteHostContents(const ReplayMemory& memory,
                       const Writer& writer,
                       uint64_t address,
                       const uint8_t* replay,
                       size_t size,
                       size_t& ambiguous) {
  for (size_t offset = 0, bytes = 0; offset < size; offset += bytes) {
    // A slice ends where a word does, so that none holds a part of an address.
    const size_t cut = reinterpret_cast<uintptr_t>(replay + offset) % sizeof(uint64_t);
    bytes = std::min(CHUNK_SIZE - cut, size - offset);
    std::vector<uint8_t> data(replay + offset, replay + offset + bytes);
    memory.RecordedAddresses(data.data(), bytes, reinterpret_cast<uintptr_t>(replay + offset),
                             &ambiguous);
    writer.Update(address, offset, std::move(data));
  }
}

void WriteDeviceContents(const RestoreDriver& driver,
                         const ReplayMemory& memory,
                         const Writer& writer,
                         RestoreLists& lists,
                         uint64_t address,
                         const uint8_t* replay,
                         const TrackedAllocation& allocation,
                         size_t& ambiguous) {
  const RestoreLists::List& list = lists.Get(allocation.Context, allocation.ContextHandle,
                                             allocation.Device, allocation.DeviceHandle);
  const RestoreLists::Staging& staging =
      lists.GetStaging(allocation.Context, allocation.ContextHandle);
  for (size_t offset = 0; offset < allocation.Size; offset += CHUNK_SIZE) {
    const size_t bytes = std::min(CHUNK_SIZE, allocation.Size - offset);
    Check(driver.zeCommandListAppendMemoryCopy(list.Replay, staging.Replay, replay + offset, bytes,
                                               nullptr, 0, nullptr),
          "zeCommandListAppendMemoryCopy");
    Check(driver.zeCommandListHostSynchronize(list.Replay, NO_TIMEOUT),
          "zeCommandListHostSynchronize");
    const auto* read = static_cast<const uint8_t*>(staging.Replay);
    std::vector<uint8_t> data(read, read + bytes);
    memory.RecordedAddresses(data.data(), bytes, reinterpret_cast<uintptr_t>(replay + offset),
                             &ambiguous);
    writer.Update(staging.Recorded, 0, std::move(data));

    zeCommandListAppendMemoryCopyCommand copy(
        writer.ThreadId(), list.Replay, reinterpret_cast<void*>(address + offset),
        reinterpret_cast<const void*>(staging.Recorded), bytes, nullptr, 0, nullptr);
    copy.m_hCommandList.Key = list.Key;
    writer.Write<zeCommandListAppendMemoryCopyCommandSerializer>(copy);
    lists.Synchronize(list);
  }
}

void WriteContents(const StateTracker& tracker,
                   const RestoreDriver& driver,
                   const ReplayMemory& memory,
                   const Writer& writer,
                   RestoreLists& lists) {
  size_t ambiguous = 0;
  uint64_t bytes = 0;
  for (const auto& [address, allocation] : tracker.Allocations()) {
    const auto* replay = static_cast<const uint8_t*>(memory.Find(address));
    if (replay == nullptr) {
      throw std::runtime_error("Subcapture: the player does not hold an allocation of the "
                               "stream.");
    }
    bytes += allocation.Size;
    if (allocation.Type == ZE_MEMORY_TYPE_DEVICE) {
      WriteDeviceContents(driver, memory, writer, lists, address, replay, allocation, ambiguous);
    } else {
      WriteHostContents(memory, writer, address, replay, allocation.Size, ambiguous);
    }
  }
  for (const auto& [address, replay, size] : memory.PlainMemory()) {
    bytes += size;
    WriteHostContents(memory, writer, address, static_cast<const uint8_t*>(replay), size,
                      ambiguous);
  }
  LOG_INFO << "Subcapture: restored " << bytes << " bytes of memory";
  if (ambiguous != 0) {
    LOG_WARNING << "Subcapture: " << ambiguous
                << " pointers in the memory are both the end of one allocation and the start of "
                   "another; they are restored as the start of the latter.";
  }
}

// A device of the pool of an event. For a pool that names none, one its context is used with, or
// else one of the driver of the context, as the first device of the stream may be of another.
std::optional<TrackedDevice> SignalDevice(const StateTracker& tracker, const TrackedObject& event) {
  const auto pool = tracker.Objects().find(event.Parent);
  if (pool != tracker.Objects().end() && pool->second.Device.Handle != nullptr) {
    return pool->second.Device;
  }
  for (const auto& [key, object] : tracker.Objects()) {
    if (object.Context == event.Context && object.Device.Handle != nullptr) {
      return object.Device;
    }
  }
  for (const auto& [address, allocation] : tracker.Allocations()) {
    if (allocation.Context == event.Context && allocation.DeviceHandle != nullptr) {
      return TrackedDevice{allocation.Device, allocation.DeviceHandle};
    }
  }
  const std::optional<TrackedDevice> device = tracker.DriverDevice(event.Context);
  return device ? device : tracker.Device();
}

void WriteSignaledEvents(const StateTracker& tracker,
                         const RestoreDriver& driver,
                         const Writer& writer,
                         RestoreLists& lists) {
  std::set<const RestoreLists::List*> used;
  for (const auto& [key, object] : tracker.Objects()) {
    if (object.Type != ObjectType::Event) {
      continue;
    }
    const auto event = static_cast<ze_event_handle_t>(object.Handle);
    const ze_result_t status = driver.zeEventQueryStatus(event);
    if (status == ZE_RESULT_NOT_READY) {
      continue;
    }
    Check(status, "zeEventQueryStatus");
    const auto context = tracker.Contexts().find(object.Context);
    const std::optional<TrackedDevice> device = SignalDevice(tracker, object);
    if (context == tracker.Contexts().end() || !device) {
      throw std::runtime_error("Subcapture: the context or device of a signaled event is not "
                               "known.");
    }
    const RestoreLists::List& list =
        lists.Get(object.Context, context->second, device->Key, device->Handle);
    zeCommandListAppendSignalEventCommand signal(writer.ThreadId(), list.Replay, event);
    signal.m_hCommandList.Key = list.Key;
    signal.m_hEvent.Key = key;
    writer.Write<zeCommandListAppendSignalEventCommandSerializer>(signal);
    used.insert(&list);
  }
  for (const RestoreLists::List* list : used) {
    lists.Synchronize(*list);
  }
}

} // namespace

RecordedSerializer::RecordedSerializer(CommandId id, const char* data, uint64_t size) : m_Id(id) {
  m_DataSize = size;
  m_Data.reset(new char[static_cast<size_t>(size)]);
  std::memcpy(m_Data.get(), data, static_cast<size_t>(size));
}

bool HasWritableGlobals(const uint8_t* binary, size_t size) {
  // The sections of a native binary, a 64-bit ELF file.
  constexpr size_t HEADER_SIZE = 64;
  constexpr size_t SECTION_SIZE = 64;
  constexpr uint8_t ELF_64_MAGIC[] = {0x7F, 'E', 'L', 'F', 2};
  const auto fail = []() -> bool {
    throw std::runtime_error("Subcapture: cannot tell whether a module has global variables, as "
                             "its native binary is not an ELF file of 64 bits.");
  };
  const auto read = [&](uint64_t offset, auto& value) {
    if (offset > size || sizeof(value) > size - offset) {
      fail();
    }
    std::memcpy(&value, binary + offset, sizeof(value));
  };
  if (size < HEADER_SIZE || std::memcmp(binary, ELF_64_MAGIC, sizeof(ELF_64_MAGIC)) != 0) {
    return fail();
  }
  uint64_t sections = 0;
  uint16_t entry = 0;
  uint16_t count = 0;
  uint16_t names = 0;
  read(0x28, sections);
  read(0x3A, entry);
  read(0x3C, count);
  read(0x3E, names);
  if (entry < SECTION_SIZE || names >= count) {
    return fail();
  }
  uint64_t strings = 0;
  uint64_t stringsSize = 0;
  read(sections + uint64_t{names} * entry + 0x18, strings);
  read(sections + uint64_t{names} * entry + 0x20, stringsSize);
  if (strings > size || stringsSize > size - strings) {
    return fail();
  }
  const std::string_view table(reinterpret_cast<const char*>(binary) + strings,
                               static_cast<size_t>(stringsSize));
  for (uint16_t i = 0; i < count; ++i) {
    uint32_t name = 0;
    uint64_t sectionSize = 0;
    read(sections + uint64_t{i} * entry, name);
    read(sections + uint64_t{i} * entry + 0x20, sectionSize);
    if (sectionSize == 0 || name >= table.size()) {
      continue;
    }
    const std::string_view text = table.substr(name, table.find('\0', name) - name);
    // The section, or one of its parts; .data.global_const holds constants.
    const auto is = [text](std::string_view section) {
      return text.starts_with(section) &&
             (text.size() == section.size() || text[section.size()] == '.');
    };
    if (is(".data.global") || is(".bss.global")) {
      return true;
    }
  }
  return false;
}

void CheckRestorable(const StateTracker& tracker, const RestoreDriver& driver) {
  const auto fail = [](const std::string& what) {
    throw std::runtime_error("Subcapture: the range starts after " + what +
                             ", which the Level Zero subcapture cannot restore yet. A range "
                             "that starts at launch 1 needs no restore.");
  };
  if (!tracker.Unsupported().empty()) {
    fail("a call of " + tracker.Unsupported());
  }
  for (const auto& [address, allocation] : tracker.Allocations()) {
    if (allocation.Imported) {
      fail("an allocation of memory imported from a handle that is not freed");
    }
    if (allocation.Exported) {
      fail("an export of a Windows handle of memory that is not freed");
    }
  }
  for (const auto& [key, object] : tracker.Objects()) {
    if (object.Type == ObjectType::Image) {
      fail("the creation of an image that is not destroyed");
    }
    // The restore creates a build log with its module.
    if (object.Type == ObjectType::BuildLog && !tracker.Objects().contains(object.Parent)) {
      fail("the build log of a module that was destroyed or failed to build is not "
           "destroyed");
    }
    // The restore appends what a list holds anew, without the ids of its mutable commands. An
    // id is given before its command is appended.
    if (object.Mutable) {
      fail("a regular command list gave the id of a mutable command and was not reset");
    }
    if (object.Type == ObjectType::Module) {
      const auto module = static_cast<ze_module_handle_t>(object.Handle);
      size_t size = 0;
      Check(driver.zeModuleGetNativeBinary(module, &size, nullptr), "zeModuleGetNativeBinary");
      std::vector<uint8_t> binary(size);
      Check(driver.zeModuleGetNativeBinary(module, &size, binary.data()),
            "zeModuleGetNativeBinary");
      if (HasWritableGlobals(binary.data(), size)) {
        fail("the creation of a module with global variables that kernels can write");
      }
    }
  }
}

void SynchronizeReplay(const StateTracker& tracker, const RestoreDriver& driver, uint64_t timeout) {
  const auto check = [](ze_result_t result, const char* call) {
    if (result == ZE_RESULT_NOT_READY) {
      throw std::runtime_error("Subcapture: work of the replay does not complete here, as it "
                               "waits for a signal of a later command; choose another range.");
    }
    Check(result, call);
  };
  for (const auto& [key, object] : tracker.Objects()) {
    if (object.Type == ObjectType::CommandList && object.Immediate) {
      check(driver.zeCommandListHostSynchronize(
                static_cast<ze_command_list_handle_t>(object.Handle), timeout),
            "zeCommandListHostSynchronize");
    } else if (object.Type == ObjectType::Queue) {
      check(driver.zeCommandQueueSynchronize(static_cast<ze_command_queue_handle_t>(object.Handle),
                                             timeout),
            "zeCommandQueueSynchronize");
    }
  }
}

std::set<GITSKey> RestoreState(const StateTracker& tracker,
                               const RestoreDriver& driver,
                               const ReplayMemory& memory,
                               uint32_t threadId,
                               const RestoreOutput& output) {
  const Writer writer(threadId, output);
  WriteObjects(tracker, writer);
  RestoreLists lists(driver, writer);
  WriteAdvice(tracker, writer, lists);
  WriteContents(tracker, driver, memory, writer, lists);
  std::set<GITSKey> empty = WriteListContents(tracker, writer);
  WriteSignaledEvents(tracker, driver, writer, lists);
  WriteSignaledFences(tracker, driver, writer, lists);
  lists.WriteReleases();
  return empty;
}

void WriteSynchronizes(const StateTracker& tracker,
                       uint32_t threadId,
                       const RestoreOutput& output) {
  const Writer writer(threadId, output);
  for (const auto& [key, object] : tracker.Objects()) {
    if (object.Type == ObjectType::CommandList && object.Immediate) {
      zeCommandListHostSynchronizeCommand command(
          threadId, static_cast<ze_command_list_handle_t>(object.Handle), NO_TIMEOUT);
      command.m_hCommandList.Key = key;
      writer.Write<zeCommandListHostSynchronizeCommandSerializer>(command);
      writer.Returned(command.m_Key);
    } else if (object.Type == ObjectType::Queue) {
      zeCommandQueueSynchronizeCommand command(
          threadId, static_cast<ze_command_queue_handle_t>(object.Handle), NO_TIMEOUT);
      command.m_hCommandQueue.Key = key;
      writer.Write<zeCommandQueueSynchronizeCommandSerializer>(command);
      writer.Returned(command.m_Key);
    }
  }
}

} // namespace gits::levelzero

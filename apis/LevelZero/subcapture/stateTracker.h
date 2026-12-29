// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace gits::levelzero {

// A command of the stream, as the stream holds it.
struct RecordedCommand {
  uint64_t Order{};
  CommandId Id{};
  std::vector<char> Data;
};

using RecordedPtr = std::shared_ptr<const RecordedCommand>;

enum class ObjectType {
  Context,
  Queue,
  CommandList,
  Module,
  BuildLog,
  Kernel,
  EventPool,
  Event,
  Fence,
  Image,
  Sampler,
};

// What a command of an object sets, of which the latest command is kept.
enum class StateSlot : uint32_t {
  Argument,
  GroupSize,
  IndirectAccess,
  CacheConfig,
  GlobalOffset,
  SchedulingHint,
  FunctionPointer,
  GlobalPointer,
  Priority,
  Qos,
  Closed,
  Residency,
};

struct ObjectState {
  RecordedPtr Command;
  // The image or sampler a kernel argument names, or 0.
  GITSKey Refers{};
  // What a kernel argument may hold addresses in, one for each of its 8-byte words.
  std::vector<uint64_t> Addresses;
};

struct TrackedDevice {
  GITSKey Key{};
  ze_device_handle_t Handle{};
};

// Advice a command list gives for memory.
struct MemoryAdvice {
  TrackedDevice Device;
  // The address of the stream and the bytes the advice is for.
  uint64_t Address{};
  uint64_t Size{};
  ze_memory_advice_t Advice{};
};

// Advice that memory was given, the context of that memory and the device of the list that gave
// the advice last.
struct AppliedAdvice {
  MemoryAdvice Advice;
  GITSKey Context{};
  ze_context_handle_t ContextHandle{};
  TrackedDevice ListDevice;
  uint64_t Order{};
};

// A command of a regular command list, which the list runs each time it is executed.
struct ListCommand {
  RecordedPtr Command;
  // What had set the state of the kernels it launches when it was appended.
  std::vector<RecordedPtr> KernelState;
  // The objects it uses.
  std::vector<GITSKey> Uses;
  // Of a copy from another context, that context, which may be the default one of a driver and
  // so none of the objects. Otherwise 0.
  GITSKey SourceContext{};
  // The addresses it and the arguments of its kernels name.
  std::vector<uint64_t> Addresses;
  // The memory it uses where it tells how many bytes: their address and number.
  std::vector<std::pair<uint64_t, uint64_t>> Ranges;
  // Of a command that gives advice for memory.
  std::optional<MemoryAdvice> Advice;
};

struct TrackedObject {
  ObjectType Type{};
  GITSKey Context{};
  // The module of a kernel or build log, the pool of an event.
  GITSKey Parent{};
  // The handle in the player.
  void* Handle{};
  RecordedPtr Creation;
  std::map<std::pair<StateSlot, uint64_t>, ObjectState> State;
  // Of a command queue or list, and the first device of an event pool that names its devices.
  TrackedDevice Device;
  // Of a command queue.
  uint32_t Ordinal{};
  // Of a command list.
  bool Immediate{};
  // Of a regular command list, what was appended since it was created or reset.
  std::vector<ListCommand> Contents;
  // Whether the application may change appended commands of the list (mutable commands).
  bool Mutable{};
};

struct TrackedAllocation {
  size_t Size{};
  ze_memory_type_t Type{};
  GITSKey Context{};
  ze_context_handle_t ContextHandle{};
  // The device of a device or shared allocation.
  GITSKey Device{};
  ze_device_handle_t DeviceHandle{};
  RecordedPtr Creation;
  // What made memory of it resident and was not evicted, by the device, address and size.
  std::map<std::tuple<GITSKey, uint64_t, uint64_t>, RecordedPtr> Residency;
  // Imported from a handle, which the restore cannot export again.
  bool Imported{};
  // A Windows handle of it was exported, which the restore cannot export again.
  bool Exported{};
};

// The objects and allocations of the replay, and the commands of the stream that bring a
// player into the same state.
class StateTracker {
public:
  // Takes a command of the stream the player ran, with its bytes. A command that failed
  // changes no state.
  void Track(const Command& command, const char* data, uint64_t size);

  // The first command tracked that the state restore cannot reproduce; empty for none.
  const std::string& Unsupported() const {
    return m_Unsupported;
  }
  // Whether appending the command of a regular list once more does what it did: the objects it
  // uses live, and no address it names is of memory that was freed.
  bool CanAppendAgain(const ListCommand& command) const;
  // How many kernel launches were appended to regular command lists, which run them when the
  // list is executed, and the list of the last one.
  uint64_t RegularLaunches() const {
    return m_RegularLaunches;
  }
  GITSKey LastRegularLaunchList() const {
    return m_LastRegularLaunchList;
  }
  // The calls that find the drivers and devices, in the order of the stream.
  const std::vector<RecordedPtr>& Discovery() const {
    return m_Discovery;
  }
  const std::map<GITSKey, TrackedObject>& Objects() const {
    return m_Objects;
  }
  // By the address of the stream.
  const std::map<uint64_t, TrackedAllocation>& Allocations() const {
    return m_Allocations;
  }
  // A command of the stream as its call is made, with the result it was recorded with. A call
  // that may block returns after later commands, where a range may start, so the advice it
  // gives for memory is tracked here and not by Track.
  void TrackAdvice(const Command& command);
  // The advice given for the memory the stream holds, each once, in the order in which each was
  // given last. Giving it again in that order leaves the memory with the advice it has.
  std::vector<AppliedAdvice> Advice() const;
  // The first device the stream found.
  const std::optional<TrackedDevice>& Device() const {
    return m_Device;
  }
  // The first device found of the driver of the context, if both are known.
  std::optional<TrackedDevice> DriverDevice(GITSKey context) const;
  // The destroys of objects whose creation the restore writes, as other objects of it live.
  const std::vector<std::pair<GITSKey, RecordedPtr>>& Releases() const {
    return m_Releases;
  }
  // The handles of the contexts seen, among them the default context of a driver.
  const std::map<GITSKey, ze_context_handle_t>& Contexts() const {
    return m_Contexts;
  }

private:
  RecordedPtr Keep(const Command& command, const char* data, uint64_t size);
  // Whether a command that only finds what it found before was tracked, as of an application
  // that asks again each frame. Remembers the command.
  bool Repeated(const Command& command, const char* data, uint64_t size);
  TrackedObject& Add(GITSKey key, ObjectType type, void* handle, RecordedPtr creation);
  TrackedObject* Find(GITSKey key);
  void AddContext(GITSKey key, void* handle, RecordedPtr creation);
  void MarkMutable(GITSKey list);
  // Removes the object, and all objects and allocations of a context.
  void Remove(GITSKey key);
  void SetState(GITSKey key, StateSlot slot, uint64_t index, ObjectState state);
  void SetState(GITSKey key, StateSlot slot, uint64_t index, RecordedPtr command);
  void Allocated(uint64_t address, const TrackedAllocation& allocation);
  void MarkImported(uint64_t address);
  // Remembers the handle of a context a command names, and returns its key.
  GITSKey Context(const HandleArgument<ze_context_handle_t>& context);
  void Appended(GITSKey list,
                const Command& command,
                const char* data,
                uint64_t size,
                const std::vector<GITSKey>& kernels,
                ListCommand appended);
  void Freed(uint64_t address);
  // The allocation that holds the address, or null.
  TrackedAllocation* AllocationAt(uint64_t address);
  void Evicted(TrackedAllocation& allocation, GITSKey device, uint64_t address, uint64_t size);
  // A command list gave the advice: an immediate one as it got it, a regular one as it ran.
  void Advised(const MemoryAdvice& advice, const TrackedObject& list);
  void Executed(const std::vector<GITSKey>& lists);
  // Adds the range to m_Freed, and forgets the advice for it.
  void MarkFreed(uint64_t address, size_t size);
  void SetUnsupported(const Command& command);
  void SetUnsupported(std::string_view what);

  uint64_t m_Order{};
  // The size of each allocation that was freed, by its address.
  std::map<uint64_t, size_t> m_Freed;
  uint64_t m_RegularLaunches{};
  GITSKey m_LastRegularLaunchList{};
  std::string m_Unsupported;
  std::vector<RecordedPtr> m_Discovery;
  std::map<GITSKey, TrackedObject> m_Objects;
  std::map<uint64_t, TrackedAllocation> m_Allocations;
  // By the address, size, device and advice.
  std::map<std::tuple<uint64_t, uint64_t, GITSKey, ze_memory_advice_t>, AppliedAdvice> m_Advice;
  std::optional<TrackedDevice> m_Device;
  // The driver of each context where the stream names it, by its handle in the player, and the
  // first device found of each driver.
  std::map<GITSKey, ze_driver_handle_t> m_ContextDrivers;
  std::map<ze_driver_handle_t, TrackedDevice> m_DriverDevices;
  std::vector<std::pair<GITSKey, RecordedPtr>> m_Releases;
  // The commands Repeated remembers: the identifier and the arguments.
  std::set<std::pair<CommandId, std::string>> m_Seen;
  std::map<GITSKey, ze_context_handle_t> m_Contexts;
};

} // namespace gits::levelzero

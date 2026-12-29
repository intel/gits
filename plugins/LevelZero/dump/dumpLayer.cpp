// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "dumpLayer.h"

#include "log.h"

#include <xxhash.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string_view>
#include <thread>
#include <utility>

namespace gits::levelzero {

namespace {

const char* const SKIPPED_IMAGE = "Image";
const char* const SKIPPED_REGULAR_COMMAND_LIST = "RegularCommandList";
const char* const SKIPPED_GRAPH_CAPTURE = "GraphCapture";
const char* const SKIPPED_MEMORY_LIMIT = "MemoryLimit";
const char* const SKIPPED_OUT_OF_HOST_MEMORY = "OutOfHostMemory";
const char* const SKIPPED_AMBIGUOUS_ADDRESS = "AmbiguousAddress";
const char* const SKIPPED_NOT_COMPLETE = "NotComplete";
const char* const SKIPPED_NOT_COMPLETE_AT_EXIT = "NotCompleteAtExit";

constexpr uint32_t EVENTS_PER_POOL = 64;

std::string Hex(uint64_t value) {
  char text[19];
  std::snprintf(text, sizeof(text), "0x%016llx", static_cast<unsigned long long>(value));
  return text;
}

// A name in double quotes, as YAML has it.
std::string Quoted(const std::string& text) {
  std::string quoted = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      quoted += '\\';
    }
    quoted += (static_cast<unsigned char>(c) < 32) ? '?' : c;
  }
  return quoted + "\"";
}

const char* TypeName(ze_memory_type_t type) {
  switch (type) {
  case ZE_MEMORY_TYPE_HOST:
    return "HostUSM";
  case ZE_MEMORY_TYPE_DEVICE:
    return "DeviceUSM";
  case ZE_MEMORY_TYPE_SHARED:
    return "SharedUSM";
  default:
    return nullptr;
  }
}

} // namespace

DumpLayer::DumpLayer(const DumpConfig& config,
                     const PluginDriverFunctions& driver,
                     std::chrono::milliseconds readWait)
    : Layer("DumpPlugin"),
      m_Config(config),
      m_Driver(driver),
      m_ReadWait(readWait),
      m_Kernels(config.Kernels) {
  std::error_code error;
  const std::filesystem::path directory = std::filesystem::path(config.Output).parent_path();
  if (!directory.empty()) {
    std::filesystem::create_directories(directory, error);
  }
  m_File.open(config.Output, std::ios::trunc);
  if (!m_File) {
    LOG_ERROR << "Dump - cannot write " << config.Output;
  }
  if (m_Config.RawData) {
    std::filesystem::create_directories(config.Output + ".data", error);
  }
}

void DumpLayer::StopDumping() {
  m_Stopped.store(true, std::memory_order_relaxed);
}

size_t DumpLayer::Drain(std::chrono::milliseconds wait) {
  const auto deadline = std::chrono::steady_clock::now() + wait;
  const std::lock_guard lock(m_Mutex);
  while (true) {
    PollLocked();
    if (m_Pending.empty() || std::chrono::steady_clock::now() >= deadline) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  size_t left = 0;
  for (auto& [list, queue] : m_Pending) {
    for (const auto& reads : queue) {
      AbandonLocked(*reads, SKIPPED_NOT_COMPLETE_AT_EXIT, ZE_RESULT_SUCCESS);
      ++left;
    }
  }
  m_Pending.clear();
  m_HasPending.store(false, std::memory_order_release);
  if (left != 0) {
    LOG_WARNING << "Dump - the reads after " << left
                << " launches did not complete; their entries say Skipped: "
                << SKIPPED_NOT_COMPLETE_AT_EXIT;
  }
  return left;
}

void DumpLayer::Post(Command&) {
  if (!m_HasPending.load(std::memory_order_acquire)) {
    return;
  }
  // A thread that holds the lock may wait for reads that wait for this one.
  const std::unique_lock lock(m_Mutex, std::try_to_lock);
  if (lock.owns_lock()) {
    PollLocked();
  }
}

void DumpLayer::Post(zeCommandListCreateCommand& command) {
  if (command.m_Return.Value == ZE_RESULT_SUCCESS && !command.m_phCommandList.Value.empty()) {
    const std::lock_guard lock(m_Mutex);
    m_Lists[command.m_phCommandList.Value[0]] = {command.m_hContext.Value, false};
  }
  Post(static_cast<Command&>(command));
}

void DumpLayer::Post(zeCommandListCreateImmediateCommand& command) {
  if (command.m_Return.Value == ZE_RESULT_SUCCESS && !command.m_phCommandList.Value.empty()) {
    const std::lock_guard lock(m_Mutex);
    m_Lists[command.m_phCommandList.Value[0]] = {command.m_hContext.Value, true};
  }
  Post(static_cast<Command&>(command));
}

void DumpLayer::Post(zeCommandListCreateCloneExpCommand& command) {
  if (command.m_Return.Value == ZE_RESULT_SUCCESS && !command.m_phClonedCommandList.Value.empty()) {
    const std::lock_guard lock(m_Mutex);
    const auto source = m_Lists.find(command.m_hCommandList.Value);
    if (source != m_Lists.end()) {
      const CommandList clone{source->second.Context, false};
      m_Lists[command.m_phClonedCommandList.Value[0]] = clone;
    }
  }
  Post(static_cast<Command&>(command));
}

void DumpLayer::Pre(zeCommandListDestroyCommand& command) {
  const ze_command_list_handle_t list = command.m_hCommandList.Value;
  const std::lock_guard lock(m_Mutex);
  WaitForReadsLocked([list](const Reads& reads) { return reads.List == list; }, command.GetName());
  const auto queue = m_Pending.find(list);
  if (queue != m_Pending.end()) {
    for (const auto& reads : queue->second) {
      AbandonLocked(*reads, SKIPPED_NOT_COMPLETE, ZE_RESULT_SUCCESS);
    }
    m_Pending.erase(queue);
    m_HasPending.store(!m_Pending.empty(), std::memory_order_release);
  }
  m_Lists.erase(list);
}

void DumpLayer::Pre(zeContextDestroyCommand& command) {
  const ze_context_handle_t context = command.m_hContext.Value;
  const std::lock_guard lock(m_Mutex);
  WaitForReadsLocked([context](const Reads& reads) { return reads.Context == context; },
                     command.GetName());
  bool abandoned = false;
  for (auto queue = m_Pending.begin(); queue != m_Pending.end();) {
    if (queue->second.front()->Context != context) {
      ++queue;
      continue;
    }
    for (const auto& reads : queue->second) {
      AbandonLocked(*reads, SKIPPED_NOT_COMPLETE, ZE_RESULT_SUCCESS);
    }
    abandoned = true;
    queue = m_Pending.erase(queue);
  }
  m_HasPending.store(!m_Pending.empty(), std::memory_order_release);
  std::erase_if(m_Lists, [context](const auto& list) { return list.second.Context == context; });
  const auto events = m_Events.find(context);
  if (events != m_Events.end()) {
    // The events of reads that did not complete are still in use.
    if (!abandoned) {
      for (const ze_event_handle_t event : events->second.All) {
        m_Driver.zeEventDestroy(event);
      }
      for (const ze_event_pool_handle_t pool : events->second.Pools) {
        m_Driver.zeEventPoolDestroy(pool);
      }
    }
    m_Events.erase(events);
  }
}

void DumpLayer::Post(zeKernelCreateCommand& command) {
  if (command.m_Return.Value == ZE_RESULT_SUCCESS && !command.m_phKernel.Value.empty()) {
    // A new kernel starts without arguments, whatever an earlier one at its address had.
    const std::lock_guard lock(m_Mutex);
    m_KernelArguments.erase(command.m_phKernel.Value[0]);
  }
  Post(static_cast<Command&>(command));
}

void DumpLayer::Post(zeKernelDestroyCommand& command) {
  if (command.m_Return.Value == ZE_RESULT_SUCCESS) {
    const std::lock_guard lock(m_Mutex);
    m_KernelArguments.erase(command.m_hKernel.Value);
  }
  Post(static_cast<Command&>(command));
}

void DumpLayer::Post(zeKernelSetArgumentValueCommand& command) {
  if (command.m_Return.Value == ZE_RESULT_SUCCESS) {
    const std::lock_guard lock(m_Mutex);
    KernelArguments& arguments = m_KernelArguments[command.m_hKernel.Value];
    const KernelArgumentValue& value = command.m_pArgValue;
    const uint32_t index = command.m_argIndex.Value;
    if (value.Object == KernelArgumentObject::Image) {
      arguments[index] = {true, 0, value.Key};
    } else if (value.Object == KernelArgumentObject::None && value.Bytes.HasValue &&
               value.Bytes.Data.size() == sizeof(uint64_t)) {
      KernelArgument argument;
      std::memcpy(&argument.Value, value.Bytes.Data.data(), sizeof(uint64_t));
      arguments[index] = argument;
    } else {
      // Local memory, a value of another size or a sampler takes the place of an address.
      arguments.erase(index);
    }
  }
  Post(static_cast<Command&>(command));
}

void DumpLayer::Pre(zeCommandListAppendLaunchKernelCommand& command) {
  Appending(command, {command.m_hKernel.Value});
}

void DumpLayer::Post(zeCommandListAppendLaunchKernelCommand& command) {
  Appended(command, command.m_Return.Value, command.m_hCommandList.Value,
           command.m_hSignalEvent.Value);
}

void DumpLayer::Pre(zeCommandListAppendLaunchKernelWithParametersCommand& command) {
  Appending(command, {command.m_hKernel.Value});
}

void DumpLayer::Post(zeCommandListAppendLaunchKernelWithParametersCommand& command) {
  Appended(command, command.m_Return.Value, command.m_hCommandList.Value,
           command.m_hSignalEvent.Value);
}

void DumpLayer::Pre(zeCommandListAppendLaunchCooperativeKernelCommand& command) {
  Appending(command, {command.m_hKernel.Value});
}

void DumpLayer::Post(zeCommandListAppendLaunchCooperativeKernelCommand& command) {
  Appended(command, command.m_Return.Value, command.m_hCommandList.Value,
           command.m_hSignalEvent.Value);
}

void DumpLayer::Pre(zeCommandListAppendLaunchKernelIndirectCommand& command) {
  Appending(command, {command.m_hKernel.Value});
}

void DumpLayer::Post(zeCommandListAppendLaunchKernelIndirectCommand& command) {
  Appended(command, command.m_Return.Value, command.m_hCommandList.Value,
           command.m_hSignalEvent.Value);
}

void DumpLayer::Pre(zeCommandListAppendLaunchMultipleKernelsIndirectCommand& command) {
  Appending(command, command.m_phKernels.Value);
}

void DumpLayer::Post(zeCommandListAppendLaunchMultipleKernelsIndirectCommand& command) {
  Appended(command, command.m_Return.Value, command.m_hCommandList.Value,
           command.m_hSignalEvent.Value);
}

void DumpLayer::Post(UnsupportedCommand& command) {
  if (std::string_view(command.GetName()) == "zeCommandListAppendLaunchKernelWithArguments") {
    const std::lock_guard lock(m_Mutex);
    ++m_Launches;
  }
  Post(static_cast<Command&>(command));
}

void DumpLayer::Appending(const Command& command, const std::vector<ze_kernel_handle_t>& kernels) {
  const std::lock_guard lock(m_Mutex);
  const uint64_t number = ++m_Launches;
  if (m_Stopped.load(std::memory_order_relaxed) || !m_Kernels[static_cast<size_t>(number)]) {
    return;
  }
  Launch launch;
  launch.Number = number;
  for (const ze_kernel_handle_t kernel : kernels) {
    const auto arguments = m_KernelArguments.find(kernel);
    Launch::Kernel& appended = launch.Kernels.emplace_back();
    if (arguments != m_KernelArguments.end() && !arguments->second.empty()) {
      appended.Name = Quoted(KernelName(kernel));
      appended.Arguments = arguments->second;
    }
  }
  m_Appending[command.m_Key] = std::move(launch);
}

void DumpLayer::Appended(const Command& command,
                         ze_result_t result,
                         ze_command_list_handle_t list,
                         ze_event_handle_t signal) {
  const std::lock_guard lock(m_Mutex);
  PollLocked();
  const auto appending = m_Appending.find(command.m_Key);
  if (appending == m_Appending.end()) {
    return;
  }
  const Launch launch = std::move(appending->second);
  m_Appending.erase(appending);
  const auto known = m_Lists.find(list);
  // The recorder does not write a launch that returns while it closes.
  if (m_Stopped.load(std::memory_order_relaxed) || result != ZE_RESULT_SUCCESS ||
      known == m_Lists.end()) {
    return;
  }
  auto reads = std::make_unique<Reads>();
  reads->Context = known->second.Context;
  reads->List = list;
  reads->LaunchSignal = signal;
  Describe(command, launch, *reads);

  const char* skipped = nullptr;
  if (!known->second.Immediate) {
    skipped = SKIPPED_REGULAR_COMMAND_LIST;
  } else if (m_Driver.zeCommandListIsGraphCaptureEnabledExt != nullptr &&
             m_Driver.zeCommandListIsGraphCaptureEnabledExt(list) == ZE_RESULT_QUERY_TRUE) {
    skipped = SKIPPED_GRAPH_CAPTURE;
  }
  if (skipped != nullptr) {
    for (const Entry& entry : reads->Entries) {
      WriteLocked(entry, std::string(", Skipped: ") +
                             (entry.Skipped != nullptr ? entry.Skipped : skipped));
    }
    return;
  }
  if (Enqueue(*reads)) {
    m_Pending[list].push_back(std::move(reads));
    m_HasPending.store(true, std::memory_order_release);
  } else {
    CompleteLocked(*reads);
  }
}

void DumpLayer::Describe(const Command& command, const Launch& launch, Reads& reads) {
  for (size_t k = 0; k < launch.Kernels.size(); ++k) {
    const Launch::Kernel& kernel = launch.Kernels[k];
    for (const auto& [index, argument] : kernel.Arguments) {
      const std::string name =
          (launch.Kernels.size() > 1 ? std::to_string(k) + "." : "") + std::to_string(index);
      Entry entry;
      entry.Start = "- {Kind: Kernel, Key: " + std::to_string(command.m_Key) +
                    ", Launch: " + std::to_string(launch.Number) + ", Kernel: " + kernel.Name +
                    ", Arg: " + name + ", Object: ";
      entry.Copy = NO_COPY;
      entry.RawName = "K" + std::to_string(command.m_Key) + "_A" + name + ".bin";
      if (argument.IsImage) {
        entry.Start += "O" + std::to_string(argument.Image);
        entry.Skipped = SKIPPED_IMAGE;
        reads.Entries.push_back(std::move(entry));
        continue;
      }
      const uint64_t replayed = ReplayAddress(argument.Value);
      if (replayed == 0) {
        continue;
      }
      const void* address = reinterpret_cast<const void*>(static_cast<uintptr_t>(replayed));
      ze_memory_allocation_properties_t properties{ZE_STRUCTURE_TYPE_MEMORY_ALLOCATION_PROPERTIES};
      if (m_Driver.zeMemGetAllocProperties(reads.Context, address, &properties, nullptr) !=
          ZE_RESULT_SUCCESS) {
        continue;
      }
      // A value that is no address of memory allocated through Level Zero.
      entry.Type = TypeName(properties.type);
      if (entry.Type == nullptr) {
        continue;
      }
      void* base = nullptr;
      size_t size = 0;
      entry.Error = m_Driver.zeMemGetAddressRange(reads.Context, address, &base, &size);
      if (entry.Error != ZE_RESULT_SUCCESS || base == nullptr || size == 0) {
        entry.Start += Hex(argument.Value);
        reads.Entries.push_back(std::move(entry));
        continue;
      }
      const uint64_t offset = replayed - reinterpret_cast<uintptr_t>(base);
      entry.Start += Hex(argument.Value - offset) + ", Offset: " + std::to_string(offset);
      const auto copy = std::find_if(reads.Copies.begin(), reads.Copies.end(),
                                     [base](const Copy& c) { return c.Base == base; });
      entry.Copy = static_cast<size_t>(copy - reads.Copies.begin());
      if (copy == reads.Copies.end()) {
        reads.Copies.push_back({base, size});
      }
      reads.Entries.push_back(std::move(entry));
    }
  }
}

bool DumpLayer::Enqueue(Reads& reads) {
  if (reads.Copies.empty()) {
    return false;
  }
  ze_result_t error = ZE_RESULT_SUCCESS;
  reads.Done = AcquireEvent(reads.Context, error);
  bool allocated = false;
  for (Copy& copy : reads.Copies) {
    if (reads.Done == nullptr) {
      copy.Error = error;
      continue;
    }
    if (m_PendingBytes != 0 && m_PendingBytes + copy.Size > m_Config.MaxPendingBytes) {
      copy.Skipped = SKIPPED_MEMORY_LIMIT;
      if (!std::exchange(m_WarnedMemory, true)) {
        LOG_WARNING << "Dump - the reads that did not complete hold " << m_PendingBytes
                    << " bytes, so allocations that do not fit in " << m_Config.MaxPendingBytes
                    << " bytes are not dumped until they complete; their entries say Skipped: "
                    << SKIPPED_MEMORY_LIMIT;
      }
      continue;
    }
    const ze_host_mem_alloc_desc_t desc{ZE_STRUCTURE_TYPE_HOST_MEM_ALLOC_DESC};
    if (m_Driver.zeMemAllocHost(reads.Context, &desc, copy.Size, 1, &copy.Staging) !=
        ZE_RESULT_SUCCESS) {
      copy.Staging = nullptr;
      copy.Skipped = SKIPPED_OUT_OF_HOST_MEMORY;
      LOG_WARNING << "Dump - cannot allocate " << copy.Size
                  << " bytes to read an allocation; its entries say Skipped: "
                  << SKIPPED_OUT_OF_HOST_MEMORY;
      continue;
    }
    m_PendingBytes += copy.Size;
    allocated = true;
  }
  if (!allocated) {
    return false;
  }

  // The copies start after the launch and the commands before it ended.
  error = m_Driver.zeCommandListAppendBarrier(reads.List, nullptr, 0, nullptr);
  if (error != ZE_RESULT_SUCCESS) {
    for (Copy& copy : reads.Copies) {
      if (copy.Staging != nullptr) {
        copy.Error = error;
      }
    }
    return false;
  }
  for (Copy& copy : reads.Copies) {
    if (copy.Staging != nullptr) {
      copy.Error = m_Driver.zeCommandListAppendMemoryCopy(reads.List, copy.Staging, copy.Base,
                                                          copy.Size, nullptr, 0, nullptr);
    }
  }
  // The commands after this one start after the copies ended.
  error = m_Driver.zeCommandListAppendBarrier(reads.List, reads.Done, 0, nullptr);
  if (error != ZE_RESULT_SUCCESS) {
    // The copies may still run, and nothing tells when they end, so their memory stays counted.
    for (Copy& copy : reads.Copies) {
      if (copy.Staging != nullptr) {
        copy.Staging = nullptr;
        copy.Error = error;
      }
    }
    return false;
  }
  return true;
}

std::string DumpLayer::KernelName(ze_kernel_handle_t kernel) {
  size_t size = 0;
  if (m_Driver.zeKernelGetName(kernel, &size, nullptr) != ZE_RESULT_SUCCESS || size == 0) {
    return {};
  }
  std::string name(size, '\0');
  if (m_Driver.zeKernelGetName(kernel, &size, name.data()) != ZE_RESULT_SUCCESS) {
    return {};
  }
  name.resize(std::strlen(name.c_str()));
  return name;
}

uint64_t DumpLayer::ReplayAddress(uint64_t recorded) const {
  return m_Driver.ReplayAddress != nullptr ? m_Driver.ReplayAddress(recorded) : recorded;
}

ze_event_handle_t DumpLayer::AcquireEvent(ze_context_handle_t context, ze_result_t& error) {
  Events& events = m_Events[context];
  if (events.Free.empty()) {
    const ze_event_pool_desc_t poolDesc{ZE_STRUCTURE_TYPE_EVENT_POOL_DESC, nullptr,
                                        ZE_EVENT_POOL_FLAG_HOST_VISIBLE, EVENTS_PER_POOL};
    ze_event_pool_handle_t pool = nullptr;
    error = m_Driver.zeEventPoolCreate(context, &poolDesc, 0, nullptr, &pool);
    if (error != ZE_RESULT_SUCCESS) {
      return nullptr;
    }
    events.Pools.push_back(pool);
    for (uint32_t i = 0; i < EVENTS_PER_POOL; ++i) {
      // The host scope makes what the copies wrote visible to the host.
      const ze_event_desc_t eventDesc{ZE_STRUCTURE_TYPE_EVENT_DESC, nullptr, i,
                                      ZE_EVENT_SCOPE_FLAG_HOST, 0};
      ze_event_handle_t event = nullptr;
      error = m_Driver.zeEventCreate(pool, &eventDesc, &event);
      if (error != ZE_RESULT_SUCCESS) {
        break;
      }
      events.All.push_back(event);
      events.Free.push_back(event);
    }
    if (events.Free.empty()) {
      return nullptr;
    }
  }
  const ze_event_handle_t event = events.Free.back();
  events.Free.pop_back();
  return event;
}

void DumpLayer::ReleaseEvent(ze_context_handle_t context, ze_event_handle_t event) {
  if (event != nullptr && m_Driver.zeEventHostReset(event) == ZE_RESULT_SUCCESS) {
    m_Events[context].Free.push_back(event);
  }
}

void DumpLayer::PollLocked() {
  for (auto queue = m_Pending.begin(); queue != m_Pending.end();) {
    PollListLocked(queue->second);
    queue = queue->second.empty() ? m_Pending.erase(queue) : std::next(queue);
  }
  m_HasPending.store(!m_Pending.empty(), std::memory_order_release);
}

void DumpLayer::PollListLocked(std::deque<std::unique_ptr<Reads>>& queue) {
  while (!queue.empty()) {
    const ze_result_t status = m_Driver.zeEventQueryStatus(queue.front()->Done);
    if (status == ZE_RESULT_NOT_READY) {
      return;
    }
    if (status == ZE_RESULT_SUCCESS) {
      CompleteLocked(*queue.front());
    } else {
      AbandonLocked(*queue.front(), nullptr, status);
    }
    queue.pop_front();
  }
}

template <typename Matches>
void DumpLayer::WaitForReadsLocked(const Matches& matches, const char* what) {
  const auto deadline = std::chrono::steady_clock::now() + m_ReadWait;
  for (auto& [list, queue] : m_Pending) {
    // The reads before the last that matches complete before it.
    const auto last = std::find_if(queue.rbegin(), queue.rend(),
                                   [&](const auto& reads) { return matches(*reads); });
    if (last == queue.rend()) {
      continue;
    }
    const auto left = std::max(std::chrono::nanoseconds::zero(),
                               std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   deadline - std::chrono::steady_clock::now()));
    if (m_Driver.zeEventHostSynchronize((*last)->Done, static_cast<uint64_t>(left.count())) ==
        ZE_RESULT_NOT_READY) {
      LOG_WARNING << "Dump - reads did not complete within " << m_ReadWait.count() << " ms before "
                  << what << ", which may change the memory they read";
    }
  }
  PollLocked();
}

void DumpLayer::CompleteLocked(Reads& reads) {
  struct Result {
    uint64_t Hash{};
    bool Ambiguous{false};
  };
  std::vector<Result> results(reads.Copies.size());
  for (size_t i = 0; i < reads.Copies.size(); ++i) {
    const Copy& copy = reads.Copies[i];
    if (copy.Staging == nullptr || copy.Error != ZE_RESULT_SUCCESS) {
      continue;
    }
    auto* bytes = static_cast<uint8_t*>(copy.Staging);
    if (m_Driver.StreamAddresses != nullptr) {
      size_t ambiguous = 0;
      m_Driver.StreamAddresses(bytes, copy.Size, reinterpret_cast<uintptr_t>(copy.Base),
                               &ambiguous);
      results[i].Ambiguous = ambiguous != 0;
    }
    results[i].Hash = XXH3_64bits(bytes, copy.Size);
  }
  for (const Entry& entry : reads.Entries) {
    if (entry.Skipped != nullptr) {
      WriteLocked(entry, std::string(", Skipped: ") + entry.Skipped);
      continue;
    }
    const Copy* copy = entry.Copy == NO_COPY ? nullptr : &reads.Copies[entry.Copy];
    const ze_result_t error = copy != nullptr ? copy->Error : entry.Error;
    if (copy != nullptr && copy->Skipped != nullptr) {
      WriteLocked(entry, std::string(", Skipped: ") + copy->Skipped);
    } else if (error != ZE_RESULT_SUCCESS || copy == nullptr) {
      WriteLocked(entry, std::string(", Type: ") + entry.Type +
                             ", Error: " + Hex(static_cast<uint32_t>(error)));
    } else if (results[entry.Copy].Ambiguous) {
      if (!std::exchange(m_WarnedAmbiguous, true)) {
        LOG_WARNING << "Dump - memory holds an address that is the end of one allocation and the "
                       "start of another, so what it is in the stream is not known; the entries "
                       "of such memory say Skipped: "
                    << SKIPPED_AMBIGUOUS_ADDRESS;
      }
      WriteLocked(entry, std::string(", Skipped: ") + SKIPPED_AMBIGUOUS_ADDRESS);
    } else {
      if (m_Config.RawData) {
        std::ofstream file(m_Config.Output + ".data/" + entry.RawName,
                           std::ios::binary | std::ios::trunc);
        file.write(static_cast<const char*>(copy->Staging),
                   static_cast<std::streamsize>(copy->Size));
      }
      WriteLocked(entry, std::string(", Type: ") + entry.Type +
                             ", Size: " + std::to_string(copy->Size) +
                             ", Hash: " + Hex(results[entry.Copy].Hash));
    }
  }
  FreeStaging(reads);
  ReleaseEvent(reads.Context, std::exchange(reads.Done, nullptr));
}

void DumpLayer::AbandonLocked(Reads& reads, const char* skipped, ze_result_t error) {
  for (const Entry& entry : reads.Entries) {
    const char* reason = entry.Skipped != nullptr ? entry.Skipped : skipped;
    WriteLocked(entry, reason != nullptr ? std::string(", Skipped: ") + reason
                                         : ", Error: " + Hex(static_cast<uint32_t>(error)));
  }
  // Their memory is never freed, so it stays counted.
}

void DumpLayer::WriteLocked(const Entry& entry, const std::string& rest) {
  // One line at a time, flushed: a process that is killed leaves what it dumped.
  m_File << entry.Start << rest << "}\n";
  m_File.flush();
}

void DumpLayer::FreeStaging(Reads& reads) {
  for (Copy& copy : reads.Copies) {
    if (copy.Staging != nullptr) {
      m_PendingBytes -= copy.Size;
      m_Driver.zeMemFree(reads.Context, std::exchange(copy.Staging, nullptr));
    }
  }
}

void DumpLayer::WaitForAllocation(uint64_t recorded, const char* what) {
  if (!m_HasPending.load(std::memory_order_acquire)) {
    return;
  }
  const uint64_t address = ReplayAddress(recorded);
  const std::lock_guard lock(m_Mutex);
  WaitForReadsLocked(
      [address](const Reads& reads) {
        return std::any_of(reads.Copies.begin(), reads.Copies.end(), [address](const Copy& copy) {
          return reinterpret_cast<uintptr_t>(copy.Base) == address;
        });
      },
      what);
}

void DumpLayer::Pre(zeMemFreeCommand& command) {
  WaitForAllocation(command.m_ptr.Value, command.GetName());
}

void DumpLayer::Pre(zeMemFreeExtCommand& command) {
  WaitForAllocation(command.m_ptr.Value, command.GetName());
}

void DumpLayer::Pre(MemoryUpdateCommand& command) {
  // The recorder gets the update after the application wrote the memory.
  if (m_Driver.ReplayAddress != nullptr) {
    WaitForAllocation(command.m_Address, "the write of what the host wrote");
  }
}

void DumpLayer::Post(zeEventHostSynchronizeCommand& command) {
  if (command.m_Return.Value == ZE_RESULT_SUCCESS && m_HasPending.load(std::memory_order_acquire)) {
    const ze_event_handle_t event = command.m_hEvent.Value;
    const std::lock_guard lock(m_Mutex);
    WaitForReadsLocked([event](const Reads& reads) { return reads.LaunchSignal == event; },
                       "the host, after it waited for the launch,");
  }
  Post(static_cast<Command&>(command));
}

void DumpLayer::Post(zeEventQueryStatusCommand& command) {
  if (command.m_Return.Value == ZE_RESULT_SUCCESS && m_HasPending.load(std::memory_order_acquire)) {
    const ze_event_handle_t event = command.m_hEvent.Value;
    const std::lock_guard lock(m_Mutex);
    WaitForReadsLocked([event](const Reads& reads) { return reads.LaunchSignal == event; },
                       "the host, after it saw that the launch ended,");
  }
  Post(static_cast<Command&>(command));
}

} // namespace gits::levelzero

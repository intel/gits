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
#include <memory>
#include <string_view>
#include <thread>
#include <utility>

namespace gits::levelzero {

namespace {

const char* const SKIPPED_UNKNOWN_IMAGE = "UnknownImage";
const char* const SKIPPED_IMAGE_FORMAT = "ImageFormat";
const char* const SKIPPED_MUTABLE_COMMAND_LIST = "MutableCommandList";
const char* const SKIPPED_REPEATED = "RepeatedInSubmission";
const char* const SKIPPED_GRAPH_CAPTURE = "GraphCapture";
const char* const SKIPPED_OTHER_CONTEXT = "OtherContext";
const char* const SKIPPED_MEMORY_LIMIT = "MemoryLimit";
const char* const SKIPPED_OUT_OF_HOST_MEMORY = "OutOfHostMemory";
const char* const SKIPPED_AMBIGUOUS_ADDRESS = "AmbiguousAddress";
const char* const SKIPPED_NOT_COMPLETE = "NotComplete";
const char* const SKIPPED_NOT_COMPLETE_AT_EXIT = "NotCompleteAtExit";
const char* const SKIPPED_HOST_WAITED = "HostWaitedBeforeReads";

constexpr uint32_t EVENTS_PER_POOL = 64;

// How many bytes from `address` the next 8-byte word starts.
size_t ToWordEnd(uintptr_t address) {
  return (sizeof(uint64_t) - address % sizeof(uint64_t)) % sizeof(uint64_t);
}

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
  for (auto& [key, queue] : m_Pending) {
    for (const auto& reads : queue) {
      AbandonLocked(*reads, SKIPPED_NOT_COMPLETE_AT_EXIT, ZE_RESULT_SUCCESS);
      ++left;
    }
  }
  m_Pending.clear();
  m_HasPending.store(false, std::memory_order_release);
  if (left != 0) {
    LOG_WARNING << "Dump - the reads after " << left
                << " launches and copies did not complete; their entries say Skipped: "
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
      const CommandList clone{source->second.Context, false, source->second.Mutable};
      m_Lists[command.m_phClonedCommandList.Value[0]] = clone;
    }
    const auto recording = m_Recordings.find(command.m_hCommandList.Value);
    if (recording != m_Recordings.end()) {
      // A copy, as inserting may move what the iterator refers to.
      const std::shared_ptr<Recording> shared = recording->second;
      m_Recordings[command.m_phClonedCommandList.Value[0]] = shared;
    }
  }
  Post(static_cast<Command&>(command));
}

void DumpLayer::Pre(zeCommandListDestroyCommand& command) {
  const ze_command_list_handle_t list = command.m_hCommandList.Value;
  const std::lock_guard lock(m_Mutex);
  FinishLocked(list, command.GetName());
  // The driver may not destroy a list whose reads still run.
  if (const auto found = m_Recordings.find(list); found != m_Recordings.end()) {
    FinishLocked(found->second.get(), command.GetName());
  }
  DestroyedList destroyed;
  if (const auto known = m_Lists.find(list); known != m_Lists.end()) {
    destroyed.List = known->second;
    m_Lists.erase(known);
  }
  if (const auto found = m_Recordings.find(list); found != m_Recordings.end()) {
    destroyed.Recorded = std::move(found->second);
    m_Recordings.erase(found);
  }
  m_Destroying[command.m_Key] = std::move(destroyed);
}

void DumpLayer::Post(zeCommandListDestroyCommand& command) {
  {
    const std::lock_guard lock(m_Mutex);
    if (const auto found = m_Destroying.find(command.m_Key); found != m_Destroying.end()) {
      DestroyedList destroyed = std::move(found->second);
      m_Destroying.erase(found);
      const ze_command_list_handle_t list = command.m_hCommandList.Value;
      if (command.m_Return.Value == ZE_RESULT_SUCCESS) {
        ReleaseLocked(std::move(destroyed.Recorded), command.GetName());
      } else {
        if (destroyed.List) {
          m_Lists[list] = *destroyed.List;
        }
        if (destroyed.Recorded) {
          m_Recordings[list] = std::move(destroyed.Recorded);
        }
      }
    }
  }
  Post(static_cast<Command&>(command));
}

void DumpLayer::Pre(zeContextDestroyCommand& command) {
  const ze_context_handle_t context = command.m_hContext.Value;
  const std::lock_guard lock(m_Mutex);
  WaitForReadsLocked([context](const Reads& reads) { return reads.Context == context; },
                     command.GetName());
  std::vector<ze_command_list_handle_t> lists;
  for (const auto& [list, info] : m_Lists) {
    if (info.Context == context) {
      lists.push_back(list);
    }
  }
  for (const ze_command_list_handle_t list : lists) {
    FinishLocked(list, command.GetName());
    ReleaseRecordingLocked(list, command.GetName());
    m_Lists.erase(list);
  }
  const auto events = m_Events.find(context);
  if (events != m_Events.end()) {
    // The events of reads that did not complete are still in use.
    if (!events->second.Abandoned) {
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

void DumpLayer::Pre(zeCommandListResetCommand& command) {
  const std::lock_guard lock(m_Mutex);
  // The driver may not reset a list whose reads still run.
  if (const auto found = m_Recordings.find(command.m_hCommandList.Value);
      found != m_Recordings.end()) {
    FinishLocked(found->second.get(), command.GetName());
  }
}

void DumpLayer::Post(zeCommandListResetCommand& command) {
  if (command.m_Return.Value == ZE_RESULT_SUCCESS) {
    const ze_command_list_handle_t list = command.m_hCommandList.Value;
    const std::lock_guard lock(m_Mutex);
    ReleaseRecordingLocked(list, command.GetName());
    const auto known = m_Lists.find(list);
    if (known != m_Lists.end()) {
      known->second.Mutable = false;
    }
  }
  Post(static_cast<Command&>(command));
}

void DumpLayer::MutableList(ze_result_t result, ze_command_list_handle_t list) {
  if (result != ZE_RESULT_SUCCESS) {
    return;
  }
  const std::lock_guard lock(m_Mutex);
  const auto known = m_Lists.find(list);
  if (known != m_Lists.end()) {
    known->second.Mutable = true;
  }
}

void DumpLayer::Post(zeCommandListGetNextCommandIdExpCommand& command) {
  MutableList(command.m_Return.Value, command.m_hCommandList.Value);
  Post(static_cast<Command&>(command));
}

void DumpLayer::Post(zeCommandListGetNextCommandIdWithKernelsExpCommand& command) {
  MutableList(command.m_Return.Value, command.m_hCommandList.Value);
  Post(static_cast<Command&>(command));
}

void DumpLayer::Post(zeCommandListGetNextCommandIdExtCommand& command) {
  MutableList(command.m_Return.Value, command.m_hCommandList.Value);
  Post(static_cast<Command&>(command));
}

void DumpLayer::Post(zeCommandListGetNextCommandIdWithKernelsExtCommand& command) {
  MutableList(command.m_Return.Value, command.m_hCommandList.Value);
  Post(static_cast<Command&>(command));
}

void DumpLayer::Pre(zeCommandQueueExecuteCommandListsCommand& command) {
  Submitting(command, command.m_phCommandLists.Value);
}

void DumpLayer::Post(zeCommandQueueExecuteCommandListsCommand& command) {
  Submitted(command, command.m_Return.Value);
}

void DumpLayer::Pre(zeCommandListImmediateAppendCommandListsExpCommand& command) {
  if (!CapturesIntoGraph(command.m_hCommandListImmediate.Value)) {
    Submitting(command, command.m_phCommandLists.Value);
  }
}

void DumpLayer::Post(zeCommandListImmediateAppendCommandListsExpCommand& command) {
  Submitted(command, command.m_Return.Value);
}

void DumpLayer::Pre(zeCommandListImmediateAppendCommandListsWithParametersCommand& command) {
  if (!CapturesIntoGraph(command.m_hCommandListImmediate.Value)) {
    Submitting(command, command.m_phCommandLists.Value);
  }
}

void DumpLayer::Post(zeCommandListImmediateAppendCommandListsWithParametersCommand& command) {
  Submitted(command, command.m_Return.Value);
}

void DumpLayer::Submitting(const Command& command,
                           const std::vector<ze_command_list_handle_t>& lists) {
  const std::lock_guard lock(m_Mutex);
  // Each recording with the number of times the submission runs it.
  std::vector<std::pair<std::shared_ptr<Recording>, size_t>> submitted;
  for (const ze_command_list_handle_t list : lists) {
    const auto found = m_Recordings.find(list);
    if (found == m_Recordings.end()) {
      continue;
    }
    const auto same = std::find_if(submitted.begin(), submitted.end(),
                                   [&](const auto& entry) { return entry.first == found->second; });
    if (same != submitted.end()) {
      ++same->second;
    } else {
      submitted.emplace_back(found->second, 1);
    }
  }
  Submission submission;
  submission.Held = std::make_shared<Output>();
  for (const auto& [recording, times] : submitted) {
    // The execution before may have entries to write, and this one overwrites what it read.
    FinishLocked(recording.get(), command.GetName());
    if (m_Stopped.load(std::memory_order_relaxed)) {
      continue;
    }
    for (size_t time = 0; time < times; ++time) {
      ++recording->Executions;
      for (const auto& reads : recording->Commands) {
        reads->Execution = recording->Executions;
        // One execution of the submission writes the memory while another may be read.
        if (reads->Lost || times > 1) {
          submission.Skipped.push_back(
              {reads, reads->Execution, reads->Lost ? SKIPPED_NOT_COMPLETE : SKIPPED_REPEATED});
        }
      }
    }
    if (times > 1) {
      continue;
    }
    for (const auto& reads : recording->Commands) {
      if (reads->Lost) {
        continue;
      }
      reads->Held = submission.Held;
      // Signaled by the execution before.
      const ze_result_t status = m_Driver.zeEventHostReset(reads->Done);
      if (status == ZE_RESULT_SUCCESS) {
        m_Pending[recording.get()].push_back(reads);
      } else {
        AbandonLocked(*reads, nullptr, status);
      }
    }
    submission.Tracked.push_back(recording.get());
  }
  if (!submission.Tracked.empty() || !submission.Skipped.empty()) {
    m_Submitting[command.m_Key] = std::move(submission);
    m_HasPending.store(!m_Pending.empty(), std::memory_order_release);
  }
}

void DumpLayer::Submitted(const Command& command, ze_result_t result) {
  const std::lock_guard lock(m_Mutex);
  const auto submitting = m_Submitting.find(command.m_Key);
  if (submitting != m_Submitting.end()) {
    Output& output = *submitting->second.Held;
    // Lists that were not executed signal nothing.
    if (result != ZE_RESULT_SUCCESS) {
      for (const void* key : submitting->second.Tracked) {
        if (const auto queue = m_Pending.find(key); queue != m_Pending.end()) {
          std::erase_if(queue->second,
                        [&](const auto& reads) { return reads->Held.get() == &output; });
        }
      }
    }
    const bool written = result == ZE_RESULT_SUCCESS && !m_Stopped.load(std::memory_order_relaxed);
    output.Returned = true;
    output.Written = written;
    if (written) {
      m_File << output.Lines;
      m_File.flush();
    }
    output.Lines.clear();
    for (const std::string& file : output.Files) {
      std::error_code error;
      if (written) {
        std::filesystem::rename(file + ".held", file, error);
      } else {
        std::filesystem::remove(file + ".held", error);
      }
      if (error) {
        LOG_WARNING << "Dump - cannot " << (written ? "write " : "remove ") << file << ": "
                    << error.message();
      }
    }
    output.Files.clear();
    if (written) {
      for (const auto& [reads, execution, reason] : submitting->second.Skipped) {
        const uint64_t latest = std::exchange(reads->Execution, execution);
        // Written at once, not held with what a later execution of the reads writes.
        std::shared_ptr<Output> later = std::exchange(reads->Held, nullptr);
        WriteSkippedLocked(*reads, reason);
        reads->Execution = latest;
        reads->Held = std::move(later);
      }
    }
    m_Submitting.erase(submitting);
  }
  PollLocked();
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
  Appending(command, {command.m_hKernel.Value}, command.m_hSignalEvent.Value);
}

void DumpLayer::Post(zeCommandListAppendLaunchKernelCommand& command) {
  Appended(command, command.m_Return.Value, command.m_hCommandList.Value,
           command.m_hSignalEvent.Value);
}

void DumpLayer::Pre(zeCommandListAppendLaunchKernelWithParametersCommand& command) {
  Appending(command, {command.m_hKernel.Value}, command.m_hSignalEvent.Value);
}

void DumpLayer::Post(zeCommandListAppendLaunchKernelWithParametersCommand& command) {
  Appended(command, command.m_Return.Value, command.m_hCommandList.Value,
           command.m_hSignalEvent.Value);
}

void DumpLayer::Pre(zeCommandListAppendLaunchCooperativeKernelCommand& command) {
  Appending(command, {command.m_hKernel.Value}, command.m_hSignalEvent.Value);
}

void DumpLayer::Post(zeCommandListAppendLaunchCooperativeKernelCommand& command) {
  Appended(command, command.m_Return.Value, command.m_hCommandList.Value,
           command.m_hSignalEvent.Value);
}

void DumpLayer::Pre(zeCommandListAppendLaunchKernelIndirectCommand& command) {
  Appending(command, {command.m_hKernel.Value}, command.m_hSignalEvent.Value);
}

void DumpLayer::Post(zeCommandListAppendLaunchKernelIndirectCommand& command) {
  Appended(command, command.m_Return.Value, command.m_hCommandList.Value,
           command.m_hSignalEvent.Value);
}

void DumpLayer::Pre(zeCommandListAppendLaunchMultipleKernelsIndirectCommand& command) {
  Appending(command, command.m_phKernels.Value, command.m_hSignalEvent.Value);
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

void DumpLayer::Appending(const Command& command,
                          const std::vector<ze_kernel_handle_t>& kernels,
                          ze_event_handle_t signal) {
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
  SignalsLocked(command, signal);
}

void DumpLayer::Copying(const Command& command, ze_event_handle_t signal) {
  if (!m_Config.Reads || m_Stopped.load(std::memory_order_relaxed)) {
    return;
  }
  const std::lock_guard lock(m_Mutex);
  SignalsLocked(command, signal);
}

void DumpLayer::SignalsLocked(const Command& command, ze_event_handle_t signal) {
  if (signal != nullptr) {
    m_Signaling[command.m_Key] = {signal};
    m_HasSignaling.store(true, std::memory_order_release);
  }
}

bool DumpLayer::WaitedEarlyLocked(const Command& command) {
  const auto found = m_Signaling.find(command.m_Key);
  if (found == m_Signaling.end()) {
    return false;
  }
  const bool waited = found->second.Waited;
  // m_HasSignaling stays set: the reads of the command are not pending yet, and a host wait
  // has to take the mutex to see them.
  m_Signaling.erase(found);
  return waited;
}

void DumpLayer::HostWaited(ze_event_handle_t event) {
  if (!m_HasSignaling.load(std::memory_order_acquire)) {
    return;
  }
  const std::lock_guard lock(m_Mutex);
  for (auto& [key, signaling] : m_Signaling) {
    signaling.Waited = signaling.Waited || signaling.Event == event;
  }
  m_HasSignaling.store(!m_Signaling.empty(), std::memory_order_release);
}

void DumpLayer::Appended(const Command& command,
                         ze_result_t result,
                         ze_command_list_handle_t list,
                         ze_event_handle_t signal) {
  const std::lock_guard lock(m_Mutex);
  PollLocked();
  const bool waited = WaitedEarlyLocked(command);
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
  auto reads = std::make_shared<Reads>();
  reads->Context = known->second.Context;
  reads->List = list;
  reads->Signal = signal;
  Describe(command, launch, *reads);
  AppendReads(std::move(reads), known->second, waited);
}

void DumpLayer::AppendReads(std::shared_ptr<Reads> reads, const CommandList& list, bool waited) {
  const bool immediate = list.Immediate;
  const char* skipped = nullptr;
  if (list.Mutable) {
    skipped = SKIPPED_MUTABLE_COMMAND_LIST;
  } else if (immediate && CapturesIntoGraph(reads->List)) {
    skipped = SKIPPED_GRAPH_CAPTURE;
  } else if (immediate && waited) {
    // The host may have written the memory since. A regular list runs its reads with the rest.
    skipped = SKIPPED_HOST_WAITED;
  }
  if (skipped != nullptr) {
    WriteSkippedLocked(*reads, skipped);
    return;
  }
  if (!Enqueue(*reads)) {
    CompleteLocked(*reads);
  } else if (immediate) {
    m_Pending[reads->List].push_back(reads);
    m_HasPending.store(true, std::memory_order_release);
  } else {
    reads->Recorded = true;
    std::shared_ptr<Recording>& recording = m_Recordings[reads->List];
    if (!recording) {
      recording = std::make_shared<Recording>();
    }
    recording->Commands.push_back(std::move(reads));
  }
}

void DumpLayer::Copied(const Command& command,
                       ze_result_t result,
                       ze_command_list_handle_t list,
                       ze_event_handle_t signal,
                       const MemoryRead& read) {
  const std::lock_guard lock(m_Mutex);
  PollLocked();
  const bool waited = WaitedEarlyLocked(command);
  const auto known = m_Lists.find(list);
  if (!m_Config.Reads || m_Stopped.load(std::memory_order_relaxed) || result != ZE_RESULT_SUCCESS ||
      known == m_Lists.end()) {
    return;
  }
  const ze_context_handle_t context = known->second.Context;
  // Of a byte that is read or written, not of the end of memory.
  const auto replayed = [this](uint64_t recorded) {
    return reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(ReplayAddress(recorded, false)));
  };
  const auto type = [this](ze_context_handle_t of, const void* address) {
    ze_memory_allocation_properties_t properties{ZE_STRUCTURE_TYPE_MEMORY_ALLOCATION_PROPERTIES};
    return m_Driver.zeMemGetAllocProperties(of, address, &properties, nullptr) == ZE_RESULT_SUCCESS
               ? properties.type
               : ZE_MEMORY_TYPE_UNKNOWN;
  };
  // The host sees what a copy writes to memory that is not of the device.
  if (read.Destination == 0 || type(context, replayed(read.Destination)) == ZE_MEMORY_TYPE_DEVICE) {
    return;
  }
  auto reads = std::make_shared<Reads>();
  reads->Context = context;
  reads->List = list;
  reads->Signal = signal;
  Entry entry;
  entry.Head = "- {Kind: Read, Key: " + std::to_string(command.m_Key);
  entry.Tail = std::string(", Command: ") + command.GetName() + ", Object: ";
  entry.Copy = NO_COPY;
  entry.RawName = "R" + std::to_string(command.m_Key);
  if (read.Image) {
    entry.Tail += "O" + std::to_string(*read.Image);
    DescribeImage(*read.Image, read.Region ? &*read.Region : nullptr, entry, *reads);
    if (entry.Skipped == nullptr && entry.Copy == NO_COPY) {
      return;
    }
  } else {
    const size_t bytes = read.Rows.RowBytes * read.Rows.Rows * read.Rows.Slices;
    if (bytes == 0 || read.Source == 0) {
      return;
    }
    const ze_context_handle_t sourceContext =
        read.SourceContext != nullptr ? read.SourceContext : context;
    const uint8_t* source = replayed(read.Source + read.Offset);
    entry.Type = TypeName(type(sourceContext, source));
    // A copy from memory of the host that Level Zero does not know reads nothing of the device.
    if (entry.Type == nullptr) {
      return;
    }
    void* base = nullptr;
    size_t size = 0;
    entry.Error = m_Driver.zeMemGetAddressRange(sourceContext, source, &base, &size);
    if (entry.Error != ZE_RESULT_SUCCESS || base == nullptr) {
      entry.Tail += Hex(read.Source);
    } else {
      const uint64_t offset = source - static_cast<const uint8_t*>(base);
      entry.Tail += Hex(read.Source + read.Offset - offset) + ", Offset: " + std::to_string(offset);
      if (sourceContext != context) {
        entry.Skipped = SKIPPED_OTHER_CONTEXT;
      } else {
        const Layout& rows = read.Rows;
        const size_t span =
            rows.RowBytes + (rows.Rows - 1) * rows.RowPitch + (rows.Slices - 1) * rows.SlicePitch;
        // Copied with the rest of the words around them, as far as the allocation has them,
        // as the player translates whole words and the bytes may hold parts of addresses.
        Layout staged = rows;
        const uintptr_t first = reinterpret_cast<uintptr_t>(source);
        staged.First = static_cast<size_t>(std::min<uint64_t>(offset, first % sizeof(uint64_t)));
        const size_t whole = std::min<size_t>(size - (offset - staged.First),
                                              staged.First + span + ToWordEnd(first + span));
        entry.Copy = 0;
        reads->Copies.push_back(
            {base, source - staged.First, std::max(staged.First + span, whole), staged});
      }
    }
  }
  reads->Entries.push_back(std::move(entry));
  AppendReads(std::move(reads), known->second, waited);
}

void DumpLayer::DescribeImage(GITSKey key,
                              const ze_image_region_t* region,
                              Entry& entry,
                              Reads& reads) {
  const auto image = m_Images.find(key);
  if (image == m_Images.end()) {
    entry.Skipped = SKIPPED_UNKNOWN_IMAGE;
    return;
  }
  const size_t bytes = ImageHostBytes(image->second.Desc, region, 0, 0);
  if (bytes == UNKNOWN_IMAGE_BYTES) {
    entry.Skipped = SKIPPED_IMAGE_FORMAT;
    return;
  }
  if (bytes == 0) {
    return;
  }
  entry.Type = "Image";
  const ze_image_handle_t handle = image->second.Handle;
  const auto copy = std::find_if(reads.Copies.begin(), reads.Copies.end(),
                                 [handle](const Copy& c) { return c.Image == handle; });
  entry.Copy = static_cast<size_t>(copy - reads.Copies.begin());
  if (copy == reads.Copies.end()) {
    Copy added;
    added.Size = bytes;
    added.Rows.RowBytes = bytes;
    added.Image = handle;
    if (region != nullptr) {
      added.Region = *region;
    }
    reads.Copies.push_back(added);
  }
}

void DumpLayer::ImageCreated(ze_result_t result,
                             const StructArrayArgument<ze_image_desc_t>& desc,
                             const HandleArrayArgument<ze_image_handle_t>& image) {
  if (result != ZE_RESULT_SUCCESS || desc.Value.empty() || image.Value.empty() ||
      image.Key.empty()) {
    return;
  }
  const Structure<ze_image_desc_t>& recorded = desc.Value[0];
  ze_image_desc_t kept{ZE_STRUCTURE_TYPE_IMAGE_DESC};
  kept.type = recorded.m_type.Value;
  kept.format = recorded.m_format.m_Value;
  kept.width = recorded.m_width.Value;
  kept.height = recorded.m_height.Value;
  kept.depth = recorded.m_depth.Value;
  kept.arraylevels = recorded.m_arraylevels.Value;
  const std::lock_guard lock(m_Mutex);
  m_Images[image.Key[0]] = {image.Value[0], kept};
}

void DumpLayer::Post(zeImageCreateCommand& command) {
  ImageCreated(command.m_Return.Value, command.m_desc, command.m_phImage);
  Post(static_cast<Command&>(command));
}

void DumpLayer::Post(zeImageViewCreateExtCommand& command) {
  ImageCreated(command.m_Return.Value, command.m_desc, command.m_phImageView);
  Post(static_cast<Command&>(command));
}

void DumpLayer::Post(zeImageViewCreateExpCommand& command) {
  ImageCreated(command.m_Return.Value, command.m_desc, command.m_phImageView);
  Post(static_cast<Command&>(command));
}

void DumpLayer::Pre(zeImageDestroyCommand& command) {
  const ze_image_handle_t image = command.m_hImage.Value;
  const std::lock_guard lock(m_Mutex);
  WaitForReadsLocked(
      [image](const Reads& reads) {
        return std::any_of(reads.Copies.begin(), reads.Copies.end(),
                           [image](const Copy& copy) { return copy.Image == image; });
      },
      command.GetName());
}

void DumpLayer::Post(zeImageDestroyCommand& command) {
  if (command.m_Return.Value == ZE_RESULT_SUCCESS) {
    const std::lock_guard lock(m_Mutex);
    m_Images.erase(command.m_hImage.Key);
  }
  Post(static_cast<Command&>(command));
}

template <typename CommandT>
void DumpLayer::CopiedBytes(const CommandT& command) {
  MemoryRead read;
  read.Destination = command.m_dstptr.Value;
  read.Source = command.m_srcptr.Value;
  if constexpr (requires { command.m_hContextSrc; }) {
    read.SourceContext = command.m_hContextSrc.Value;
  }
  read.Rows.RowBytes = static_cast<size_t>(command.m_size.Value);
  Copied(command, command.m_Return.Value, command.m_hCommandList.Value,
         command.m_hSignalEvent.Value, read);
}

template <typename CommandT>
void DumpLayer::CopiedImage(const CommandT& command) {
  MemoryRead read;
  read.Destination = command.m_dstptr.Value;
  read.Image = command.m_hSrcImage.Key;
  if (!command.m_pSrcRegion.Value.empty()) {
    read.Region = command.m_pSrcRegion.Value[0].m_Value;
  }
  Copied(command, command.m_Return.Value, command.m_hCommandList.Value,
         command.m_hSignalEvent.Value, read);
}

void DumpLayer::Pre(zeCommandListAppendMemoryCopyCommand& command) {
  Copying(command, command.m_hSignalEvent.Value);
}

void DumpLayer::Post(zeCommandListAppendMemoryCopyCommand& command) {
  CopiedBytes(command);
}

void DumpLayer::Pre(zeCommandListAppendMemoryCopyWithParametersCommand& command) {
  Copying(command, command.m_hSignalEvent.Value);
}

void DumpLayer::Post(zeCommandListAppendMemoryCopyWithParametersCommand& command) {
  CopiedBytes(command);
}

void DumpLayer::Pre(zeCommandListAppendMemoryCopyRegionCommand& command) {
  Copying(command, command.m_hSignalEvent.Value);
}

void DumpLayer::Post(zeCommandListAppendMemoryCopyRegionCommand& command) {
  if (command.m_srcRegion.Value.empty()) {
    Post(static_cast<Command&>(command));
    return;
  }
  const ze_copy_region_t& region = command.m_srcRegion.Value[0].m_Value;
  MemoryRead read;
  read.Destination = command.m_dstptr.Value;
  // The first byte written, as the player may hold no memory of the destination before it.
  if (read.Destination != 0 && !command.m_dstRegion.Value.empty()) {
    read.Destination += CopyRegionHostBytes(command.m_dstRegion.Value[0].m_Value,
                                            command.m_dstPitch.Value, command.m_dstSlicePitch.Value)
                            .Offset;
  }
  read.Source = command.m_srcptr.Value;
  read.Rows.RowBytes = region.width;
  read.Rows.Rows = std::max(region.height, 1u);
  read.Rows.Slices = std::max(region.depth, 1u);
  read.Rows.RowPitch = command.m_srcPitch.Value != 0 ? command.m_srcPitch.Value : region.width;
  read.Rows.SlicePitch = command.m_srcSlicePitch.Value != 0 ? command.m_srcSlicePitch.Value
                                                            : read.Rows.RowPitch * read.Rows.Rows;
  read.Offset = region.originX + size_t{region.originY} * read.Rows.RowPitch +
                size_t{region.originZ} * read.Rows.SlicePitch;
  Copied(command, command.m_Return.Value, command.m_hCommandList.Value,
         command.m_hSignalEvent.Value, read);
}

void DumpLayer::Pre(zeCommandListAppendMemoryCopyFromContextCommand& command) {
  Copying(command, command.m_hSignalEvent.Value);
}

void DumpLayer::Post(zeCommandListAppendMemoryCopyFromContextCommand& command) {
  CopiedBytes(command);
}

void DumpLayer::Pre(zeCommandListAppendImageCopyToMemoryCommand& command) {
  Copying(command, command.m_hSignalEvent.Value);
}

void DumpLayer::Post(zeCommandListAppendImageCopyToMemoryCommand& command) {
  CopiedImage(command);
}

void DumpLayer::Pre(zeCommandListAppendImageCopyToMemoryExtCommand& command) {
  Copying(command, command.m_hSignalEvent.Value);
}

void DumpLayer::Post(zeCommandListAppendImageCopyToMemoryExtCommand& command) {
  CopiedImage(command);
}

void DumpLayer::Describe(const Command& command, const Launch& launch, Reads& reads) {
  for (size_t k = 0; k < launch.Kernels.size(); ++k) {
    const Launch::Kernel& kernel = launch.Kernels[k];
    for (const auto& [index, argument] : kernel.Arguments) {
      const std::string name =
          (launch.Kernels.size() > 1 ? std::to_string(k) + "." : "") + std::to_string(index);
      Entry entry;
      entry.Head = "- {Kind: Kernel, Key: " + std::to_string(command.m_Key) +
                   ", Launch: " + std::to_string(launch.Number);
      entry.Tail = ", Kernel: " + kernel.Name + ", Arg: " + name + ", Object: ";
      entry.Copy = NO_COPY;
      entry.RawName = "K" + std::to_string(command.m_Key) + "_A" + name;
      if (argument.IsImage) {
        entry.Tail += "O" + std::to_string(argument.Image);
        DescribeImage(argument.Image, nullptr, entry, reads);
        // Nothing is read of an image of no bytes.
        if (entry.Skipped != nullptr || entry.Copy != NO_COPY) {
          reads.Entries.push_back(std::move(entry));
        }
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
        entry.Tail += Hex(argument.Value);
        reads.Entries.push_back(std::move(entry));
        continue;
      }
      const uint64_t offset = replayed - reinterpret_cast<uintptr_t>(base);
      entry.Tail += Hex(argument.Value - offset) + ", Offset: " + std::to_string(offset);
      const auto copy = std::find_if(reads.Copies.begin(), reads.Copies.end(),
                                     [base](const Copy& c) { return c.Base == base; });
      entry.Copy = static_cast<size_t>(copy - reads.Copies.begin());
      if (copy == reads.Copies.end()) {
        reads.Copies.push_back({base, base, size, {size}});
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
        LOG_WARNING << "Dump - reads that did not complete, or that regular command lists keep, "
                       "hold "
                    << m_PendingBytes << " bytes, so allocations that do not fit in "
                    << m_Config.MaxPendingBytes << " bytes are not dumped; their entries say "
                    << "Skipped: " << SKIPPED_MEMORY_LIMIT;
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
      copy.Error =
          copy.Image != nullptr
              ? m_Driver.zeCommandListAppendImageCopyToMemory(reads.List, copy.Staging, copy.Image,
                                                              copy.Region ? &*copy.Region : nullptr,
                                                              nullptr, 0, nullptr)
              : m_Driver.zeCommandListAppendMemoryCopy(reads.List, copy.Staging, copy.Source,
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

bool DumpLayer::CapturesIntoGraph(ze_command_list_handle_t list) const {
  return m_Driver.zeCommandListIsGraphCaptureEnabledExt != nullptr &&
         m_Driver.zeCommandListIsGraphCaptureEnabledExt(list) == ZE_RESULT_QUERY_TRUE;
}

uint64_t DumpLayer::ReplayAddress(uint64_t recorded, bool orEnd) const {
  return m_Driver.ReplayAddress != nullptr ? m_Driver.ReplayAddress(recorded, orEnd) : recorded;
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

void DumpLayer::PollListLocked(std::deque<std::shared_ptr<Reads>>& queue) {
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
  for (auto& [key, queue] : m_Pending) {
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

void DumpLayer::FinishLocked(const void* key, const char* what) {
  auto queue = m_Pending.find(key);
  if (queue == m_Pending.end()) {
    return;
  }
  if (m_Driver.zeEventHostSynchronize(
          queue->second.back()->Done,
          static_cast<uint64_t>(std::chrono::nanoseconds(m_ReadWait).count())) ==
      ZE_RESULT_NOT_READY) {
    LOG_WARNING << "Dump - reads did not complete within " << m_ReadWait.count() << " ms before "
                << what << "; their entries say Skipped: " << SKIPPED_NOT_COMPLETE;
  }
  PollLocked();
  queue = m_Pending.find(key);
  if (queue != m_Pending.end()) {
    for (const auto& reads : queue->second) {
      AbandonLocked(*reads, SKIPPED_NOT_COMPLETE, ZE_RESULT_SUCCESS);
    }
    m_Pending.erase(queue);
    m_HasPending.store(!m_Pending.empty(), std::memory_order_release);
  }
}

void DumpLayer::ReleaseRecordingLocked(ze_command_list_handle_t list, const char* what) {
  const auto found = m_Recordings.find(list);
  if (found == m_Recordings.end()) {
    return;
  }
  std::shared_ptr<Recording> recording = std::move(found->second);
  m_Recordings.erase(found);
  ReleaseLocked(std::move(recording), what);
}

void DumpLayer::ReleaseLocked(std::shared_ptr<Recording> recording, const char* what) {
  // A clone still runs them.
  if (!recording || recording.use_count() != 1) {
    return;
  }
  FinishLocked(recording.get(), what);
  for (const auto& reads : recording->Commands) {
    if (!reads->Lost) {
      FreeStaging(*reads);
      ReleaseEvent(reads->Context, std::exchange(reads->Done, nullptr));
    }
  }
}

template <typename Visit>
void DumpLayer::ForEachRow(const Copy& copy, const Visit& visit) {
  auto* staging = static_cast<uint8_t*>(copy.Staging);
  for (size_t slice = 0; slice < copy.Rows.Slices; ++slice) {
    for (size_t row = 0; row < copy.Rows.Rows; ++row) {
      const size_t at = copy.Rows.First + slice * copy.Rows.SlicePitch + row * copy.Rows.RowPitch;
      visit(staging + at, at);
    }
  }
}

void DumpLayer::CompleteLocked(Reads& reads) {
  struct Result {
    uint64_t Hash{};
    bool Ambiguous{false};
  };
  std::vector<Result> results(reads.Copies.size());
  const std::unique_ptr<XXH3_state_t, decltype(&XXH3_freeState)> state(XXH3_createState(),
                                                                       &XXH3_freeState);
  for (size_t i = 0; i < reads.Copies.size(); ++i) {
    const Copy& copy = reads.Copies[i];
    if (copy.Staging == nullptr || copy.Error != ZE_RESULT_SUCCESS) {
      continue;
    }
    size_t ambiguous = 0;
    // The bytes before this were given the addresses of the stream.
    size_t translated = 0;
    XXH3_64bits_reset(state.get());
    ForEachRow(copy, [&](uint8_t* row, size_t at) {
      // The texels of an image are no addresses.
      if (m_Driver.StreamAddresses != nullptr && copy.Image == nullptr) {
        // Every word the row has bytes of is translated whole and once, as an address may go
        // on in the next row. The words between the rows are not, as they are not read.
        const uintptr_t source = reinterpret_cast<uintptr_t>(copy.Source);
        const size_t into = (source + at) % sizeof(uint64_t);
        const size_t begin = std::max(translated, at - std::min(at, into));
        const size_t end = std::min(copy.Size, at + copy.Rows.RowBytes +
                                                   ToWordEnd(source + at + copy.Rows.RowBytes));
        if (begin < end) {
          m_Driver.StreamAddresses(static_cast<uint8_t*>(copy.Staging) + begin, end - begin,
                                   source + begin, &ambiguous);
          translated = end;
        }
      }
      XXH3_64bits_update(state.get(), row, copy.Rows.RowBytes);
    });
    results[i].Ambiguous = ambiguous != 0;
    results[i].Hash = XXH3_64bits_digest(state.get());
  }
  for (const Entry& entry : reads.Entries) {
    if (entry.Skipped != nullptr) {
      WriteLocked(reads, entry, std::string(", Skipped: ") + entry.Skipped);
      continue;
    }
    const Copy* copy = entry.Copy == NO_COPY ? nullptr : &reads.Copies[entry.Copy];
    const ze_result_t error = copy != nullptr ? copy->Error : entry.Error;
    if (copy != nullptr && copy->Skipped != nullptr) {
      WriteLocked(reads, entry, std::string(", Skipped: ") + copy->Skipped);
    } else if (error != ZE_RESULT_SUCCESS || copy == nullptr) {
      WriteLocked(reads, entry,
                  std::string(", Type: ") + entry.Type +
                      ", Error: " + Hex(static_cast<uint32_t>(error)));
    } else if (results[entry.Copy].Ambiguous) {
      if (!std::exchange(m_WarnedAmbiguous, true)) {
        LOG_WARNING << "Dump - memory holds an address that is the end of one allocation and the "
                       "start of another, so what it is in the stream is not known; the entries "
                       "of such memory say Skipped: "
                    << SKIPPED_AMBIGUOUS_ADDRESS;
      }
      WriteLocked(reads, entry, std::string(", Skipped: ") + SKIPPED_AMBIGUOUS_ADDRESS);
    } else {
      const bool returned = reads.Held == nullptr || reads.Held->Returned;
      if (m_Config.RawData && !(reads.Held != nullptr && returned && !reads.Held->Written)) {
        const std::string execution =
            reads.Execution != 0 ? "_E" + std::to_string(reads.Execution) : "";
        std::string path = m_Config.Output + ".data/" + entry.RawName + execution + ".bin";
        if (!returned) {
          reads.Held->Files.push_back(path);
          path += ".held";
        }
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        ForEachRow(*copy, [&](const uint8_t* row, size_t) {
          file.write(reinterpret_cast<const char*>(row),
                     static_cast<std::streamsize>(copy->Rows.RowBytes));
        });
      }
      const size_t size = copy->Rows.RowBytes * copy->Rows.Rows * copy->Rows.Slices;
      WriteLocked(reads, entry,
                  std::string(", Type: ") + entry.Type + ", Size: " + std::to_string(size) +
                      ", Hash: " + Hex(results[entry.Copy].Hash));
    }
  }
  if (!reads.Recorded) {
    FreeStaging(reads);
    ReleaseEvent(reads.Context, std::exchange(reads.Done, nullptr));
  }
}

void DumpLayer::AbandonLocked(Reads& reads, const char* skipped, ze_result_t error) {
  for (const Entry& entry : reads.Entries) {
    const char* reason = entry.Skipped != nullptr ? entry.Skipped : skipped;
    WriteLocked(reads, entry,
                reason != nullptr ? std::string(", Skipped: ") + reason
                                  : ", Error: " + Hex(static_cast<uint32_t>(error)));
  }
  // Their memory is never freed, so it stays counted.
  reads.Lost = true;
  m_Events[reads.Context].Abandoned = true;
}

void DumpLayer::WriteSkippedLocked(Reads& reads, const char* reason) {
  for (const Entry& entry : reads.Entries) {
    WriteLocked(reads, entry,
                std::string(", Skipped: ") + (entry.Skipped != nullptr ? entry.Skipped : reason));
  }
}

void DumpLayer::WriteLocked(Reads& reads, const Entry& entry, const std::string& rest) {
  Output* held = reads.Held.get();
  if (held != nullptr && held->Returned && !held->Written) {
    return;
  }
  std::string line = entry.Head;
  if (reads.Execution != 0) {
    line += ", Execution: " + std::to_string(reads.Execution);
  }
  line += entry.Tail + rest + "}\n";
  if (held != nullptr && !held->Returned) {
    held->Lines += line;
    return;
  }
  // One line at a time, flushed: a process that is killed leaves what it dumped.
  m_File << line;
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
          return copy.Image == nullptr && reinterpret_cast<uintptr_t>(copy.Base) == address;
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
  if (command.m_Return.Value == ZE_RESULT_SUCCESS) {
    HostWaited(command.m_hEvent.Value);
  }
  if (command.m_Return.Value == ZE_RESULT_SUCCESS && m_HasPending.load(std::memory_order_acquire)) {
    const ze_event_handle_t event = command.m_hEvent.Value;
    const std::lock_guard lock(m_Mutex);
    WaitForReadsLocked([event](const Reads& reads) { return reads.Signal == event; },
                       "the host, after it waited for the command,");
  }
  Post(static_cast<Command&>(command));
}

void DumpLayer::Post(zeEventQueryStatusCommand& command) {
  if (command.m_Return.Value == ZE_RESULT_SUCCESS) {
    HostWaited(command.m_hEvent.Value);
  }
  if (command.m_Return.Value == ZE_RESULT_SUCCESS && m_HasPending.load(std::memory_order_acquire)) {
    const ze_event_handle_t event = command.m_hEvent.Value;
    const std::lock_guard lock(m_Mutex);
    WaitForReadsLocked([event](const Reads& reads) { return reads.Signal == event; },
                       "the host, after it saw that the command ended,");
  }
  Post(static_cast<Command&>(command));
}

} // namespace gits::levelzero

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "usmMemoryUpdateRunner.h"

#include "clDispatchAuto.h"
#include "extensionFunctions.h"
#include "layerAuto.h"
#include "playerManager.h"
#include "replayArguments.h"
#include "svmService.h"

#include <cstring>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace gits::opencl {

namespace {

// The events UsmWriterEventRunner holds, by the key of their UsmWriterEventCommand.
std::unordered_map<uint64_t, cl_event>& WriterEvents() {
  static std::unordered_map<uint64_t, cl_event> events;
  return events;
}

} // namespace

void UsmMemoryUpdateRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    // The events may be of different contexts, which one wait does not take. Without each of
    // them the device may still write the memory, or read it as the source of a transfer, and
    // the bytes of the host would race it.
    for (const uint64_t key : command.m_WriterEvents) {
      const auto it = WriterEvents().find(key);
      if (it == WriterEvents().end()) {
        throw std::runtime_error(
            "UsmMemoryUpdateCommand " + std::to_string(command.m_Key) +
            " waits for the commands of UsmWriterEventCommand " + std::to_string(key) +
            ", whose event the player does not hold, so it cannot write what the host wrote "
            "to unified shared memory after the device did. The stream is damaged.");
      }
      const cl_int error =
          g_DispatchTable.clWaitForEvents.load(std::memory_order_acquire)(1, &it->second);
      if (error != CL_SUCCESS) {
        throw std::runtime_error(
            "UsmMemoryUpdateCommand " + std::to_string(command.m_Key) +
            ": the wait for the commands of UsmWriterEventCommand " + std::to_string(key) +
            " failed (error " + std::to_string(error) +
            "), so what the host wrote to unified shared memory may race the device.");
      }
    }
    auto& svm = SvmService::Get();
    auto* replayed = static_cast<uint8_t*>(svm.Find(command.m_Address));
    for (auto& region : command.m_Regions) {
      auto& data = region.Data.Data;
      if (data.empty()) {
        continue;
      }
      uint8_t* destination = replayed != nullptr ? replayed + region.Offset : nullptr;
      if (destination == nullptr || svm.Find(command.m_Address + region.Offset + data.size() - 1) !=
                                        destination + data.size() - 1) {
        WarnOnce("The stream writes what the host wrote to host or shared memory of unified "
                 "shared memory or to fine-grained shared virtual memory to memory the replay "
                 "did not allocate, or beyond its end; the data is lost, and the kernels that "
                 "read it read other data.");
        continue;
      }
      TranslateAddresses("UsmMemoryUpdateCommand", data, destination);
      std::memcpy(destination, data.data(), data.size());
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

void UsmWriterEventRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  const bool holds = command.m_Released == 0;
  if (manager.ExecuteCommands() && holds) {
    if (command.m_Event.Key != 0) {
      UpdateHandle(command.m_Event);
    } else {
      UpdateHandle(command.m_Queue);
    }
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    auto& events = WriterEvents();
    if (!holds) {
      const auto it = events.find(command.m_Released);
      if (it != events.end()) {
        g_DispatchTable.clReleaseEvent.load(std::memory_order_acquire)(it->second);
        events.erase(it);
      }
    } else if (command.m_Event.Key != 0) {
      // The application releases its own reference later; without one of the player's, the
      // event would be destroyed while it is held.
      const cl_int error =
          g_DispatchTable.clRetainEvent.load(std::memory_order_acquire)(command.m_Event.Value);
      if (error != CL_SUCCESS) {
        throw std::runtime_error(
            "UsmWriterEventCommand " + std::to_string(command.m_Key) +
            ": the OpenCL driver refused a reference to the event of a command that may write "
            "host or shared memory of cl_intel_unified_shared_memory or fine-grained shared "
            "virtual memory (error " +
            std::to_string(error) +
            "), so later updates of the memory cannot wait for the command.");
      }
      events[command.m_Key] = command.m_Event.Value;
    } else {
      cl_event marker = nullptr;
      const cl_int error = g_DispatchTable.clEnqueueMarkerWithWaitList.load(
          std::memory_order_acquire)(command.m_Queue.Value, 0, nullptr, &marker);
      if (error != CL_SUCCESS) {
        throw std::runtime_error(
            "UsmWriterEventCommand " + std::to_string(command.m_Key) +
            ": the OpenCL driver refused a marker after a command that may write host or "
            "shared memory of cl_intel_unified_shared_memory (error " +
            std::to_string(error) +
            "), so later updates of the memory cannot wait for the command.");
      }
      events[command.m_Key] = marker;
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

} // namespace gits::opencl

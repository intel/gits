// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "recorderInterface.h"

#include "captureManager.h"
#include "log.h"
#include "realFunctions.h"
#include "recorderWrappers.h"

#include <windows.h>

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <string>

namespace gits::opencl {

namespace {

// Where the real functions come from. Null until the interceptor or the layer has set it.
std::atomic<RealFunctionLookup> g_RealFunctionLookup{nullptr};

// Makes this copy of the recorder library the one the OpenCL calls of the process reach.
// An interceptor and a layer configured differently can load different copies of the
// library, each with a recorder of its own, which cannot see one another. The first copy
// to ask is told so through a named object, which the process holds until it ends.
enum class ProcessClaim {
  Claimed,
  ClaimedByAnotherCopy,
  // The named object could not be created; the error is logged.
  Failed
};

ProcessClaim ClaimCallsOfProcess() {
  const std::string name = "Local\\GITS_OpenCL_recorder_" + std::to_string(GetCurrentProcessId());
  const HANDLE claim = CreateMutexA(nullptr, FALSE, name.c_str());
  const DWORD error = GetLastError();
  if (claim == nullptr) {
    LOG_ERROR << "The OpenCL recorder could not create \"" << name << "\" (error " << error
              << "), by which it tells whether another copy of the GITS "
              << "recorder library handles the OpenCL calls of this process.";
    return ProcessClaim::Failed;
  }
  if (error == ERROR_ALREADY_EXISTS) {
    // The object belongs to the copy that was first; this one has no use for its handle.
    CloseHandle(claim);
    return ProcessClaim::ClaimedByAnotherCopy;
  }
  return ProcessClaim::Claimed;
}

class Recorder final : public IRecorder {
public:
  LookupResult SetRealFunctionLookup(const char* caller,
                                     RealFunctionLookup lookup) noexcept override {
    try {
      if (caller == nullptr || lookup == nullptr) {
        LOG_ERROR << "The OpenCL recorder was given no source of real OpenCL functions, or "
                     "no name of the library that gave it.";
        return LookupResult::Refused;
      }
      const std::lock_guard lock(m_CallerMutex);
      if (g_RealFunctionLookup.load(std::memory_order_acquire) == lookup) {
        return LookupResult::Accepted;
      }
      if (!m_Caller.empty()) {
        LOG_WARNING << "The OpenCL calls of this process already reach the GITS recorder "
                    << "through the " << m_Caller << ", and the recorder keeps forwarding "
                    << "to the real OpenCL functions it has from there. It does not use "
                    << "those of the " << caller << ". Enable either the interceptor or "
                    << "the layer, not both.";
        return LookupResult::AnotherInUse;
      }
      const ProcessClaim claim = ClaimCallsOfProcess();
      if (claim == ProcessClaim::Failed) {
        return LookupResult::Refused;
      }
      if (claim == ProcessClaim::ClaimedByAnotherCopy) {
        LOG_WARNING << "The OpenCL calls of this process already reach another copy of the "
                    << "GITS recorder library. The " << caller << " of this copy was not "
                    << "accepted, so that no call is handled twice. Enable either the "
                    << "interceptor or the layer, not both.";
        return LookupResult::Refused;
      }
      m_Caller = caller;
      g_RealFunctionLookup.store(lookup, std::memory_order_release);
      LOG_INFO << "OpenCL calls reach the GITS recorder through the " << caller << ".";
      if (!RecordingEnabled()) {
        LOG_INFO << "No stream is recorded. OpenCL calls are forwarded to the real OpenCL "
                 << "functions" << (CaptureActive() ? ", through the enabled layers." : ".");
      }
      return LookupResult::Accepted;
    } catch (...) {
      return LookupResult::Refused;
    }
  }

  void* GetWrapper(const char* name) noexcept override {
    try {
      if (g_RealFunctionLookup.load(std::memory_order_acquire) == nullptr) {
        LOG_ERROR << "The OpenCL recorder was asked for its wrapper of " << name
                  << " before it was given a source of real OpenCL functions.";
        return nullptr;
      }
      return FindRecorderWrapper(name);
    } catch (...) {
      return nullptr;
    }
  }

  void LogInfo(const char* message) noexcept override {
    try {
      LOG_INFO << message;
    } catch (...) {
    }
  }

  void LogWarning(const char* message) noexcept override {
    try {
      LOG_WARNING << message;
    } catch (...) {
    }
  }

private:
  std::mutex m_CallerMutex;
  std::string m_Caller; // The caller whose lookup was accepted; empty until there is one.
};

} // namespace

void* dispatch::GetRealFunction(const char* name) {
  // Never null here: a call gets to the dispatch table through a wrapper, and the recorder
  // hands out no wrapper before the interceptor or the layer has set the lookup.
  return g_RealFunctionLookup.load(std::memory_order_acquire)(name);
}

void* FindRecorderWrapper(const char* name) {
  if (void* custom = GetCustomRecorderWrapper(name)) {
    return custom;
  }
  return GetGeneratedRecorderWrapper(name);
}

void LogCommandName(const char* name) {
  // TODO: Remove name-only call logging when the commands can be traced with their
  // arguments.
  LOG_TRACE << name;
}

[[noreturn]] void FatalRecorderError(const char* command, const char* details) noexcept {
  try {
    LOG_ERROR << "Failure in the OpenCL recorder during " << command << ": " << details;
  } catch (...) {
  }
  std::abort();
}

} // namespace gits::opencl

extern "C" gits::opencl::IRecorder* OPENCL_RECORDER_CALL GITSRecorderOpenCL() {
  static gits::opencl::Recorder recorder;
  return &recorder;
}

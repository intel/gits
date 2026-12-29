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

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <string>

namespace gits::levelzero {

namespace {

// Where the real functions come from. Null until the interceptor has set it.
std::atomic<RealFunctionLookup> g_RealFunctionLookup{nullptr};

class Recorder final : public IRecorder {
public:
  LookupResult SetRealFunctionLookup(const char* caller,
                                     RealFunctionLookup lookup) noexcept override {
    try {
      if (caller == nullptr || lookup == nullptr) {
        LOG_ERROR << "The Level Zero recorder was given no source of real Level Zero "
                     "functions, or no name of the library that gave it.";
        return LookupResult::Refused;
      }
      const std::lock_guard lock(m_CallerMutex);
      if (g_RealFunctionLookup.load(std::memory_order_acquire) == lookup) {
        return LookupResult::Accepted;
      }
      if (!m_Caller.empty()) {
        LOG_WARNING << "The Level Zero calls of this process already reach the GITS "
                    << "recorder through the " << m_Caller << ", and the recorder keeps "
                    << "forwarding to the real Level Zero functions it has from there. It "
                    << "does not use those of the " << caller << ".";
        return LookupResult::AnotherInUse;
      }
      m_Caller = caller;
      g_RealFunctionLookup.store(lookup, std::memory_order_release);
      LOG_INFO << "Level Zero calls reach the GITS recorder through the " << caller << ".";
      if (!CaptureActive()) {
        LOG_INFO << "No stream is recorded, and neither the trace nor a plugin is enabled. "
                 << "Level Zero calls are forwarded to the real Level Zero loader.";
      } else if (!RecordingEnabled()) {
        LOG_INFO << "No stream is recorded. Level Zero calls are captured for the trace and "
                 << "the plugins only.";
      }
      return LookupResult::Accepted;
    } catch (...) {
      return LookupResult::Refused;
    }
  }

  void* GetWrapper(const char* name) noexcept override {
    try {
      if (g_RealFunctionLookup.load(std::memory_order_acquire) == nullptr) {
        LOG_ERROR << "The Level Zero recorder was asked for its wrapper of " << name
                  << " before it was given a source of real Level Zero functions.";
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
  // hands out no wrapper before the interceptor has set the lookup.
  return g_RealFunctionLookup.load(std::memory_order_acquire)(name);
}

void* FindRecorderWrapper(const char* name) {
  if (void* custom = GetCustomRecorderWrapper(name)) {
    return custom;
  }
  return GetGeneratedRecorderWrapper(name);
}

[[noreturn]] void FatalRecorderError(const char* command, const char* details) noexcept {
  try {
    LOG_ERROR << "Failure in the Level Zero recorder during " << command << ": " << details;
  } catch (...) {
  }
  std::abort();
}

void RecoverFromException(const char* command) noexcept {
  if (!RecordingEnabled()) {
    return;
  }
  try {
    auto& manager = CaptureManager::Get();
    manager.UnlockSubmission();
    if (const size_t count = manager.SkipUnrecordedKeys(); count > 0) {
      LOG_WARNING << "An exception left the Level Zero recorder during " << command
                  << ". The stream skips the " << count << " command(s) it had not recorded.";
    }
  } catch (...) {
  }
}

} // namespace gits::levelzero

extern "C" gits::levelzero::IRecorder* LEVELZERO_RECORDER_CALL GITSRecorderLevelZero() {
  static gits::levelzero::Recorder recorder;
  return &recorder;
}

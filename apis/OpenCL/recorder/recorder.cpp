// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "recorderInterface.h"

#include "log.h"
#include "realFunctions.h"
#include "recorderWrappers.h"

#include <atomic>
#include <cstdlib>

namespace gits::opencl {

namespace {

// Where the real functions come from. Null until the interceptor has set it.
std::atomic<RealFunctionLookup> g_RealFunctionLookup{nullptr};

class Recorder final : public IRecorder {
public:
  bool SetRealFunctionLookup(RealFunctionLookup lookup) noexcept override {
    try {
      if (lookup == nullptr) {
        LOG_ERROR << "The OpenCL recorder was given no source of real OpenCL functions.";
        return false;
      }
      RealFunctionLookup current = nullptr;
      if (g_RealFunctionLookup.compare_exchange_strong(current, lookup,
                                                       std::memory_order_acq_rel)) {
        LOG_INFO << "The OpenCL recorder does not record a stream yet. OpenCL calls are "
                    "logged and forwarded to the real OpenCL functions.";
        return true;
      }
      if (current != lookup) {
        LOG_ERROR << "The OpenCL recorder was given a second source of real OpenCL "
                     "functions. It forwards to the functions of one source only.";
        return false;
      }
      return true;
    } catch (...) {
      return false;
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

void LogCommandName(const char* name) {
  // TODO: Remove name-only call logging when the recorder records the calls.
  LOG_TRACE << name;
}

[[noreturn]] void FatalWrapperError(const char* command, const char* details) noexcept {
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

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Routing of calls to the driver an OpenCL object belongs to, for the commands the real
// OpenCL library does not export. See clDispatchAuto.h for how the dispatch table uses it
// and codegen/command_routing.py for which object selects the driver of each command.

#pragma once

#include "clTypes.h"
#include "contextProperties.h"

#include <atomic>
#include <cstddef>

namespace gits::opencl {

// Identifies a driver: the ICD dispatch pointer every object of the driver starts with
// (cl_khr_icd). The ICD loader selects the driver of a call by the same pointer.
using DriverId = const void*;

// The driver `object` belongs to. `object` must be a valid OpenCL object.
inline DriverId GetDriverId(const void* object) noexcept {
  return *static_cast<const DriverId*>(object);
}

// The first of `count` objects in `handles`, or null if there is none.
template <typename Handle>
Handle FirstHandle(const Handle* handles, size_t count) noexcept {
  return handles != nullptr && count > 0 ? handles[0] : nullptr;
}

// The functions drivers returned for one command, by driver. Safe to use from any number
// of threads without locking: entries are only ever added, and never freed, because a
// call may be reading the list at any time.
class DriverFunctions {
public:
  DriverFunctions() = default;
  DriverFunctions(const DriverFunctions&) = delete;
  DriverFunctions& operator=(const DriverFunctions&) = delete;

  // Makes `function` the one called for objects of `driver`.
  void Set(DriverId driver, void* function);

  // The function to call for objects of `driver`, or null if none was obtained from it.
  void* Find(DriverId driver) const noexcept;

  // Records a call for an object of `driver`, from which no function was obtained.
  // Returns whether it is the first such call for the driver.
  bool NoteUnknownDriver(DriverId driver);

  // Records a call with a null object. Returns whether it is the first such call.
  bool NoteNullObject() noexcept;

private:
  struct Entry {
    DriverId Driver;
    std::atomic<void*> Function; // Null for a driver known only from a failed call.
    Entry* Next;
  };

  Entry* FindEntry(DriverId driver) const noexcept;
  // The entry of `driver`. Adds one holding `function` if there is none yet, and tells
  // through `added` whether it did.
  Entry& FindOrAddEntry(DriverId driver, void* function, bool& added);

  std::atomic<Entry*> m_Head{nullptr};
  std::atomic_flag m_NullObjectNoted;
};

struct OpenCLError {
  cl_int Code;
  const char* Name;
};

struct DriverFunctionLookup {
  void* Function; // Null if the call cannot be sent to a driver.
  cl_int Error;   // The error the call fails with in that case.
};

// Finds, among `functions`, the function of the command `command` to call for `object`.
// The lookup fails, with a log line the first time, for a null `object`, which selects no
// driver and is reported as `nullObjectError`, and for an object of a driver the function
// was not obtained from, which is reported as CL_INVALID_OPERATION. It never falls back
// to the function of another driver.
DriverFunctionLookup FindDriverFunction(const char* command,
                                        DriverFunctions& functions,
                                        const void* object,
                                        OpenCLError nullObjectError) noexcept;

// How a function obtained from the real OpenCL library for one command becomes the
// function the dispatch table calls for it.
class CommandBinding {
public:
  // Stores a function in the command's dispatch table member, unless the member already
  // holds a real function, and returns the function the member holds afterwards.
  using SlotBinder = void* (*)(void* function);

  // A command routed by the driver of an object.
  explicit CommandBinding(DriverFunctions& driverFunctions) noexcept
      : m_DriverFunctions(&driverFunctions) {}
  // A command of the OpenCL library as a whole.
  explicit CommandBinding(SlotBinder bindSlot) noexcept : m_BindSlot(bindSlot) {}

  bool IsRoutedByDriver() const noexcept {
    return m_DriverFunctions != nullptr;
  }

  // For a command routed by driver: makes `function` the one called for objects of
  // `driver`.
  void BindDriverFunction(DriverId driver, void* function) const;

  // For a command of the library as a whole: makes `function` the one called. Returns
  // false, changing nothing, if the command already calls a different function.
  bool BindLibraryFunction(void* function) const;

private:
  SlotBinder m_BindSlot = nullptr;
  DriverFunctions* m_DriverFunctions = nullptr;
};

} // namespace gits::opencl

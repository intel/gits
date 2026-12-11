// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "driverRouting.h"

#include "log.h"

#include <memory>

namespace gits::opencl {

DriverFunctions::Entry* DriverFunctions::FindEntry(DriverId driver) const noexcept {
  for (Entry* entry = m_Head.load(std::memory_order_acquire); entry != nullptr;
       entry = entry->Next) {
    if (entry->Driver == driver) {
      return entry;
    }
  }
  return nullptr;
}

DriverFunctions::Entry& DriverFunctions::FindOrAddEntry(DriverId driver,
                                                        void* function,
                                                        bool& added) {
  added = false;
  std::unique_ptr<Entry> newEntry;
  Entry* head = m_Head.load(std::memory_order_acquire);
  // The entries from `searchedFrom` on are known not to be of `driver`.
  const Entry* searchedFrom = nullptr;
  for (;;) {
    for (Entry* entry = head; entry != searchedFrom; entry = entry->Next) {
      if (entry->Driver == driver) {
        return *entry;
      }
    }
    searchedFrom = head;
    if (newEntry == nullptr) {
      newEntry.reset(new Entry{driver, function, nullptr});
    }
    newEntry->Next = head;
    // On failure `head` becomes the current head: other threads added the entries between
    // it and `searchedFrom`, and one of them may be of `driver`.
    if (m_Head.compare_exchange_weak(head, newEntry.get(), std::memory_order_release,
                                     std::memory_order_acquire)) {
      added = true;
      return *newEntry.release();
    }
  }
}

void DriverFunctions::Set(DriverId driver, void* function) {
  bool added = false;
  Entry& entry = FindOrAddEntry(driver, function, added);
  if (!added) {
    entry.Function.store(function, std::memory_order_release);
  }
}

void* DriverFunctions::Find(DriverId driver) const noexcept {
  const Entry* entry = FindEntry(driver);
  return entry != nullptr ? entry->Function.load(std::memory_order_acquire) : nullptr;
}

bool DriverFunctions::NoteUnknownDriver(DriverId driver) {
  bool added = false;
  FindOrAddEntry(driver, nullptr, added);
  return added;
}

bool DriverFunctions::NoteNullObject() noexcept {
  return !m_NullObjectNoted.test_and_set(std::memory_order_relaxed);
}

DriverFunctionLookup FindDriverFunction(const char* command,
                                        DriverFunctions& functions,
                                        const void* object,
                                        OpenCLError nullObjectError) noexcept {
  if (object == nullptr) {
    if (functions.NoteNullObject()) {
      LOG_WARNING << "OpenCL function " << command
                  << " was called with a null object, which selects no driver to send the "
                     "call to. Such calls fail with "
                  << nullObjectError.Name << ".";
    }
    return {nullptr, nullObjectError.Code};
  }

  const DriverId driver = GetDriverId(object);
  void* function = functions.Find(driver);
  if (function == nullptr) {
    if (functions.NoteUnknownDriver(driver)) {
      LOG_WARNING << "OpenCL function " << command
                  << " was called with an object of a driver (ICD dispatch table " << driver
                  << ") from which the function was not obtained through "
                     "clGetExtensionFunctionAddress or "
                     "clGetExtensionFunctionAddressForPlatform, and the OpenCL library does "
                     "not export it. Such calls fail with CL_INVALID_OPERATION.";
    }
    return {nullptr, CL_INVALID_OPERATION};
  }
  return {function, CL_SUCCESS};
}

void CommandBinding::BindDriverFunction(DriverId driver, void* function) const {
  GITS_ASSERT(m_DriverFunctions != nullptr);
  m_DriverFunctions->Set(driver, function);
}

bool CommandBinding::BindLibraryFunction(void* function) const {
  GITS_ASSERT(m_BindSlot != nullptr);
  return m_BindSlot(function) == function;
}

} // namespace gits::opencl

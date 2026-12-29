// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "unsupportedCommand.h"

#include "captureManager.h"
#include "log.h"

#include "tbb/concurrent_unordered_set.h"

#include <stdexcept>
#include <string>

namespace gits::levelzero {

void RejectUnsupportedCommand(const char* name) {
  if (RecordingEnabled() && CaptureManager::Get().RecorderAcceptsCommands()) {
    throw std::runtime_error(
        std::string("The application called a Level Zero command that GITS cannot record yet, "
                    "so the stream would replay without it: ") +
        name);
  }
}

void ReportUnsupportedCommand(const char* name, uint64_t key) {
  // Every thread of the application comes through here, so the names are kept in a set
  // that needs no lock.
  static tbb::concurrent_unordered_set<std::string> alreadyWarned;
  if (alreadyWarned.insert(name).second) {
    LOG_WARNING << "Unsupported Level Zero command, given to the trace and the plugins by name "
                   "only: "
                << name;
  }
  CaptureManager::Get().RecordUnsupportedCommand(name, key, CurrentThreadId());
}

} // namespace gits::levelzero

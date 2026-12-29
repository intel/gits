// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "externalHandleCapture.h"

#include "externalHandleService.h"

#include <stdexcept>
#include <string>

namespace gits::levelzero {

void UpdateExportKey(ExternalHandleArgument& arg, const char* command, GITSKey commandKey) {
  if (arg.ByName) {
    throw std::runtime_error(std::string("Level Zero: ") + command +
                             " succeeded with an object the application named, which GITS "
                             "cannot replay. GITS replays only handles a recorded command "
                             "exported.");
  }
  arg.ExportKey = 0;
  if (!arg.HasValue) {
    return;
  }
  arg.ExportKey = stream::ExternalHandleService::Get().GetRecordedExportKey(
      const_cast<void*>(arg.Value), commandKey);
  if (arg.ExportKey == 0) {
    throw std::runtime_error(
        std::string("Level Zero: ") + command +
        " succeeded with a Windows handle that no command GITS recorded exported, so a replay "
        "could not import it. Record the API that exported it, such as Vulkan, with its "
        "interceptor of GITS as well, from the start of the application.");
  }
}

} // namespace gits::levelzero

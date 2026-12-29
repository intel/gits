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

stream::ObjectId MemoryExportOwner(uint64_t rangeId) {
  if (rangeId == 0) {
    throw std::runtime_error("Level Zero: cannot identify the allocation that exported a "
                             "Windows handle. Record the application from the start.");
  }
  return stream::MakeObjectId(stream::LevelZeroObjectKind::Memory, rangeId);
}

void MemoryExportsReleased(uint64_t rangeId) {
  if (rangeId != 0) {
    stream::ExternalHandleService::Get().RemoveRecordedExports(MemoryExportOwner(rangeId));
  }
}

void CheckMemoryExport(const ze_memory_allocation_properties_t* properties) {
  const ze_external_memory_export_win32_handle_t* exported =
      FindWin32HandleExport(properties->pNext);
  if (exported == nullptr || exported->handle == nullptr) {
    return;
  }
  // The stream holds what the host wrote to such memory only where a Level Zero command uses
  // it. A consumer in another API reads it between those commands, so its writes would be
  // missing.
  if (properties->type == ZE_MEMORY_TYPE_HOST || properties->type == ZE_MEMORY_TYPE_SHARED) {
    throw std::runtime_error(
        "Level Zero: the application exported a Windows handle of host or shared memory. GITS "
        "cannot capture what the host writes to it for a consumer in another API. Export "
        "device memory instead.");
  }
}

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

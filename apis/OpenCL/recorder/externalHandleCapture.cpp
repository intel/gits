// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "handleArgumentUpdaters.h"

#include "externalHandleService.h"

#include <iomanip>
#include <sstream>
#include <string>

namespace gits::opencl {

GITSKey RecordedExportKey(uint64_t handle, uint64_t commandKey) {
  return stream::ExternalHandleService::Get().GetRecordedExportKey(
      reinterpret_cast<void*>(static_cast<uintptr_t>(handle)), commandKey);
}

void RefuseUnexportedHandle(const char* command, const char* name, uint64_t property) {
  std::string reason;
  if (property == 0) {
    reason = std::string(command) + " succeeded with a Windows handle (" + name +
             ") that no command GITS recorded exported, so a replay could not import it. Record "
             "the API that exported it, such as Vulkan, with its interceptor of GITS as well, "
             "from the start of the application.";
  } else {
    std::ostringstream text;
    text << command << " succeeded with a handle of the property 0x" << std::hex << property << " ("
         << name
         << "), which a stream cannot hold. GITS records only opaque NT and KMT handles that "
            "a recorded command exported.";
    reason = text.str();
  }
  RefuseForStream(command, reason, "is given to the trace and plugins as usual");
}

void RecordExportedHandle(const HandleArgument<cl_semaphore_khr>& semaphore,
                          cl_external_semaphore_handle_type_khr type,
                          const ExportedHandleArgument& handle,
                          uint64_t commandKey) {
  void* const exported = handle.GetHandle();
  if (semaphore.Key == 0 || exported == nullptr ||
      (type != CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR &&
       type != CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT_KHR)) {
    return;
  }
  stream::ExternalHandleService::Get().AddRecordedExport(
      stream::MakeObjectId(stream::OpenCLObjectKind::Semaphore, semaphore.Key), commandKey,
      exported, type == CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR);
}

void ExportedHandlesReleased(GITSKey semaphore) {
  stream::ExternalHandleService::Get().RemoveRecordedExports(
      stream::MakeObjectId(stream::OpenCLObjectKind::Semaphore, semaphore));
}

} // namespace gits::opencl

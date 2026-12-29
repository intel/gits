// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "externalHandleCapture.h"

#include "externalHandleService.h"
#include "usmMemoryCapture.h"
#include "zeDispatchAuto.h"

#include <stdexcept>

namespace gits::levelzero {

namespace {

stream::ObjectId ImageExportOwner(GITSKey image) {
  return stream::MakeObjectId(stream::LevelZeroObjectKind::Image, image);
}

void RecordExport(const ze_external_memory_export_win32_handle_t* exported,
                  const stream::ObjectId& owner,
                  GITSKey commandKey) {
  if (exported == nullptr || exported->handle == nullptr) {
    return;
  }
  stream::ExternalHandleService::Get().AddRecordedExport(owner, commandKey, exported->handle,
                                                         IsNtHandleExport(exported->flags));
}

} // namespace

void RecordMemoryExports(const ze_memory_allocation_properties_t* properties,
                         ze_context_handle_t context,
                         const void* address,
                         GITSKey commandKey) {
  CheckMemoryExport(properties);
  const ze_external_memory_export_win32_handle_t* exported =
      FindWin32HandleExport(properties->pNext);
  if (exported == nullptr || exported->handle == nullptr) {
    return;
  }
  void* base = nullptr;
  if (g_DispatchTable.zeMemGetAddressRange.load(std::memory_order_acquire)(
          context, address, &base, nullptr) != ZE_RESULT_SUCCESS ||
      base == nullptr) {
    throw std::runtime_error("Could not get the address of memory from which the application "
                             "exported a Windows handle through Level Zero.");
  }
  RecordExport(exported, MemoryExportOwner(UsmRangeId(base)), commandKey);
}

void RecordImageExports(const ze_image_allocation_ext_properties_t* properties,
                        GITSKey image,
                        GITSKey commandKey) {
  RecordExport(FindWin32HandleExport(properties->pNext), ImageExportOwner(image), commandKey);
}

void ImageExportsReleased(GITSKey image) {
  stream::ExternalHandleService::Get().RemoveRecordedExports(ImageExportOwner(image));
}

} // namespace gits::levelzero

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "replayArguments.h"

#include "allocationMapService.h"
#include "externalHandleService.h"
#include "zeDispatchAuto.h"

#include <stdexcept>
#include <string>

namespace gits::levelzero {

namespace {

void KeepExport(const ze_external_memory_export_win32_handle_t* exported,
                const stream::ObjectId& owner,
                GITSKey commandKey) {
  if (exported == nullptr || exported->handle == nullptr) {
    return;
  }
  stream::ExternalHandleService::Get().AddReplayedExport(owner, commandKey, exported->handle,
                                                         IsNtHandleExport(exported->flags));
}

stream::ObjectId MemoryOwner(uint64_t recordedBase) {
  return stream::MakeObjectId(stream::LevelZeroObjectKind::Memory, recordedBase);
}

stream::ObjectId ImageOwner(GITSKey image) {
  return stream::MakeObjectId(stream::LevelZeroObjectKind::Image, image);
}

} // namespace

const void* ResolveFillPattern(ArgumentResolver& resolver,
                               const MemoryArgument& destination,
                               const ArrayArgument<uint8_t>& pattern) {
  if (!pattern.HasValue) {
    return nullptr;
  }
  const size_t size = pattern.Data.size();
  if (size == 0) {
    return resolver.Allocate<uint8_t>(0);
  }
  const auto& service = AllocationMapService::Get();
  if (size < sizeof(uint64_t) || destination.Value == 0 || !service.TranslatesStoredAddresses()) {
    return pattern.Data.data();
  }
  auto* replay = ResolveOutput(resolver, pattern, size);
  service.TranslateStoredAddresses(destination.Value, replay, size);
  return replay;
}

void KeepMemoryExports(const ze_memory_allocation_properties_t* properties,
                       ze_context_handle_t context,
                       const MemoryArgument& recorded,
                       const void* replayed,
                       GITSKey commandKey) {
  const ze_external_memory_export_win32_handle_t* exported =
      FindWin32HandleExport(properties->pNext);
  if (exported == nullptr || exported->handle == nullptr) {
    return;
  }
  void* base = nullptr;
  if (g_DispatchTable.zeMemGetAddressRange.load(std::memory_order_acquire)(
          context, replayed, &base, nullptr) != ZE_RESULT_SUCCESS ||
      base == nullptr) {
    throw std::runtime_error("Could not get the address of memory from which the stream exports "
                             "a Windows handle through Level Zero.");
  }
  const uint64_t offset = reinterpret_cast<uintptr_t>(replayed) - reinterpret_cast<uintptr_t>(base);
  KeepExport(exported, MemoryOwner(recorded.Value - offset), commandKey);
}

void KeepImageExports(const ze_image_allocation_ext_properties_t* properties,
                      GITSKey image,
                      GITSKey commandKey) {
  KeepExport(FindWin32HandleExport(properties->pNext), ImageOwner(image), commandKey);
}

void MemoryExportsReleased(const MemoryArgument& recorded) {
  stream::ExternalHandleService::Get().RemoveReplayedExports(MemoryOwner(recorded.Value));
}

void ImageExportsReleased(GITSKey image) {
  stream::ExternalHandleService::Get().RemoveReplayedExports(ImageOwner(image));
}

void* ReplayedExport(uint64_t exportKey) {
  void* const handle = stream::ExternalHandleService::Get().GetReplayedExport(exportKey);
  if (handle == nullptr) {
    throw std::runtime_error("The stream passes Level Zero a Windows handle that the command " +
                             std::to_string(exportKey) +
                             " exported, and that command exported no handle in the replay.");
  }
  return handle;
}

} // namespace gits::levelzero

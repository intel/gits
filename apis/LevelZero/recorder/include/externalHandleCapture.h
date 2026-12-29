// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "crossApiObjects.h"

#include <typeindex>

// The Windows handles that Level Zero imports from other APIs, such as Vulkan, which a stream
// holds as the keys of the commands that exported them, and those it exports for other APIs to
// import (see externalHandleService.h).

namespace gits::levelzero {

// Fails if `properties`, which a command that succeeded filled in, export a Windows handle of
// host or shared memory: the stream would lack what the host writes to it for a consumer in
// another API. Memory of the device is fine, since the host cannot write it.
void CheckMemoryExport(const ze_memory_allocation_properties_t* properties);
// Keeps the Windows handle that the command with the key `commandKey` exported from the memory
// at `address` of `context`, through the chain of `properties`, for the recorders of other APIs
// until the memory is freed (MemoryExportsReleased).
void RecordMemoryExports(const ze_memory_allocation_properties_t* properties,
                         ze_context_handle_t context,
                         const void* address,
                         GITSKey commandKey);
// The same for the image `image`, until it is destroyed (ImageExportsReleased).
void RecordImageExports(const ze_image_allocation_ext_properties_t* properties,
                        GITSKey image,
                        GITSKey commandKey);
// The address may already name a new allocation when the free returns. `rangeId` is the
// recorder's identity of the allocation, taken before the call (see UsmAllocation).
stream::ObjectId MemoryExportOwner(uint64_t rangeId);
void MemoryExportsReleased(uint64_t rangeId);
void ImageExportsReleased(GITSKey image);

// Gives `arg` the key of the command that exported its handle, which precedes the command
// `command` with the key `commandKey` that imports it. Refuses a handle that no recorded command
// exported, and an object the application named, which a replay could not import.
void UpdateExportKey(ExternalHandleArgument& arg, const char* command, GITSKey commandKey);

class ExportKeyVisitor : public HandleVisitor {
public:
  ExportKeyVisitor(const char* command, GITSKey commandKey)
      : m_Command(command), m_CommandKey(commandKey) {}

  void Visit(std::type_index /*type*/, const void* /*handle*/, GITSKey& /*key*/) override {}

  void Visit(ExternalHandleArgument& arg) override {
    UpdateExportKey(arg, m_Command, m_CommandKey);
  }

private:
  const char* m_Command;
  GITSKey m_CommandKey;
};

// UpdateExportKey for each Windows handle `arg` holds, in structures, arrays and chains. The
// wrappers call it once the import succeeded: a failed one is replayed without a handle.
template <typename ArgumentT>
void UpdateExportKeys(const char* command, ArgumentT& arg, GITSKey commandKey) {
  ExportKeyVisitor visitor(command, commandKey);
  VisitHandles(visitor, arg);
}

} // namespace gits::levelzero

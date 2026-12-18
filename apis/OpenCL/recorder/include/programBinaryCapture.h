// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "handleMapService.h"
#include "programBinaryQuery.h"
#include "programBinaryService.h"

#include <algorithm>
#include <cstddef>
#include <vector>

namespace gits::opencl {

// A program without a key, a null one or one the recorder gives no key (see HasKeys in
// handleArgumentUpdaters.h), has no binaries in ProgramBinaryService.

// Before a query of `program` for `name`: the generation of its binaries for
// ProgramBinariesQueried.
inline uint64_t ProgramBinariesGeneration(const HandleArgument<cl_program>& program,
                                          cl_program_info name) {
  return name == CL_PROGRAM_BINARIES && program.Key != 0
             ? ProgramBinaryService::Get().Generation(program.Key)
             : 0;
}

// After a query of `program` that succeeded: the binaries the driver wrote to `value`, which
// holds `size` bytes, for CL_PROGRAM_BINARIES (see ProgramBinaryService), which had the
// generation `generation` before the query. The driver is asked for their sizes and for the
// devices of the program, of which a device without a key, or all if the driver does not
// answer, is not known.
inline void ProgramBinariesQueried(const HandleArgument<cl_program>& program,
                                   uint64_t generation,
                                   cl_program_info name,
                                   size_t size,
                                   const void* value) {
  std::vector<size_t> sizes;
  if (name != CL_PROGRAM_BINARIES || value == nullptr || program.Key == 0 ||
      !QueryProgramBinarySizes(program.Value, sizes)) {
    return;
  }
  std::vector<cl_device_id> devices;
  std::vector<GITSKey> deviceKeys;
  if (QueryProgramDevices(program.Value, devices)) {
    for (const cl_device_id device : devices) {
      deviceKeys.push_back(HandleMapService::Get().TryGetKey(device));
    }
  }
  const size_t count = std::min(sizes.size(), size / sizeof(unsigned char*));
  ProgramBinaryService::Get().Queried(program.Key, generation, deviceKeys,
                                      static_cast<const unsigned char* const*>(value), sizes.data(),
                                      count);
}

// Before a build or a compilation of `program`, which may change its binaries.
inline void ProgramBinariesBuilding(const HandleArgument<cl_program>& program) {
  if (program.Key != 0) {
    ProgramBinaryService::Get().BuildStarted(program.Key);
  }
}

// After the build or compilation of `program`, which returned `result` (see
// BuildChangesProgram).
inline void ProgramBinariesBuilt(const HandleArgument<cl_program>& program, cl_int result) {
  if (program.Key != 0) {
    ProgramBinaryService::Get().BuildEnded(program.Key, BuildChangesProgram(result));
  }
}

} // namespace gits::opencl

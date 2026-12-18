// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "rootArguments.h"

#include <climits>

namespace gits {
namespace DirectX {

unsigned GetDescriptorRangeOffset(const D3D12_ROOT_PARAMETER1& rootParameter, unsigned rangeIndex) {
  unsigned offset = 0;
  for (unsigned i = 0; i <= rangeIndex && i < rootParameter.DescriptorTable.NumDescriptorRanges;
       ++i) {
    const D3D12_DESCRIPTOR_RANGE1& range = rootParameter.DescriptorTable.pDescriptorRanges[i];
    if (range.OffsetInDescriptorsFromTableStart != D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND) {
      offset = range.OffsetInDescriptorsFromTableStart;
    }
    if (i < rangeIndex && range.NumDescriptors != UINT_MAX) {
      offset += range.NumDescriptors;
    }
  }
  return offset;
}

bool SetsRootArguments(const D3D12_COMMAND_SIGNATURE_DESC& commandSignature) {
  for (unsigned i = 0; i < commandSignature.NumArgumentDescs; ++i) {
    switch (commandSignature.pArgumentDescs[i].Type) {
    case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT:
    case D3D12_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT:
    case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
    case D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
    case D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
      return true;
    default:
      break;
    }
  }
  return false;
}

} // namespace DirectX
} // namespace gits

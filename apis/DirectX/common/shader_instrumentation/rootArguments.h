// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <d3d12.h>

namespace gits {
namespace DirectX {

// Root arguments a command is recorded with. Instrumented shaders run with a root signature that
// binds the buffer they record into, which loses the root arguments, so they are set again.
class RootArguments {
public:
  virtual ~RootArguments() = default;

  // Returns false if no descriptor table is set for the root parameter
  virtual bool GetDescriptorTable(unsigned parameterIndex,
                                  ObjectKey& descriptorHeapKey,
                                  unsigned& descriptorHeapIndex) const = 0;
  // Sets the root arguments again, they are lost once another root signature is set
  virtual void Apply(ID3D12GraphicsCommandList* commandList, bool compute) const = 0;

protected:
  RootArguments() = default;
  RootArguments(const RootArguments&) = default;
  RootArguments& operator=(const RootArguments&) = default;
};

// Offset of the range from the start of the descriptor table
unsigned GetDescriptorRangeOffset(const D3D12_ROOT_PARAMETER1& rootParameter, unsigned rangeIndex);

// Tells if the arguments of ExecuteIndirect set root arguments, which ties the command signature
// to a root signature
bool SetsRootArguments(const D3D12_COMMAND_SIGNATURE_DESC& commandSignature);

} // namespace DirectX
} // namespace gits

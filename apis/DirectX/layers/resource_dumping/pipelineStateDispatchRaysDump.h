// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "command.h"
#include "pipelineBindingState.h"
#include "shaderReflection.h"
#include "stateObjectTracker.h"
#include "capturePlayerGpuAddressService.h"
#include "capturePlayerDescriptorHandleService.h"

#include <atomic>
#include <fstream>
#include <memory>
#include <unordered_map>
#include <vector>

namespace gits {
namespace DirectX {

// Content of a shader table read back from the GPU. Filled by the dumping thread, Data is valid
// only when Ready is set.
struct ShaderTableContent {
  std::atomic<bool> Ready{};
  std::vector<uint8_t> Data;
};

struct ShaderTable {
  // Address from the stream
  D3D12_GPU_VIRTUAL_ADDRESS StartAddress{};
  ObjectKey BufferKey{};
  UINT64 BufferOffset{};
  UINT64 SizeInBytes{};
  UINT64 StrideInBytes{};
  // Empty if the buffer could not be read back.
  std::shared_ptr<ShaderTableContent> Content;
};

struct DispatchRaysState {
  CommandKey Key{};
  UINT Width{};
  UINT Height{};
  UINT Depth{};
  ShaderTable RayGenerationShaderRecord;
  ShaderTable MissShaderTable;
  ShaderTable HitGroupTable;
  ShaderTable CallableShaderTable;
  // Not set if the rays are dispatched by ExecuteIndirect and the stream does not hold the
  // arguments of the command.
  bool ShaderTablesAvailable{true};
  // Shader records hold values from the stream, which these translate.
  CapturePlayerGpuAddressService* GpuAddressService{};
  CapturePlayerDescriptorHandleService* DescriptorHandleService{};
  const StateObjectTracker* StateObjects{};
  const std::unordered_map<ObjectKey, D3D12_ROOT_SIGNATURE_DESC2*>* RootSignatures{};
};

void DumpDispatchRays(std::ofstream& stream, const DispatchRaysState& state);

// stateObject - the state object the rays are dispatched with, null if it is not known
// usedBindings - if set only local root arguments referenced by shaders are dumped
// accesses - descriptors accessed by the shaders, if recorded. Accesses through local root
// arguments are recorded for all the shader records together.
void DumpShaderTables(std::ofstream& stream,
                      const DispatchRaysState& state,
                      const StateObjectTracker::StateObject* stateObject,
                      PipelineBindingState& bindingState,
                      const PipelineShaderBindings* usedBindings,
                      const ShaderAccesses* accesses = nullptr);

} // namespace DirectX
} // namespace gits

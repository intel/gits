// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${header}

#pragma once

#include "layerAuto.h"
#include "commandListRecordingService.h"

namespace gits {
namespace DirectX {

// Passes every command that records into a command list, and every command list creation, to a
// CommandListRecordingService. Must be the first pre layer, so it sees the commands as they are in
// the stream.
class CommandListRecordingLayer : public Layer {
public:
  explicit CommandListRecordingLayer(CommandListRecordingService& service)
      : Layer("CommandListRecording"), m_Service(service) {}

  void Pre(FrameEndCommand& c) override;
  void Pre(ID3D12DeviceCreateCommandListCommand& c) override;
  %for interface in interfaces:
  %if interface.name.startswith('ID3D12GraphicsCommandList'):
  %for function in interface.functions:
  void Pre(${interface.name}${function.name}Command& c) override;
  %endfor
  %endif
  %endfor
  void Pre(xessD3D12ExecuteCommand& c) override;
  void Pre(IDMLCommandRecorderRecordDispatchCommand& c) override;
  void Pre(NvAPI_D3D12_BuildRaytracingAccelerationStructureExCommand& c) override;
  void Pre(NvAPI_D3D12_BuildRaytracingOpacityMicromapArrayCommand& c) override;
  void Pre(NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperationCommand& c) override;
  void Pre(NvAPI_D3D12_BuildRaytracingPartitionedTlasIndirectCommand& c) override;

private:
  CommandListRecordingService& m_Service;
};

} // namespace DirectX
} // namespace gits

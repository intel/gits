// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${header}

#include "commandListRecordingLayerAuto.h"

namespace gits {
namespace DirectX {

void CommandListRecordingLayer::Pre(FrameEndCommand& c) {
  m_Service.OnFrameEnd();
}

void CommandListRecordingLayer::Pre(ID3D12DeviceCreateCommandListCommand& c) {
  m_Service.OnCreateCommandList(c);
}

%for interface in interfaces:
%if interface.name.startswith('ID3D12GraphicsCommandList'):
%for function in interface.functions:
void CommandListRecordingLayer::Pre(${interface.name}${function.name}Command& c) {
  m_Service.OnCommand(c.m_Object.Key, c);
}

%endfor
%endif
%endfor
void CommandListRecordingLayer::Pre(xessD3D12ExecuteCommand& c) {
  m_Service.OnCommand(c.m_pCommandList.Key, c);
}

void CommandListRecordingLayer::Pre(IDMLCommandRecorderRecordDispatchCommand& c) {
  m_Service.OnCommand(c.m_commandList.Key, c);
}

void CommandListRecordingLayer::Pre(NvAPI_D3D12_BuildRaytracingAccelerationStructureExCommand& c) {
  m_Service.OnCommand(c.m_pCommandList.Key, c);
}

void CommandListRecordingLayer::Pre(NvAPI_D3D12_BuildRaytracingOpacityMicromapArrayCommand& c) {
  m_Service.OnCommand(c.m_pCommandList.Key, c);
}

void CommandListRecordingLayer::Pre(
    NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperationCommand& c) {
  m_Service.OnCommand(c.m_pCommandList.Key, c);
}

void CommandListRecordingLayer::Pre(
    NvAPI_D3D12_BuildRaytracingPartitionedTlasIndirectCommand& c) {
  m_Service.OnCommand(c.m_pCommandList.Key, c);
}

} // namespace DirectX
} // namespace gits

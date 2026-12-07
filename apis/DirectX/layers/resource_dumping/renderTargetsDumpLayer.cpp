// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "renderTargetsDumpLayer.h"
#include "arguments.h"
#include "keyUtils.h"
#include "gits.h"
#include "log.h"
#include "configurationLib.h"
#include "yaml-cpp/yaml.h"

#include <fstream>
#include <d3dx12.h>
#include <wrl/client.h>

namespace gits {
namespace DirectX {

RenderTargetsDumpLayer::RenderTargetsDumpLayer()
    : Layer("RenderTargetsDump"),
      m_ResourceDump(Configurator::Get().directx.features.renderTargetsDump.format),
      m_FrameRange(Configurator::Get().directx.features.renderTargetsDump.frames),
      m_DrawRange(Configurator::Get().directx.features.renderTargetsDump.draws),
      m_DryRun(Configurator::Get().directx.features.renderTargetsDump.dryRun) {

  auto& dumpPath = Configurator::Get().common.player.outputDir.empty()
                       ? Configurator::Get().common.player.streamDir / "render_targets"
                       : Configurator::Get().common.player.outputDir;
  if (!dumpPath.empty() && !std::filesystem::exists(dumpPath)) {
    std::filesystem::create_directory(dumpPath);
  }
  m_DumpPath = dumpPath;
}

RenderTargetsDumpLayer::~RenderTargetsDumpLayer() {
  try {
    if (m_DryRun) {
      YAML::Node output;
      output["DrawsWithTextureByFrame"] = YAML::Node();
      for (const auto& [frame, dispatchNumbers] : m_DryRunInfo.DrawsWithTextureByFrame) {
        for (unsigned dispatchNumber : dispatchNumbers) {
          output["DrawsWithTextureByFrame"][frame].push_back(dispatchNumber);
        }
        output["DrawsWithTextureByFrame"][frame].SetStyle(YAML::EmitterStyle::Flow);
      }
      std::ofstream file(std::filesystem::path(m_DumpPath) / "RenderTargetsDumpDryRun.yaml");
      file << output;
    }
  } catch (const std::exception&) {
    topmost_exception_handler("RenderTargetsDumpLayer::~RenderTargetsDumpLayer");
  }
}

void RenderTargetsDumpLayer::Post(StateRestoreBeginCommand& c) {
  m_CurrentFrame = 0;
}
void RenderTargetsDumpLayer::Post(StateRestoreEndCommand& c) {
  m_DrawCount = 0;
  m_ExecuteCount = 0;
  m_CurrentFrame = 1;
}

void RenderTargetsDumpLayer::Post(ID3D12DeviceCreateRenderTargetViewCommand& c) {
  RenderTarget renderTarget{};
  renderTarget.Resource = c.m_pResource.Value;
  renderTarget.ResourceKey = c.m_pResource.Key;
  if (c.m_pDesc.Value) {
    renderTarget.IsDesc = true;
    renderTarget.Desc = *c.m_pDesc.Value;
  }

  m_RenderTargetsByDescriptorHandle[std::make_pair(c.m_DestDescriptor.InterfaceKey,
                                                   c.m_DestDescriptor.Index)] = renderTarget;
}

void RenderTargetsDumpLayer::Post(ID3D12DeviceCreateDepthStencilViewCommand& c) {
  DepthStencil depthStencil;
  depthStencil.Resource = c.m_pResource.Value;
  depthStencil.ResourceKey = c.m_pResource.Key;
  if (c.m_pDesc.Value) {
    depthStencil.IsDesc = true;
    depthStencil.Desc = *c.m_pDesc.Value;
  }

  m_DepthStencilsByDescriptorHandle[std::make_pair(c.m_DestDescriptor.InterfaceKey,
                                                   c.m_DestDescriptor.Index)] = depthStencil;
}

void RenderTargetsDumpLayer::Post(ID3D12Device15TryCreateRenderTargetViewCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  RenderTarget renderTarget{};
  renderTarget.Resource = c.m_pResource.Value;
  renderTarget.ResourceKey = c.m_pResource.Key;
  if (c.m_pDesc.Value) {
    renderTarget.IsDesc = true;
    renderTarget.Desc = *c.m_pDesc.Value;
  }

  m_RenderTargetsByDescriptorHandle[std::make_pair(c.m_DestDescriptor.InterfaceKey,
                                                   c.m_DestDescriptor.Index)] = renderTarget;
}

void RenderTargetsDumpLayer::Post(ID3D12Device15TryCreateDepthStencilViewCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  DepthStencil depthStencil;
  depthStencil.Resource = c.m_pResource.Value;
  depthStencil.ResourceKey = c.m_pResource.Key;
  if (c.m_pDesc.Value) {
    depthStencil.IsDesc = true;
    depthStencil.Desc = *c.m_pDesc.Value;
  }

  m_DepthStencilsByDescriptorHandle[std::make_pair(c.m_DestDescriptor.InterfaceKey,
                                                   c.m_DestDescriptor.Index)] = depthStencil;
}

void RenderTargetsDumpLayer::Post(ID3D12DeviceCopyDescriptorsSimpleCommand& c) {
  ObjectKey srcHeapKey = c.m_SrcDescriptorRangeStart.InterfaceKey;
  unsigned srcHeapIndex = c.m_SrcDescriptorRangeStart.Index;
  ObjectKey destHeapKey = c.m_DestDescriptorRangeStart.InterfaceKey;
  unsigned destHeapIndex = c.m_DestDescriptorRangeStart.Index;

  for (unsigned i = 0; i < c.m_NumDescriptors.Value; ++i) {
    CopyDescriptors(m_RenderTargetsByDescriptorHandle, srcHeapKey, srcHeapIndex, destHeapKey,
                    destHeapIndex);
    CopyDescriptors(m_DepthStencilsByDescriptorHandle, srcHeapKey, srcHeapIndex, destHeapKey,
                    destHeapIndex);
    ++srcHeapIndex;
    ++destHeapIndex;
  }
}

void RenderTargetsDumpLayer::Post(ID3D12DeviceCopyDescriptorsCommand& c) {
  if (!c.m_NumDestDescriptorRanges.Value || !c.m_NumSrcDescriptorRanges.Value) {
    return;
  }

  unsigned destRangeIndex = 0;
  unsigned destIndex = 0;
  unsigned destRangeSize =
      c.m_pDestDescriptorRangeSizes.Value ? c.m_pDestDescriptorRangeSizes.Value[destRangeIndex] : 1;
  ObjectKey destHeapKey = c.m_pDestDescriptorRangeStarts.InterfaceKeys[destRangeIndex];

  for (unsigned srcRangeIndex = 0; srcRangeIndex < c.m_NumSrcDescriptorRanges.Value;
       ++srcRangeIndex) {
    unsigned srcRangeSize =
        c.m_pSrcDescriptorRangeSizes.Value ? c.m_pSrcDescriptorRangeSizes.Value[srcRangeIndex] : 1;
    ObjectKey srcHeapKey = c.m_pSrcDescriptorRangeStarts.InterfaceKeys[srcRangeIndex];
    unsigned srcHeapIndex = c.m_pSrcDescriptorRangeStarts.Indexes[srcRangeIndex];
    for (unsigned srcIndex = 0; srcIndex < srcRangeSize; ++srcIndex, ++destIndex) {
      if (destIndex == destRangeSize) {
        destIndex = 0;
        ++destRangeIndex;
        destRangeSize = c.m_pDestDescriptorRangeSizes.Value
                            ? c.m_pDestDescriptorRangeSizes.Value[destRangeIndex]
                            : 1;
        destHeapKey = c.m_pDestDescriptorRangeStarts.InterfaceKeys[destRangeIndex];
      }
      unsigned destHeapIndex = c.m_pDestDescriptorRangeStarts.Indexes[destRangeIndex] + destIndex;

      CopyDescriptors(m_RenderTargetsByDescriptorHandle, srcHeapKey, srcHeapIndex, destHeapKey,
                      destHeapIndex);
      CopyDescriptors(m_DepthStencilsByDescriptorHandle, srcHeapKey, srcHeapIndex, destHeapKey,
                      destHeapIndex);
    }
  }
}

template <typename Descriptors>
void RenderTargetsDumpLayer::CopyDescriptors(Descriptors& descriptors,
                                             ObjectKey srcHeapKey,
                                             unsigned srcHeapIndex,
                                             ObjectKey destHeapKey,
                                             unsigned destHeapIndex) {
  auto itSrc = descriptors.find(std::make_pair(srcHeapKey, srcHeapIndex));
  if (itSrc != descriptors.end()) {
    descriptors[std::make_pair(destHeapKey, destHeapIndex)] = itSrc->second;
  } else {
    auto itDest = descriptors.find(std::make_pair(destHeapKey, destHeapIndex));
    if (itDest != descriptors.end()) {
      descriptors.erase(itDest);
    }
  }
}

void RenderTargetsDumpLayer::Post(ID3D12GraphicsCommandListOMSetRenderTargetsCommand& c) {

  auto& renderTargets = m_RenderTargetsByCommandList[c.m_Object.Key];
  renderTargets.clear();

  {
    ObjectKey heapKey{};
    unsigned heapIndex{};
    for (unsigned i = 0; i < c.m_NumRenderTargetDescriptors.Value; ++i) {
      if (i == 0 || !c.m_RTsSingleHandleToDescriptorRange.Value) {
        heapKey = c.m_pRenderTargetDescriptors.InterfaceKeys[i];
        heapIndex = c.m_pRenderTargetDescriptors.Indexes[i];
      } else {
        ++heapIndex;
      }
      if (heapKey) {
        auto it = m_RenderTargetsByDescriptorHandle.find(std::make_pair(heapKey, heapIndex));
        if (it == m_RenderTargetsByDescriptorHandle.end()) {
          LOG_ERROR << "RenderTargetsDumpLayer - cannot find rendertarget O" << heapKey << " "
                    << heapIndex;
          continue;
        }
        it->second.Slot = i;
        renderTargets.push_back(it->second);
      }
    }
  }

  m_DepthStencilByCommandList.erase(c.m_Object.Key);

  if (c.m_pDepthStencilDescriptor.Value && c.m_pDepthStencilDescriptor.InterfaceKeys[0]) {
    auto it = m_DepthStencilsByDescriptorHandle.find(std::make_pair(
        c.m_pDepthStencilDescriptor.InterfaceKeys[0], c.m_pDepthStencilDescriptor.Indexes[0]));
    if (it != m_DepthStencilsByDescriptorHandle.end()) {
      m_DepthStencilByCommandList[c.m_Object.Key] = it->second;
    } else {
      LOG_ERROR << "RenderTargetsDumpLayer - cannot find depthstencil O"
                << c.m_pDepthStencilDescriptor.InterfaceKeys[0] << " "
                << c.m_pDepthStencilDescriptor.Indexes[0];
    }
  }
}

void RenderTargetsDumpLayer::Post(ID3D12GraphicsCommandListDrawInstancedCommand& c) {
  OnDraw(c.m_Object.Value, c.m_Object.Key);
}

void RenderTargetsDumpLayer::Post(ID3D12GraphicsCommandListDrawIndexedInstancedCommand& c) {
  OnDraw(c.m_Object.Value, c.m_Object.Key);
}

void RenderTargetsDumpLayer::OnDraw(ID3D12GraphicsCommandList* commandList,
                                    ObjectKey commandListKey) {
  ++m_DrawCount;
  unsigned commandListDrawCount = ++m_DrawCountByCommandList[commandListKey];
  if (!m_FrameRange[m_CurrentFrame] || !m_DrawRange[m_DrawCount]) {
    return;
  }

  LOG_INFO << "Dumping render targets and depthstencil in frame " << m_CurrentFrame << " draw "
           << m_DrawCount;

  auto itRenderTargets = m_RenderTargetsByCommandList.find(commandListKey);
  if (itRenderTargets != m_RenderTargetsByCommandList.end()) {
    for (RenderTarget& renderTarget : itRenderTargets->second) {
      if (renderTarget.Resource) {
        if (m_DryRun) {
          m_DryRunInfo.DrawsWithTextureByFrame[m_CurrentFrame].insert(m_DrawCount);
        } else {
          DumpRenderTarget(commandList, renderTarget, m_CurrentFrame, commandListDrawCount,
                           m_DrawCount);
        }
      }
    }
  }

  auto itDepthStencil = m_DepthStencilByCommandList.find(commandListKey);
  if (itDepthStencil != m_DepthStencilByCommandList.end()) {
    if (itDepthStencil->second.Resource) {
      if (m_DryRun) {
        m_DryRunInfo.DrawsWithTextureByFrame[m_CurrentFrame].insert(m_DrawCount);
      } else {
        DumpDepthStencil(commandList, itDepthStencil->second, m_CurrentFrame, commandListDrawCount,
                         m_DrawCount);
      }
    }
  }
}

void RenderTargetsDumpLayer::DumpRenderTarget(ID3D12GraphicsCommandList* commandList,
                                              RenderTarget& renderTarget,
                                              unsigned frame,
                                              unsigned commandListDraw,
                                              unsigned frameDraw) {
  D3D12_RESOURCE_DESC desc = renderTarget.Resource->GetDesc();
  DXGI_FORMAT format = desc.Format;

  unsigned arraySize =
      desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : desc.DepthOrArraySize;
  unsigned minArrayIndex = 0;
  unsigned maxArrayIndex =
      desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 0 : desc.DepthOrArraySize - 1;
  unsigned mipLevel = 0;
  unsigned minSlice = 0;
  unsigned maxSlice =
      desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? desc.DepthOrArraySize - 1 : 0;

  if (renderTarget.IsDesc) {
    format = renderTarget.Desc.Format;
    switch (renderTarget.Desc.ViewDimension) {
    case D3D12_RTV_DIMENSION_TEXTURE1D:
      mipLevel = renderTarget.Desc.Texture1D.MipSlice;
      break;
    case D3D12_RTV_DIMENSION_TEXTURE1DARRAY:
      mipLevel = renderTarget.Desc.Texture1DArray.MipSlice;
      minArrayIndex = renderTarget.Desc.Texture1DArray.FirstArraySlice;
      maxArrayIndex = renderTarget.Desc.Texture1DArray.FirstArraySlice +
                      std::min(arraySize, renderTarget.Desc.Texture1DArray.ArraySize) - 1;
      break;
    case D3D12_RTV_DIMENSION_TEXTURE2D:
      mipLevel = renderTarget.Desc.Texture2D.MipSlice;
      break;
    case D3D12_RTV_DIMENSION_TEXTURE2DARRAY:
      mipLevel = renderTarget.Desc.Texture2DArray.MipSlice;
      minArrayIndex = renderTarget.Desc.Texture2DArray.FirstArraySlice;
      maxArrayIndex = renderTarget.Desc.Texture2DArray.FirstArraySlice +
                      std::min(arraySize, renderTarget.Desc.Texture2DArray.ArraySize) - 1;
      break;
    case D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY:
      minArrayIndex = renderTarget.Desc.Texture2DMSArray.FirstArraySlice;
      maxArrayIndex = renderTarget.Desc.Texture2DMSArray.FirstArraySlice +
                      std::min(arraySize, renderTarget.Desc.Texture2DMSArray.ArraySize) - 1;
      break;
    case D3D12_RTV_DIMENSION_TEXTURE3D:
      mipLevel = renderTarget.Desc.Texture3D.MipSlice;
      minSlice = renderTarget.Desc.Texture3D.FirstWSlice;
      if (renderTarget.Desc.Texture3D.WSize != static_cast<UINT>(-1)) {
        maxSlice = renderTarget.Desc.Texture3D.FirstWSlice + renderTarget.Desc.Texture3D.WSize - 1;
      }
      break;
    }
  }

  std::string formatName = m_ResourceDump.FormatToString(format);
  std::wstring formatNameW(formatName.begin(), formatName.end());

  Microsoft::WRL::ComPtr<ID3D12Device> device;
  HRESULT hr = renderTarget.Resource->GetDevice(IID_PPV_ARGS(&device));
  GITS_ASSERT(hr == S_OK);
  unsigned planeCount = D3D12GetFormatPlaneCount(device.Get(), format);

  for (unsigned arrayIndex = minArrayIndex; arrayIndex <= maxArrayIndex; ++arrayIndex) {
    for (unsigned planeSlice = 0; planeSlice < planeCount; ++planeSlice) {

      std::wstring dumpName = m_DumpPath + L"/draw_e_" + m_ResourceDump.m_DumpNameExecutionMarker +
                              L"_f_" + std::to_wstring(frame) + L"_d_" +
                              std::to_wstring(m_DrawCount) + L"_rt_" +
                              std::to_wstring(renderTarget.Slot) + L"_O" +
                              std::to_wstring(renderTarget.ResourceKey) + L"_" + formatNameW;
      if (planeCount > 1) {
        dumpName += L"_plane_" + std::to_wstring(planeSlice);
      }
      if (arraySize > 1) {
        dumpName += L"_array_" + std::to_wstring(arrayIndex);
      }
      if (desc.MipLevels > 1) {
        dumpName += L"_mip_" + std::to_wstring(mipLevel);
      }

      unsigned subresource =
          D3D12CalcSubresource(mipLevel, arrayIndex, planeSlice, desc.MipLevels, arraySize);
      BarrierState resourceState{};
      resourceState.State = D3D12_RESOURCE_STATE_RENDER_TARGET;
      m_ResourceDump.DumpResource(commandList, renderTarget.Resource, subresource, resourceState,
                                  dumpName, mipLevel, format, commandListDraw);
    }
  }
}

void RenderTargetsDumpLayer::DumpDepthStencil(ID3D12GraphicsCommandList* commandList,
                                              DepthStencil& depthStencil,
                                              unsigned frame,
                                              unsigned commandListDraw,
                                              unsigned frameDraw) {
  D3D12_RESOURCE_DESC desc = depthStencil.Resource->GetDesc();
  DXGI_FORMAT format = desc.Format;

  unsigned arraySize =
      desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : desc.DepthOrArraySize;
  unsigned minArrayIndex = 0;
  unsigned maxArrayIndex =
      desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 0 : desc.DepthOrArraySize - 1;
  unsigned mipLevel = 0;

  if (depthStencil.IsDesc) {
    format = depthStencil.Desc.Format;
    switch (depthStencil.Desc.ViewDimension) {
    case D3D12_DSV_DIMENSION_TEXTURE1D:
      mipLevel = depthStencil.Desc.Texture1D.MipSlice;
      break;
    case D3D12_DSV_DIMENSION_TEXTURE1DARRAY:
      mipLevel = depthStencil.Desc.Texture1DArray.MipSlice;
      minArrayIndex = depthStencil.Desc.Texture1DArray.FirstArraySlice;
      maxArrayIndex = depthStencil.Desc.Texture1DArray.FirstArraySlice +
                      std::min(arraySize, depthStencil.Desc.Texture1DArray.ArraySize) - 1;
      break;
    case D3D12_DSV_DIMENSION_TEXTURE2D:
      mipLevel = depthStencil.Desc.Texture2D.MipSlice;
      break;
    case D3D12_DSV_DIMENSION_TEXTURE2DARRAY:
      mipLevel = depthStencil.Desc.Texture2DArray.MipSlice;
      minArrayIndex = depthStencil.Desc.Texture2DArray.FirstArraySlice;
      maxArrayIndex = depthStencil.Desc.Texture2DArray.FirstArraySlice +
                      std::min(arraySize, depthStencil.Desc.Texture2DArray.ArraySize) - 1;
      break;
    case D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY:
      minArrayIndex = depthStencil.Desc.Texture2DMSArray.FirstArraySlice;
      maxArrayIndex = depthStencil.Desc.Texture2DMSArray.FirstArraySlice +
                      std::min(arraySize, depthStencil.Desc.Texture2DMSArray.ArraySize) - 1;
      break;
    }
  }

  std::string formatName = m_ResourceDump.FormatToString(format);
  std::wstring formatNameW(formatName.begin(), formatName.end());

  Microsoft::WRL::ComPtr<ID3D12Device> device;
  HRESULT hr = depthStencil.Resource->GetDevice(IID_PPV_ARGS(&device));
  GITS_ASSERT(hr == S_OK);
  unsigned planeCount = D3D12GetFormatPlaneCount(device.Get(), format);

  for (unsigned arrayIndex = minArrayIndex; arrayIndex <= maxArrayIndex; ++arrayIndex) {
    for (unsigned planeSlice = 0; planeSlice < planeCount; ++planeSlice) {

      std::wstring dumpName = m_DumpPath + L"/draw_e_" + m_ResourceDump.m_DumpNameExecutionMarker +
                              L"_f_" + std::to_wstring(frame) + L"_d_" +
                              std::to_wstring(m_DrawCount) + L"_ds_O" +
                              std::to_wstring(depthStencil.ResourceKey) + L"_" + formatNameW;
      if (planeCount > 1) {
        dumpName += L"_plane_" + std::to_wstring(planeSlice);
      }
      if (arraySize > 1) {
        dumpName += L"_array_" + std::to_wstring(arrayIndex);
      }
      if (desc.MipLevels > 1) {
        dumpName += L"_mip_" + std::to_wstring(mipLevel);
      }

      unsigned subresource =
          D3D12CalcSubresource(mipLevel, arrayIndex, planeSlice, desc.MipLevels, arraySize);
      BarrierState resourceState = m_ResourceStateTracker.GetSubresourceState(
          commandList, depthStencil.ResourceKey, subresource);
      m_ResourceDump.DumpResource(commandList, depthStencil.Resource, subresource, resourceState,
                                  dumpName, mipLevel, format, commandListDraw);
    }
  }
}

void RenderTargetsDumpLayer::Post(ID3D12CommandQueueExecuteCommandListsCommand& c) {
  for (unsigned i = 0; i < c.m_NumCommandLists.Value; ++i) {
    ObjectKey commandListKey = c.m_ppCommandLists.Keys[i];
    m_RenderTargetsByCommandList.erase(commandListKey);
    m_DepthStencilByCommandList.erase(commandListKey);
    m_DrawCountByCommandList.erase(commandListKey);
  }
  ++m_ExecuteCount;
  m_ResourceStateTracker.ExecuteCommandLists(
      reinterpret_cast<ID3D12GraphicsCommandList**>(c.m_ppCommandLists.Value),
      c.m_NumCommandLists.Value);
  m_ResourceDump.ExecuteCommandLists(c.Key, c.m_Object.Key, c.m_Object.Value,
                                     c.m_ppCommandLists.Value, c.m_NumCommandLists.Value,
                                     m_CurrentFrame, m_ExecuteCount);
}

void RenderTargetsDumpLayer::Post(ID3D12CommandQueueWaitCommand& c) {
  m_ResourceDump.CommandQueueWait(c.Key, c.m_Object.Key, c.m_pFence.Key, c.m_Value.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12CommandQueueSignalCommand& c) {
  m_ResourceDump.CommandQueueSignal(c.Key, c.m_Object.Key, c.m_pFence.Key, c.m_Value.Value);
}

void RenderTargetsDumpLayer::Post(IDStorageQueueEnqueueSignalCommand& c) {
  m_ResourceDump.DirectStorageQueueSignal(c.Key, c.m_Object.Key, c.m_fence.Key, c.m_value.Value);
}

void RenderTargetsDumpLayer::Post(IDStorageQueue3EnqueueRequestsCommand& c) {
  m_ResourceDump.DirectStorageQueueWait(c.Key, c.m_Object.Key, c.m_fence.Key, c.m_value.Value);
}

void RenderTargetsDumpLayer::Post(IDStorageQueueSubmitCommand& c) {
  m_ResourceDump.DirectStorageQueueSubmit(c.m_Object.Key);
}

void RenderTargetsDumpLayer::Post(ID3D12FenceSignalCommand& c) {
  m_ResourceDump.FenceSignal(c.Key, c.m_Object.Key, c.m_Value.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12DeviceCreateFenceCommand& c) {
  m_ResourceDump.FenceSignal(c.Key, c.m_ppFence.Key, c.m_InitialValue.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12Device3EnqueueMakeResidentCommand& c) {
  m_ResourceDump.FenceSignal(c.Key, c.m_pFenceToSignal.Key, c.m_FenceValueToSignal.Value);
}

void RenderTargetsDumpLayer::Post(IDXGISwapChainPresentCommand& c) {
  if (!(c.m_Flags.Value & DXGI_PRESENT_TEST)) {
    m_DrawCount = 0;
    m_ExecuteCount = 0;
    if (!IsStateRestoreKey(c.Key)) {
      ++m_CurrentFrame;
    }
  }
}

void RenderTargetsDumpLayer::Post(IDXGISwapChain1Present1Command& c) {
  if (!(c.m_PresentFlags.Value & DXGI_PRESENT_TEST)) {
    m_DrawCount = 0;
    m_ExecuteCount = 0;
    if (!IsStateRestoreKey(c.Key)) {
      ++m_CurrentFrame;
    }
  }
}

void RenderTargetsDumpLayer::Post(ID3D12DeviceCreateCommittedResourceCommand& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialResourceState.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12Device4CreateCommittedResource1Command& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialResourceState.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12Device8CreateCommittedResource2Command& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialResourceState.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12Device10CreateCommittedResource3Command& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialLayout.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12Device16CreateCommittedResource4Command& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialLayout.Value);
}

void RenderTargetsDumpLayer::Post(INTC_D3D12_CreateCommittedResourceCommand& c) {
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialResourceState.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12DeviceCreatePlacedResourceCommand& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialState.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12Device8CreatePlacedResource1Command& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialState.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12Device10CreatePlacedResource2Command& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialLayout.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12Device16CreatePlacedResource3Command& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialLayout.Value);
}

void RenderTargetsDumpLayer::Post(INTC_D3D12_CreatePlacedResourceCommand& c) {
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialState.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12DeviceCreateReservedResourceCommand& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialState.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12Device4CreateReservedResource1Command& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialState.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12Device10CreateReservedResource2Command& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialLayout.Value);
}

void RenderTargetsDumpLayer::Post(INTC_D3D12_CreateReservedResourceCommand& c) {
  m_ResourceStateTracker.AddResource(static_cast<ID3D12Resource*>(*c.m_ppvResource.Value),
                                     c.m_ppvResource.Key, c.m_InitialState.Value);
}

void RenderTargetsDumpLayer::Post(ID3D12GraphicsCommandListResourceBarrierCommand& c) {
  m_ResourceStateTracker.ResourceBarrier(c.m_Object.Value, c.m_pBarriers.Value,
                                         c.m_NumBarriers.Value, c.m_pBarriers.ResourceKeys.data());
}

void RenderTargetsDumpLayer::Post(ID3D12GraphicsCommandList7BarrierCommand& c) {
  m_ResourceStateTracker.ResourceBarrier(c.m_Object.Value, c.m_pBarrierGroups.Value,
                                         c.m_NumBarrierGroups.Value,
                                         c.m_pBarrierGroups.ObjectKeys.data());
}

void RenderTargetsDumpLayer::Post(ID3D12GraphicsCommandList11WaitBarrierCommand& c) {
  m_ResourceStateTracker.ResourceBarrier(c.m_Object.Value, c.m_pBarrierGroups.Value,
                                         c.m_NumBarrierGroups.Value,
                                         c.m_pBarrierGroups.ObjectKeys.data());
}

void RenderTargetsDumpLayer::Post(ID3D12GraphicsCommandList11SignalBarrierCommand& c) {
  m_ResourceStateTracker.ResourceBarrier(c.m_Object.Value, c.m_pBarrierGroups.Value,
                                         c.m_NumBarrierGroups.Value,
                                         c.m_pBarrierGroups.ObjectKeys.data());
}

} // namespace DirectX
} // namespace gits

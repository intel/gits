// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "captureCustomizationLayer.h"
#include "arguments.h"
#include "captureManager.h"
#include "commandsCustom.h"
#include "commandSerializersCustom.h"
#include "commandSerializersAuto.h"
#include "iunknownWrapper.h"
#include "wrapperUtils.h"
#include "configurator.h"
#include "messageBus.h"
#include "log.h"

#include <mutex>
#include <windows.h>

namespace gits {
namespace DirectX {

thread_local CaptureCustomizationLayer::HeapInfo CaptureCustomizationLayer::m_HeapInfo;

CaptureCustomizationLayer::CaptureCustomizationLayer(CaptureManager& manager,
                                                     stream::OrderingRecorder& recorder)
    : Layer("CaptureCustomization"),
      m_Manager(manager),
      m_Recorder(recorder),
      m_DirectStorageService(manager, recorder) {}

void CaptureCustomizationLayer::Post(IDXGISwapChainPresentCommand& c) {
  if (!(c.m_Flags.Value & DXGI_PRESENT_TEST)) {
    NewFrame();
  }
}

void CaptureCustomizationLayer::Post(IDXGISwapChain1Present1Command& c) {
  if (!(c.m_PresentFlags.Value & DXGI_PRESENT_TEST)) {
    NewFrame();
  }
}

void CaptureCustomizationLayer::NewFrame() {
  static bool exitKeysPressed = false;
  if (exitKeysPressed) {
    return;
  }
  const auto& exitKeys = Configurator::Get().common.recorder.exitKeys;
  for (uint32_t key : exitKeys) {
    if ((GetAsyncKeyState(static_cast<int>(key)) & 0x8000) != 0) {
      exitKeysPressed = true;
      gits::MessageBus::get().publish({PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT},
                                      std::make_shared<ProgramMessage>());
      return;
    }
  }
}

void CaptureCustomizationLayer::Post(IUnknownReleaseCommand& c) {
  if (c.m_Result.Value == 0) {
    m_Manager.GetDescriptorHandleService().DestroyDescriptorHeap(c.m_Object.Key);
    m_Manager.GetMapTrackingService().DestroyResource(c.m_Object.Key);
    m_Manager.GetGpuAddressService().DestroyInterface(c.m_Object.Key);
    m_Manager.GetRootSignatureService().DestroyCommandList(c.m_Object.Key);
    m_Manager.GetFenceService().DestroyFence(c.m_Object.Key);
  }
}

void CaptureCustomizationLayer::Pre(IDXGIFactoryCreateSwapChainCommand& c) {
  RECT rect;
  BOOL ret = GetClientRect(c.m_pDesc.Value->OutputWindow, &rect);
  GITS_ASSERT(ret);

  CreateWindowMetaCommand createWindowCommand(c.ThreadId);
  createWindowCommand.Key = m_Manager.CreateCommandKey();
  createWindowCommand.m_hWnd.Value = c.m_pDesc.Value->OutputWindow;
  createWindowCommand.m_width.Value = rect.right - rect.left;
  createWindowCommand.m_height.Value = rect.bottom - rect.top;
  createWindowCommand.m_width.Value = std::max(
      static_cast<unsigned>(createWindowCommand.m_width.Value), c.m_pDesc.Value->BufferDesc.Width);
  createWindowCommand.m_height.Value =
      std::max(static_cast<unsigned>(createWindowCommand.m_height.Value),
               c.m_pDesc.Value->BufferDesc.Height);

  m_Recorder.Record(createWindowCommand.Key, new CreateWindowMetaSerializer(createWindowCommand));
}

void CaptureCustomizationLayer::Pre(IDXGIFactory2CreateSwapChainForHwndCommand& c) {
  RECT rect;
  BOOL ret = GetClientRect(c.m_hWnd.Value, &rect);
  GITS_ASSERT(ret);

  CreateWindowMetaCommand createWindowCommand(c.ThreadId);
  createWindowCommand.Key = m_Manager.CreateCommandKey();
  createWindowCommand.m_hWnd.Value = c.m_hWnd.Value;
  createWindowCommand.m_width.Value = rect.right - rect.left;
  createWindowCommand.m_height.Value = rect.bottom - rect.top;
  createWindowCommand.m_width.Value =
      std::max(static_cast<unsigned>(createWindowCommand.m_width.Value), c.m_pDesc.Value->Width);
  createWindowCommand.m_height.Value =
      std::max(static_cast<unsigned>(createWindowCommand.m_height.Value), c.m_pDesc.Value->Height);

  m_Recorder.Record(createWindowCommand.Key, new CreateWindowMetaSerializer(createWindowCommand));
}

void CaptureCustomizationLayer::Post(ID3D12DeviceCreateDescriptorHeapCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  ID3D12DescriptorHeap* descriptorHeap = static_cast<ID3D12DescriptorHeap*>(*c.m_ppvHeap.Value);
  m_Manager.GetDescriptorHandleService().CreateDescriptorHeap(c.m_ppvHeap.Key, descriptorHeap,
                                                              c.m_pDescriptorHeapDesc.Value);
}

void CaptureCustomizationLayer::Pre(ID3D12DeviceCreateCommittedResourceCommand& c) {
  m_HeapInfo = HeapInfo(c.m_pHeapProperties.Value, c.m_HeapFlags.Value);
  c.m_pHeapProperties.Value = &m_HeapInfo.Properties;
  // Modify D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS to enable writewatch
  m_Manager.GetMapTrackingService().EnableWriteWatch(*c.m_pHeapProperties.Value,
                                                     c.m_HeapFlags.Value);
}

void CaptureCustomizationLayer::Post(ID3D12DeviceCreateCommittedResourceCommand& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetGpuAddressService().CreateResource(c.m_ppvResource.Key, resource);
    m_Manager.GetMapTrackingService().StoreAppHeapProperties(
        c.m_ppvResource.Key, *m_HeapInfo.PropertiesPtr, m_HeapInfo.Flags);
  }
  // Restore D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS
  c.m_pHeapProperties.Value = m_HeapInfo.PropertiesPtr;
  c.m_HeapFlags.Value = m_HeapInfo.Flags;
}

void CaptureCustomizationLayer::Pre(ID3D12Device4CreateCommittedResource1Command& c) {
  m_HeapInfo = HeapInfo(c.m_pHeapProperties.Value, c.m_HeapFlags.Value);
  c.m_pHeapProperties.Value = &m_HeapInfo.Properties;
  // Modify D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS to enable writewatch
  m_Manager.GetMapTrackingService().EnableWriteWatch(*c.m_pHeapProperties.Value,
                                                     c.m_HeapFlags.Value);
}

void CaptureCustomizationLayer::Post(ID3D12Device4CreateCommittedResource1Command& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetGpuAddressService().CreateResource(c.m_ppvResource.Key, resource);
    m_Manager.GetMapTrackingService().StoreAppHeapProperties(
        c.m_ppvResource.Key, *m_HeapInfo.PropertiesPtr, m_HeapInfo.Flags);
  }
  // Restore D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS
  c.m_pHeapProperties.Value = m_HeapInfo.PropertiesPtr;
  c.m_HeapFlags.Value = m_HeapInfo.Flags;
}

void CaptureCustomizationLayer::Pre(ID3D12Device8CreateCommittedResource2Command& c) {
  m_HeapInfo = HeapInfo(c.m_pHeapProperties.Value, c.m_HeapFlags.Value);
  c.m_pHeapProperties.Value = &m_HeapInfo.Properties;
  // Modify D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS to enable writewatch
  m_Manager.GetMapTrackingService().EnableWriteWatch(*c.m_pHeapProperties.Value,
                                                     c.m_HeapFlags.Value);
}

void CaptureCustomizationLayer::Post(ID3D12Device8CreateCommittedResource2Command& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetGpuAddressService().CreateResource(c.m_ppvResource.Key, resource);
    m_Manager.GetMapTrackingService().StoreAppHeapProperties(
        c.m_ppvResource.Key, *m_HeapInfo.PropertiesPtr, m_HeapInfo.Flags);
  }
  // Restore D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS
  c.m_pHeapProperties.Value = m_HeapInfo.PropertiesPtr;
  c.m_HeapFlags.Value = m_HeapInfo.Flags;
}

void CaptureCustomizationLayer::Pre(ID3D12Device10CreateCommittedResource3Command& c) {
  m_HeapInfo = HeapInfo(c.m_pHeapProperties.Value, c.m_HeapFlags.Value);
  c.m_pHeapProperties.Value = &m_HeapInfo.Properties;
  // Modify D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS to enable writewatch
  m_Manager.GetMapTrackingService().EnableWriteWatch(*c.m_pHeapProperties.Value,
                                                     c.m_HeapFlags.Value);
}

void CaptureCustomizationLayer::Post(ID3D12Device10CreateCommittedResource3Command& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetGpuAddressService().CreateResource(c.m_ppvResource.Key, resource);
    m_Manager.GetMapTrackingService().StoreAppHeapProperties(
        c.m_ppvResource.Key, *m_HeapInfo.PropertiesPtr, m_HeapInfo.Flags);
  }
  // Restore D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS
  c.m_pHeapProperties.Value = m_HeapInfo.PropertiesPtr;
  c.m_HeapFlags.Value = m_HeapInfo.Flags;
}

void CaptureCustomizationLayer::Pre(ID3D12Device16CreateCommittedResource4Command& c) {
  m_HeapInfo = HeapInfo(c.m_pHeapProperties.Value, c.m_HeapFlags.Value);
  c.m_pHeapProperties.Value = &m_HeapInfo.Properties;
  // Modify D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS to enable writewatch
  m_Manager.GetMapTrackingService().EnableWriteWatch(*c.m_pHeapProperties.Value,
                                                     c.m_HeapFlags.Value);
}

void CaptureCustomizationLayer::Post(ID3D12Device16CreateCommittedResource4Command& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetGpuAddressService().CreateResource(c.m_ppvResource.Key, resource);
    m_Manager.GetMapTrackingService().StoreAppHeapProperties(
        c.m_ppvResource.Key, *m_HeapInfo.PropertiesPtr, m_HeapInfo.Flags);
  }
  // Restore D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS
  c.m_pHeapProperties.Value = m_HeapInfo.PropertiesPtr;
  c.m_HeapFlags.Value = m_HeapInfo.Flags;
}

void CaptureCustomizationLayer::Pre(INTC_D3D12_CreateCommittedResourceCommand& c) {
  m_HeapInfo = HeapInfo(c.m_pHeapProperties.Value, c.m_HeapFlags.Value);
  c.m_pHeapProperties.Value = &m_HeapInfo.Properties;
  // Modify D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS to enable writewatch
  m_Manager.GetMapTrackingService().EnableWriteWatch(*c.m_pHeapProperties.Value,
                                                     c.m_HeapFlags.Value);
}

void CaptureCustomizationLayer::Post(INTC_D3D12_CreateCommittedResourceCommand& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetGpuAddressService().CreateResource(c.m_ppvResource.Key, resource);
    m_Manager.GetMapTrackingService().StoreAppHeapProperties(
        c.m_ppvResource.Key, *m_HeapInfo.PropertiesPtr, m_HeapInfo.Flags);
  }
  // Restore D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS
  c.m_pHeapProperties.Value = m_HeapInfo.PropertiesPtr;
  c.m_HeapFlags.Value = m_HeapInfo.Flags;
}

void CaptureCustomizationLayer::Post(ID3D12DeviceCreateReservedResourceCommand& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetGpuAddressService().CreateResource(c.m_ppvResource.Key, resource);
  }
}

void CaptureCustomizationLayer::Post(ID3D12Device4CreateReservedResource1Command& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetGpuAddressService().CreateResource(c.m_ppvResource.Key, resource);
  }
}

void CaptureCustomizationLayer::Post(ID3D12Device10CreateReservedResource2Command& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetGpuAddressService().CreateResource(c.m_ppvResource.Key, resource);
  }
}

void CaptureCustomizationLayer::Post(INTC_D3D12_CreateReservedResourceCommand& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetGpuAddressService().CreateResource(c.m_ppvResource.Key, resource);
  }
}

void CaptureCustomizationLayer::Post(ID3D12DeviceCreatePlacedResourceCommand& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetMapTrackingService().StorePlacedResourceHeap(c.m_ppvResource.Key, c.m_pHeap.Key);
    m_Manager.GetGpuAddressService().CreatePlacedResource(
        c.m_ppvResource.Key, resource, c.m_pHeap.Key, c.m_pHeap.Value, c.m_HeapOffset.Value,
        c.m_InitialState.Value == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
  }
}

void CaptureCustomizationLayer::Post(ID3D12Device8CreatePlacedResource1Command& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetMapTrackingService().StorePlacedResourceHeap(c.m_ppvResource.Key, c.m_pHeap.Key);
    m_Manager.GetGpuAddressService().CreatePlacedResource(
        c.m_ppvResource.Key, resource, c.m_pHeap.Key, c.m_pHeap.Value, c.m_HeapOffset.Value,
        c.m_InitialState.Value == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
  }
}

void CaptureCustomizationLayer::Post(ID3D12Device10CreatePlacedResource2Command& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetMapTrackingService().StorePlacedResourceHeap(c.m_ppvResource.Key, c.m_pHeap.Key);
    m_Manager.GetGpuAddressService().CreatePlacedResource(
        c.m_ppvResource.Key, resource, c.m_pHeap.Key, c.m_pHeap.Value, c.m_HeapOffset.Value,
        c.m_pDesc.Value->Flags & D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE);
  }
}

void CaptureCustomizationLayer::Post(ID3D12Device16CreatePlacedResource3Command& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetMapTrackingService().StorePlacedResourceHeap(c.m_ppvResource.Key, c.m_pHeap.Key);
    m_Manager.GetGpuAddressService().CreatePlacedResource(
        c.m_ppvResource.Key, resource, c.m_pHeap.Key, c.m_pHeap.Value, c.m_HeapOffset.Value,
        c.m_pResourceDesc.Value->Flags & D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE);
  }
}

void CaptureCustomizationLayer::Post(INTC_D3D12_CreatePlacedResourceCommand& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
    m_Manager.GetMapTrackingService().StorePlacedResourceHeap(c.m_ppvResource.Key, c.m_pHeap.Key);
    m_Manager.GetGpuAddressService().CreatePlacedResource(
        c.m_ppvResource.Key, resource, c.m_pHeap.Key, c.m_pHeap.Value, c.m_HeapOffset.Value,
        c.m_InitialState.Value == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
  }
}

void CaptureCustomizationLayer::Pre(ID3D12DeviceCreateHeapCommand& c) {
  m_HeapInfo = HeapInfo(c.m_pDesc.Value->Properties, c.m_pDesc.Value->Flags);
  // Modify D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS to enable writewatch
  m_Manager.GetMapTrackingService().EnableWriteWatch(c.m_pDesc.Value->Properties,
                                                     c.m_pDesc.Value->Flags);
}

void CaptureCustomizationLayer::Post(ID3D12DeviceCreateHeapCommand& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Heap* heap = static_cast<ID3D12Heap*>(*c.m_ppvHeap.Value);
    m_Manager.GetGpuAddressService().CreateHeap(c.m_ppvHeap.Key, heap);
    m_Manager.GetMapTrackingService().StoreAppHeapProperties(c.m_ppvHeap.Key, m_HeapInfo.Properties,
                                                             m_HeapInfo.Flags);
  }
  // Restore D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS
  c.m_pDesc.Value->Properties = m_HeapInfo.Properties;
  c.m_pDesc.Value->Flags = m_HeapInfo.Flags;
}

void CaptureCustomizationLayer::Pre(ID3D12Device4CreateHeap1Command& c) {
  m_HeapInfo = HeapInfo(c.m_pDesc.Value->Properties, c.m_pDesc.Value->Flags);
  // Modify D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS to enable writewatch
  m_Manager.GetMapTrackingService().EnableWriteWatch(c.m_pDesc.Value->Properties,
                                                     c.m_pDesc.Value->Flags);
}

void CaptureCustomizationLayer::Post(ID3D12Device4CreateHeap1Command& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Heap* heap = static_cast<ID3D12Heap*>(*c.m_ppvHeap.Value);
    m_Manager.GetGpuAddressService().CreateHeap(c.m_ppvHeap.Key, heap);
    m_Manager.GetMapTrackingService().StoreAppHeapProperties(c.m_ppvHeap.Key, m_HeapInfo.Properties,
                                                             m_HeapInfo.Flags);
  }
  // Restore D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS
  c.m_pDesc.Value->Properties = m_HeapInfo.Properties;
  c.m_pDesc.Value->Flags = m_HeapInfo.Flags;
}

void CaptureCustomizationLayer::Pre(INTC_D3D12_CreateHeapCommand& c) {
  auto* desc = c.m_pDesc.Value->pD3D12Desc;
  m_HeapInfo = HeapInfo(desc->Properties, desc->Flags);
  if (!c.m_pDesc.Value->HeapFlagCpuVisibleVideoMemory) {
    // Modify D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS to enable writewatch
    m_Manager.GetMapTrackingService().EnableWriteWatch(desc->Properties, desc->Flags);
  }
}

void CaptureCustomizationLayer::Post(INTC_D3D12_CreateHeapCommand& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Heap* heap = static_cast<ID3D12Heap*>(*c.m_ppvHeap.Value);
    m_Manager.GetGpuAddressService().CreateHeap(c.m_ppvHeap.Key, heap);
    if (c.m_pDesc.Value->HeapFlagCpuVisibleVideoMemory) {
      static bool logged = false;
      if (!logged) {
        LOG_INFO << "INTC_D3D12_CreateHeap - CPU visible video memory heaps use shadow memory "
                    "(write watch is not supported).";
        logged = true;
      }
      m_Manager.GetMapTrackingService().StoreShadowMemoryHeap(c.m_ppvHeap.Key);
    } else {
      m_Manager.GetMapTrackingService().StoreAppHeapProperties(
          c.m_ppvHeap.Key, m_HeapInfo.Properties, m_HeapInfo.Flags);
    }
  }
  // Restore D3D12_HEAP_PROPERTIES and D3D12_HEAP_FLAGS
  c.m_pDesc.Value->pD3D12Desc->Properties = m_HeapInfo.Properties;
  c.m_pDesc.Value->pD3D12Desc->Flags = m_HeapInfo.Flags;
}

void CaptureCustomizationLayer::Post(ID3D12Device3OpenExistingHeapFromAddressCommand& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Heap* heap = static_cast<ID3D12Heap*>(*c.m_ppvHeap.Value);
    m_Manager.GetGpuAddressService().CreateHeap(c.m_ppvHeap.Key, heap);

    D3D12_HEAP_DESC desc = heap->GetDesc();

    CreateHeapAllocationMetaCommand command(c.ThreadId);
    command.Key = m_Manager.CreateCommandKey();
    command.m_heap.Key = c.m_ppvHeap.Key;
    command.m_address.Value = const_cast<void*>(c.m_pAddress.Value);
    command.m_data.Value = const_cast<void*>(c.m_pAddress.Value);
    command.m_data.Size = desc.SizeInBytes;
    m_Recorder.Record(command.Key, new CreateHeapAllocationMetaSerializer(command));

    m_Manager.UpdateCommandKey(c);
  }
}

void CaptureCustomizationLayer::Post(ID3D12Device13OpenExistingHeapFromAddress1Command& c) {
  if (c.m_Result.Value == S_OK) {
    ID3D12Heap* heap = static_cast<ID3D12Heap*>(*c.m_ppvHeap.Value);
    m_Manager.GetGpuAddressService().CreateHeap(c.m_ppvHeap.Key, heap);

    D3D12_HEAP_DESC desc = heap->GetDesc();

    CreateHeapAllocationMetaCommand command(c.ThreadId);
    command.Key = m_Manager.CreateCommandKey();
    command.m_heap.Key = c.m_ppvHeap.Key;
    command.m_address.Value = const_cast<void*>(c.m_pAddress.Value);
    command.m_data.Value = const_cast<void*>(c.m_pAddress.Value);
    command.m_data.Size = desc.SizeInBytes;
    m_Recorder.Record(command.Key, new CreateHeapAllocationMetaSerializer(command));

    m_Manager.UpdateCommandKey(c);
  }
}

void CaptureCustomizationLayer::Post(ID3D12ResourceMapCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  m_Manager.GetMapTrackingService().MapResource(c.m_Object.Key, c.m_Object.Value,
                                                c.m_Subresource.Value, c.m_ppData.Value);
}

void CaptureCustomizationLayer::Post(ID3D12ResourceGetHeapPropertiesCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  m_Manager.GetMapTrackingService().RestoreAppHeapProperties(
      c.m_Object.Key, c.m_pHeapProperties.Value, c.m_pHeapFlags.Value);
}

void CaptureCustomizationLayer::Post(ID3D12HeapGetDescCommand& c) {
  m_Manager.GetMapTrackingService().RestoreAppHeapProperties(
      c.m_Object.Key, &c.m_Result.Value.Properties, &c.m_Result.Value.Flags);
}

void CaptureCustomizationLayer::Pre(ID3D12ResourceUnmapCommand& c) {
  m_Manager.GetMapTrackingService().UnmapResource(c.m_Object.Key, c.m_Subresource.Value);
}

void CaptureCustomizationLayer::Pre(ID3D12CommandQueueExecuteCommandListsCommand& c) {
  m_Manager.GetMapTrackingService().ExecuteCommandLists();
}

void CaptureCustomizationLayer::Pre(ID3D12DeviceCreateRenderTargetViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
}

void CaptureCustomizationLayer::Pre(ID3D12Device15TryCreateRenderTargetViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
}

void CaptureCustomizationLayer::Pre(ID3D12DeviceCreateShaderResourceViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  if (c.m_pDesc.Value &&
      c.m_pDesc.Value->ViewDimension == D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE) {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pDesc.Value->RaytracingAccelerationStructure.Location, true);
    c.m_pDesc.RaytracingLocationKey = info.ResourceKey;
    c.m_pDesc.RaytracingLocationOffset = info.Offset;
  }
}

void CaptureCustomizationLayer::Pre(ID3D12DeviceCreateUnorderedAccessViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

void CaptureCustomizationLayer::Pre(ID3D12Device15TryCreateShaderResourceViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  if (c.m_pDesc.Value &&
      c.m_pDesc.Value->ViewDimension == D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE) {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pDesc.Value->RaytracingAccelerationStructure.Location, true);
    c.m_pDesc.RaytracingLocationKey = info.ResourceKey;
    c.m_pDesc.RaytracingLocationOffset = info.Offset;
  }
}

void CaptureCustomizationLayer::Pre(ID3D12Device15TryCreateUnorderedAccessViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

void CaptureCustomizationLayer::Pre(ID3D12DeviceCreateDepthStencilViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
}

void CaptureCustomizationLayer::Pre(ID3D12Device15TryCreateDepthStencilViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
}

void CaptureCustomizationLayer::Pre(
    ID3D12Device8CreateSamplerFeedbackUnorderedAccessViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

void CaptureCustomizationLayer::Pre(
    ID3D12Device15TryCreateSamplerFeedbackUnorderedAccessViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

void CaptureCustomizationLayer::Pre(ID3D12DeviceCreateSamplerCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
}

void CaptureCustomizationLayer::Pre(ID3D12Device11CreateSampler2Command& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
}

void CaptureCustomizationLayer::Pre(ID3D12Device15TryCreateSampler2Command& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandListSetGraphicsRootDescriptorTableCommand& c) {
  D3D12_DESCRIPTOR_HEAP_TYPE heapType =
      m_Manager.GetRootSignatureService().GetGraphicsRootSignatureDescriptorHeapType(
          c.m_Object.Key, c.m_RootParameterIndex.Value);
  FillGpuDescriptorHandleArgument(c.m_BaseDescriptor, heapType);
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandListSetComputeRootDescriptorTableCommand& c) {
  D3D12_DESCRIPTOR_HEAP_TYPE heapType =
      m_Manager.GetRootSignatureService().GetComputeRootSignatureDescriptorHeapType(
          c.m_Object.Key, c.m_RootParameterIndex.Value);
  FillGpuDescriptorHandleArgument(c.m_BaseDescriptor, heapType);
}

void CaptureCustomizationLayer::Pre(ID3D12GraphicsCommandListOMSetRenderTargetsCommand& c) {

  if (c.m_pRenderTargetDescriptors.Value) {
    for (unsigned i = 0; i < c.m_NumRenderTargetDescriptors.Value; ++i) {
      CaptureDescriptorHandleService::HandleInfo info =
          m_Manager.GetDescriptorHandleService().GetDescriptorHandleInfo(
              D3D12_DESCRIPTOR_HEAP_TYPE_RTV, CaptureDescriptorHandleService::HandleType::CpuHandle,
              c.m_pRenderTargetDescriptors.Value[i].ptr);
      c.m_pRenderTargetDescriptors.InterfaceKeys[i] = info.InterfaceKey;
      c.m_pRenderTargetDescriptors.Indexes[i] = info.Index;
      if (c.m_RTsSingleHandleToDescriptorRange.Value) {
        break;
      }
    }
  }
  if (c.m_pDepthStencilDescriptor.Value) {
    CaptureDescriptorHandleService::HandleInfo info =
        m_Manager.GetDescriptorHandleService().GetDescriptorHandleInfo(
            D3D12_DESCRIPTOR_HEAP_TYPE_DSV, CaptureDescriptorHandleService::HandleType::CpuHandle,
            c.m_pDepthStencilDescriptor.Value[0].ptr);
    c.m_pDepthStencilDescriptor.InterfaceKeys[0] = info.InterfaceKey;
    c.m_pDepthStencilDescriptor.Indexes[0] = info.Index;
  }
}

void CaptureCustomizationLayer::Pre(ID3D12GraphicsCommandListClearDepthStencilViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DepthStencilView, D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
}

void CaptureCustomizationLayer::Pre(ID3D12GraphicsCommandListClearRenderTargetViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_RenderTargetView, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandListClearUnorderedAccessViewUintCommand& c) {
  FillGpuDescriptorHandleArgument(c.m_ViewGPUHandleInCurrentHeap,
                                  D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  FillCpuDescriptorHandleArgument(c.m_ViewCPUHandle, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandListClearUnorderedAccessViewFloatCommand& c) {
  FillGpuDescriptorHandleArgument(c.m_ViewGPUHandleInCurrentHeap,
                                  D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  FillCpuDescriptorHandleArgument(c.m_ViewCPUHandle, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

void CaptureCustomizationLayer::Pre(ID3D12DeviceCopyDescriptorsCommand& c) {

  for (unsigned i = 0; i < c.m_NumDestDescriptorRanges.Value; ++i) {
    CaptureDescriptorHandleService::HandleInfo info =
        m_Manager.GetDescriptorHandleService().GetDescriptorHandleInfo(
            c.m_DescriptorHeapsType.Value, CaptureDescriptorHandleService::HandleType::CpuHandle,
            c.m_pDestDescriptorRangeStarts.Value[i].ptr);

    c.m_pDestDescriptorRangeStarts.InterfaceKeys[i] = info.InterfaceKey;
    c.m_pDestDescriptorRangeStarts.Indexes[i] = info.Index;
  }
  for (unsigned i = 0; i < c.m_NumSrcDescriptorRanges.Value; ++i) {
    CaptureDescriptorHandleService::HandleInfo info =
        m_Manager.GetDescriptorHandleService().GetDescriptorHandleInfo(
            c.m_DescriptorHeapsType.Value, CaptureDescriptorHandleService::HandleType::CpuHandle,
            c.m_pSrcDescriptorRangeStarts.Value[i].ptr);

    c.m_pSrcDescriptorRangeStarts.InterfaceKeys[i] = info.InterfaceKey;
    c.m_pSrcDescriptorRangeStarts.Indexes[i] = info.Index;
  }
}

void CaptureCustomizationLayer::Pre(ID3D12DeviceCopyDescriptorsSimpleCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptorRangeStart, c.m_DescriptorHeapsType.Value);
  FillCpuDescriptorHandleArgument(c.m_SrcDescriptorRangeStart, c.m_DescriptorHeapsType.Value);
}

void CaptureCustomizationLayer::Post(D3D12SerializeRootSignatureCommand& c) {
  m_Manager.GetRootSignatureService().SerializeRootSignature(c.m_pRootSignature.Value,
                                                             c.m_ppBlob.Key);
}

void CaptureCustomizationLayer::Post(D3D12SerializeVersionedRootSignatureCommand& c) {
  m_Manager.GetRootSignatureService().SerializeVersionedRootSignature(c.m_pRootSignature.Value,
                                                                      c.m_ppBlob.Key);
}

void CaptureCustomizationLayer::Post(ID3DBlobGetBufferPointerCommand& c) {
  m_Manager.GetRootSignatureService().SetBlobBufferPointer(c.m_Object.Key, c.m_Result.Value);
}

void CaptureCustomizationLayer::Post(ID3D12DeviceCreateRootSignatureCommand& c) {
  if (c.m_Result.Value == S_OK) {
    m_Manager.GetRootSignatureService().CreateRootSignature(
        c.m_pBlobWithRootSignature.Value, c.m_blobLengthInBytes.Value, c.m_ppvRootSignature.Key);
  }
}

void CaptureCustomizationLayer::Post(ID3D12GraphicsCommandListSetGraphicsRootSignatureCommand& c) {
  // pRootSignature is optional, so it can be nullptr
  if (!c.m_pRootSignature.Value) {
    return;
  }
  m_Manager.GetRootSignatureService().SetGraphicsRootSignature(c.m_Object.Key,
                                                               c.m_pRootSignature.Key);
}

void CaptureCustomizationLayer::Post(ID3D12GraphicsCommandListSetComputeRootSignatureCommand& c) {
  // pRootSignature is optional, so it can be nullptr
  if (!c.m_pRootSignature.Value) {
    return;
  }
  m_Manager.GetRootSignatureService().SetComputeRootSignature(c.m_Object.Key,
                                                              c.m_pRootSignature.Key);
}

void CaptureCustomizationLayer::Post(ID3D12GraphicsCommandListResetCommand& c) {
  m_Manager.GetRootSignatureService().ResetRootSignatures(c.m_Object.Key);
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandListSetComputeRootConstantBufferViewCommand& c) {
  FillGpuAddressArgument(c.m_BufferLocation);
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandListSetGraphicsRootConstantBufferViewCommand& c) {
  FillGpuAddressArgument(c.m_BufferLocation);
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandListSetComputeRootShaderResourceViewCommand& c) {
  FillGpuAddressArgument(c.m_BufferLocation);
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandListSetGraphicsRootShaderResourceViewCommand& c) {
  FillGpuAddressArgument(c.m_BufferLocation);
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandListSetComputeRootUnorderedAccessViewCommand& c) {
  FillGpuAddressArgument(c.m_BufferLocation);
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandListSetGraphicsRootUnorderedAccessViewCommand& c) {
  FillGpuAddressArgument(c.m_BufferLocation);
}

void CaptureCustomizationLayer::Pre(ID3D12DeviceCreateConstantBufferViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  if (c.m_pDesc.Value && c.m_pDesc.Value->BufferLocation) {
    GpuAddressService::GpuAddressInfo info =
        m_Manager.GetGpuAddressService().GetGpuAddressInfo(c.m_pDesc.Value->BufferLocation);
    c.m_pDesc.BufferLocationKey = info.ResourceKey;
    c.m_pDesc.BufferLocationOffset = info.Offset;
  }
}

void CaptureCustomizationLayer::Pre(ID3D12Device15TryCreateConstantBufferViewCommand& c) {
  FillCpuDescriptorHandleArgument(c.m_DestDescriptor, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  if (c.m_pDesc.Value && c.m_pDesc.Value->BufferLocation) {
    GpuAddressService::GpuAddressInfo info =
        m_Manager.GetGpuAddressService().GetGpuAddressInfo(c.m_pDesc.Value->BufferLocation);
    c.m_pDesc.BufferLocationKey = info.ResourceKey;
    c.m_pDesc.BufferLocationOffset = info.Offset;
  }
}

void CaptureCustomizationLayer::Pre(ID3D12GraphicsCommandListIASetIndexBufferCommand& c) {
  if (c.m_pView.Value && c.m_pView.Value->BufferLocation) {
    GpuAddressService::GpuAddressInfo info =
        m_Manager.GetGpuAddressService().GetGpuAddressInfo(c.m_pView.Value->BufferLocation);
    c.m_pView.BufferLocationKey = info.ResourceKey;
    c.m_pView.BufferLocationOffset = info.Offset;
  }
}

void CaptureCustomizationLayer::Pre(ID3D12GraphicsCommandListIASetVertexBuffersCommand& c) {
  if (c.m_pViews.Value) {
    for (unsigned i = 0; i < c.m_NumViews.Value; ++i) {
      if (c.m_pViews.Value[i].BufferLocation) {
        GpuAddressService::GpuAddressInfo info =
            m_Manager.GetGpuAddressService().GetGpuAddressInfo(c.m_pViews.Value[i].BufferLocation);
        c.m_pViews.BufferLocationKeys[i] = info.ResourceKey;
        c.m_pViews.BufferLocationOffsets[i] = info.Offset;
      }
    }
  }
}

void CaptureCustomizationLayer::Pre(ID3D12GraphicsCommandListSOSetTargetsCommand& c) {
  if (c.m_pViews.Value) {
    for (unsigned i = 0; i < c.m_NumViews.Value; ++i) {
      if (c.m_pViews.Value[i].BufferLocation) {
        GpuAddressService::GpuAddressInfo info =
            m_Manager.GetGpuAddressService().GetGpuAddressInfo(c.m_pViews.Value[i].BufferLocation);
        c.m_pViews.BufferLocationKeys[i] = info.ResourceKey;
        c.m_pViews.BufferLocationOffsets[i] = info.Offset;
      }
      if (c.m_pViews.Value[i].BufferFilledSizeLocation) {
        GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
            c.m_pViews.Value[i].BufferFilledSizeLocation);
        c.m_pViews.BufferFilledSizeLocationKeys[i] = info.ResourceKey;
        c.m_pViews.BufferFilledSizeLocationOffsets[i] = info.Offset;
      }
    }
  }
}

void CaptureCustomizationLayer::Pre(ID3D12GraphicsCommandList2WriteBufferImmediateCommand& c) {
  if (c.m_pParams.Value) {
    for (unsigned i = 0; i < c.m_Count.Value; ++i) {
      if (c.m_pParams.Value[i].Dest) {
        GpuAddressService::GpuAddressInfo info =
            m_Manager.GetGpuAddressService().GetGpuAddressInfo(c.m_pParams.Value[i].Dest);
        c.m_pParams.DestKeys[i] = info.ResourceKey;
        c.m_pParams.DestOffsets[i] = info.Offset;
      }
    }
  }
}

void CaptureCustomizationLayer::Post(ID3D12FenceGetCompletedValueCommand& c) {
  static constexpr CommandKey maxCommandKeyDifference(10);

  static thread_local CommandKey prevCommandKey{};
  static thread_local ObjectKey prevFenceKey{};
  static thread_local UINT64 prevValue = 0;
  CommandKey commandKey = c.Key;
  ObjectKey fenceKey = c.m_Object.Key;
  UINT64 value = c.m_Result.Value;
  if (commandKey <= prevCommandKey + maxCommandKeyDifference) {
    if (fenceKey == prevFenceKey && value == prevValue) {
      m_Recorder.Skip(c.Key);
    }
  }
  prevCommandKey = commandKey;
  prevFenceKey = fenceKey;
  prevValue = value;
}

void CaptureCustomizationLayer::Pre(ID3D12FenceSetEventOnCompletionCommand& c) {
  m_Manager.GetFenceService().SetEventOnCompletion(c.m_Object.Value, c.m_Object.Key,
                                                   c.m_Value.Value, c.m_hEvent.Value);
}

void CaptureCustomizationLayer::Pre(ID3D12Device1SetEventOnMultipleFenceCompletionCommand& c) {
  static bool printed = false;
  if (!printed) {
    LOG_ERROR << "ID3D12Device1::SetEventOnMultipleFenceCompletion not handled!";
    printed = true;
  }
}

void CaptureCustomizationLayer::Post(ID3D12DeviceOpenSharedHandleCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  if (c.m_riid.Value == IID_ID3D12Resource || c.m_riid.Value == IID_ID3D12Resource1 ||
      c.m_riid.Value == IID_ID3D12Resource2) {
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvObj.Value);
    D3D12_RESOURCE_DESC desc = resource->GetDesc();
    D3D12_HEAP_PROPERTIES heapProperties{};
    D3D12_HEAP_FLAGS heapFlags{};
    HRESULT hr = resource->GetHeapProperties(&heapProperties, &heapFlags);
    GITS_ASSERT(hr == S_OK);

    ID3D12DeviceCreateCommittedResourceCommand CreateResource;
    CreateResource.Key = m_Manager.CreateCommandKey();
    CreateResource.ThreadId = c.ThreadId;
    CreateResource.m_Object.Key = c.m_Object.Key;
    CreateResource.m_pHeapProperties.Value = &heapProperties;
    CreateResource.m_HeapFlags.Value = heapFlags;
    CreateResource.m_pDesc.Value = &desc;
    CreateResource.m_InitialResourceState.Value = D3D12_RESOURCE_STATE_COMMON;
    CreateResource.m_pOptimizedClearValue.Value = nullptr;
    CreateResource.m_riidResource.Value = c.m_riid.Value;
    CreateResource.m_ppvResource.Key = c.m_ppvObj.Key;
    m_Recorder.Record(CreateResource.Key,
                      new ID3D12DeviceCreateCommittedResourceSerializer(CreateResource));

    m_Manager.UpdateCommandKey(c);

  } else if (c.m_riid.Value == IID_ID3D12Fence || c.m_riid.Value == IID_ID3D12Fence1) {
    ID3D12Fence* fence = static_cast<ID3D12Fence*>(*c.m_ppvObj.Value);
    UINT64 fenceValue = fence->GetCompletedValue();

    ID3D12DeviceCreateFenceCommand createFence;
    createFence.Key = m_Manager.CreateCommandKey();
    createFence.ThreadId = c.ThreadId;
    createFence.m_Object.Key = c.m_Object.Key;
    createFence.m_InitialValue.Value = fenceValue;
    createFence.m_Flags.Value = D3D12_FENCE_FLAG_SHARED;
    createFence.m_riid.Value = c.m_riid.Value;
    createFence.m_ppFence.Key = c.m_ppvObj.Key;
    m_Recorder.Record(createFence.Key, new ID3D12DeviceCreateFenceSerializer(createFence));

    m_Manager.UpdateCommandKey(c);
  } else {
    LOG_ERROR
        << "ID3D12Device::OpenSharedHandle handled only for ID3D12Resource/1/2 and ID3D12Fence/1.";
  }
}

void CaptureCustomizationLayer::Pre(ID3D12GraphicsCommandList4BeginRenderPassCommand& c) {
  c.m_pRenderTargets.DescriptorKeys.resize(c.m_NumRenderTargets.Value);
  c.m_pRenderTargets.DescriptorIndexes.resize(c.m_NumRenderTargets.Value);
  for (unsigned i = 0; i < c.m_NumRenderTargets.Value; ++i) {
    if (c.m_pRenderTargets.Value && c.m_pRenderTargets.Value[i].cpuDescriptor.ptr) {
      CaptureDescriptorHandleService::HandleInfo info =
          m_Manager.GetDescriptorHandleService().GetDescriptorHandleInfo(
              D3D12_DESCRIPTOR_HEAP_TYPE_RTV, CaptureDescriptorHandleService::HandleType::CpuHandle,
              c.m_pRenderTargets.Value[i].cpuDescriptor.ptr);

      c.m_pRenderTargets.DescriptorKeys[i] = info.InterfaceKey;
      c.m_pRenderTargets.DescriptorIndexes[i] = info.Index;
    }
  }

  if (c.m_pDepthStencil.Value && c.m_pDepthStencil.Value->cpuDescriptor.ptr) {
    CaptureDescriptorHandleService::HandleInfo info =
        m_Manager.GetDescriptorHandleService().GetDescriptorHandleInfo(
            D3D12_DESCRIPTOR_HEAP_TYPE_DSV, CaptureDescriptorHandleService::HandleType::CpuHandle,
            c.m_pDepthStencil.Value->cpuDescriptor.ptr);

    c.m_pDepthStencil.DescriptorKey = info.InterfaceKey;
    c.m_pDepthStencil.DescriptorIndex = info.Index;
  }
}

void CaptureCustomizationLayer::Pre(ID3D12GraphicsCommandList7BarrierCommand& c) {
  FillDescriptorHeapBarriers(c.m_pBarrierGroups);
}

void CaptureCustomizationLayer::Pre(ID3D12GraphicsCommandList11WaitBarrierCommand& c) {
  FillDescriptorHeapBarriers(c.m_pBarrierGroups);
}

void CaptureCustomizationLayer::Pre(ID3D12GraphicsCommandList11SignalBarrierCommand& c) {
  FillDescriptorHeapBarriers(c.m_pBarrierGroups);
}

void CaptureCustomizationLayer::FillDescriptorHeapBarriers(D3D12_BARRIER_GROUPs_Argument& arg) {
  if (arg.DescriptorIndexes.empty()) {
    return;
  }

  unsigned objectKeyIndex = 0;
  unsigned descriptorIndex = 0;
  for (unsigned i = 0; i < arg.Size; ++i) {
    const D3D12_BARRIER_GROUP& group = arg.Value[i];
    if (group.Type == D3D12_BARRIER_TYPE_GLOBAL) {
      continue;
    }
    if (group.Type != D3D12_BARRIER_TYPE_DESCRIPTOR_HEAP) {
      objectKeyIndex += group.NumBarriers;
      continue;
    }
    for (unsigned j = 0; j < group.NumBarriers; ++j) {
      size_t handle = group.pDescriptorHeapBarriers[j].BaseDescriptor.ptr;
      CaptureDescriptorHandleService::HandleInfo info =
          m_Manager.GetDescriptorHandleService().GetDescriptorHandleInfo(
              D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
              CaptureDescriptorHandleService::HandleType::GpuHandle, handle);
      if (!info.InterfaceKey) {
        info = m_Manager.GetDescriptorHandleService().GetDescriptorHandleInfo(
            D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,
            CaptureDescriptorHandleService::HandleType::GpuHandle, handle);
      }
      arg.ObjectKeys[objectKeyIndex++] = info.InterfaceKey;
      arg.DescriptorIndexes[descriptorIndex++] = info.Index;
    }
  }
}

void CaptureCustomizationLayer::Pre(
    ID3D12Device5GetRaytracingAccelerationStructurePrebuildInfoCommand& c) {
  if (!c.m_pDesc.Value) {
    return;
  }
  auto resolveInputsGpuAddress = [&](D3D12_GPU_VIRTUAL_ADDRESS address) {
    // Prebuild queries can use non-null placeholders before the buffers are allocated.
    GpuAddressService::GpuAddressInfo info =
        m_Manager.GetGpuAddressService().FindGpuAddressInfo(address);
    c.m_pDesc.InputKeys.push_back(info.ResourceKey);
    c.m_pDesc.InputOffsets.push_back(info.Offset);
  };

  if (c.m_pDesc.Value->Type == D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL) {
    resolveInputsGpuAddress(c.m_pDesc.Value->InstanceDescs);
  } else if (c.m_pDesc.Value->Type == D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL) {
    for (unsigned i = 0; i < c.m_pDesc.Value->NumDescs; ++i) {
      const D3D12_RAYTRACING_GEOMETRY_DESC& desc =
          c.m_pDesc.Value->DescsLayout == D3D12_ELEMENTS_LAYOUT_ARRAY
              ? c.m_pDesc.Value->pGeometryDescs[i]
              : *c.m_pDesc.Value->ppGeometryDescs[i];
      if (desc.Type == D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES) {
        resolveInputsGpuAddress(desc.Triangles.Transform3x4);
        resolveInputsGpuAddress(desc.Triangles.IndexBuffer);
        resolveInputsGpuAddress(desc.Triangles.VertexBuffer.StartAddress);
      } else if (desc.Type == D3D12_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS) {
        resolveInputsGpuAddress(desc.AABBs.AABBs.StartAddress);
      } else if (desc.Type == D3D12_RAYTRACING_GEOMETRY_TYPE_OMM_TRIANGLES) {
        if (desc.OmmTriangles.pTriangles) {
          resolveInputsGpuAddress(desc.OmmTriangles.pTriangles->Transform3x4);
          resolveInputsGpuAddress(desc.OmmTriangles.pTriangles->IndexBuffer);
          resolveInputsGpuAddress(desc.OmmTriangles.pTriangles->VertexBuffer.StartAddress);
        }
        if (desc.OmmTriangles.pOmmLinkage) {
          resolveInputsGpuAddress(
              desc.OmmTriangles.pOmmLinkage->OpacityMicromapIndexBuffer.StartAddress);
          resolveInputsGpuAddress(desc.OmmTriangles.pOmmLinkage->OpacityMicromapArray);
        }
      }
    }
  } else if (c.m_pDesc.Value->Type ==
             D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_OPACITY_MICROMAP_ARRAY) {
    if (c.m_pDesc.Value->pOpacityMicromapArrayDesc) {
      resolveInputsGpuAddress(c.m_pDesc.Value->pOpacityMicromapArrayDesc->InputBuffer);
      resolveInputsGpuAddress(c.m_pDesc.Value->pOpacityMicromapArrayDesc->PerOmmDescs.StartAddress);
    }
  }
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandList4BuildRaytracingAccelerationStructureCommand& c) {
  {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pDesc.Value->DestAccelerationStructureData, true);
    c.m_pDesc.DestAccelerationStructureKey = info.ResourceKey;
    c.m_pDesc.DestAccelerationStructureOffset = info.Offset;
  }
  if (c.m_pDesc.Value->SourceAccelerationStructureData) {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pDesc.Value->SourceAccelerationStructureData, true);
    c.m_pDesc.SourceAccelerationStructureKey = info.ResourceKey;
    c.m_pDesc.SourceAccelerationStructureOffset = info.Offset;
  }
  {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pDesc.Value->ScratchAccelerationStructureData);
    c.m_pDesc.ScratchAccelerationStructureKey = info.ResourceKey;
    c.m_pDesc.ScratchAccelerationStructureOffset = info.Offset;
  }

  auto resolveInputsGpuAddress = [&](D3D12_GPU_VIRTUAL_ADDRESS address) {
    GpuAddressService::GpuAddressInfo info =
        m_Manager.GetGpuAddressService().GetGpuAddressInfo(address);
    c.m_pDesc.InputKeys.push_back(info.ResourceKey);
    c.m_pDesc.InputOffsets.push_back(info.Offset);
  };

  if (c.m_pDesc.Value->Inputs.Type == D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL) {
    resolveInputsGpuAddress(c.m_pDesc.Value->Inputs.InstanceDescs);
  } else if (c.m_pDesc.Value->Inputs.Type ==
             D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL) {
    for (unsigned i = 0; i < c.m_pDesc.Value->Inputs.NumDescs; ++i) {
      const D3D12_RAYTRACING_GEOMETRY_DESC& desc =
          c.m_pDesc.Value->Inputs.DescsLayout == D3D12_ELEMENTS_LAYOUT_ARRAY
              ? c.m_pDesc.Value->Inputs.pGeometryDescs[i]
              : *c.m_pDesc.Value->Inputs.ppGeometryDescs[i];
      if (desc.Type == D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES) {
        resolveInputsGpuAddress(desc.Triangles.Transform3x4);
        resolveInputsGpuAddress(desc.Triangles.IndexBuffer);
        resolveInputsGpuAddress(desc.Triangles.VertexBuffer.StartAddress);
      } else if (desc.Type == D3D12_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS) {
        resolveInputsGpuAddress(desc.AABBs.AABBs.StartAddress);
      } else if (desc.Type == D3D12_RAYTRACING_GEOMETRY_TYPE_OMM_TRIANGLES) {
        if (desc.OmmTriangles.pTriangles) {
          resolveInputsGpuAddress(desc.OmmTriangles.pTriangles->Transform3x4);
          resolveInputsGpuAddress(desc.OmmTriangles.pTriangles->IndexBuffer);
          resolveInputsGpuAddress(desc.OmmTriangles.pTriangles->VertexBuffer.StartAddress);
        }
        if (desc.OmmTriangles.pOmmLinkage) {
          resolveInputsGpuAddress(
              desc.OmmTriangles.pOmmLinkage->OpacityMicromapIndexBuffer.StartAddress);
          resolveInputsGpuAddress(desc.OmmTriangles.pOmmLinkage->OpacityMicromapArray);
        }
      }
    }
  } else if (c.m_pDesc.Value->Inputs.Type ==
             D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_OPACITY_MICROMAP_ARRAY) {
    if (c.m_pDesc.Value->Inputs.pOpacityMicromapArrayDesc) {
      resolveInputsGpuAddress(c.m_pDesc.Value->Inputs.pOpacityMicromapArrayDesc->InputBuffer);
      resolveInputsGpuAddress(
          c.m_pDesc.Value->Inputs.pOpacityMicromapArrayDesc->PerOmmDescs.StartAddress);
    }
  }

  for (unsigned i = 0; i < c.m_NumPostbuildInfoDescs.Value; ++i) {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pPostbuildInfoDescs.Value[i].DestBuffer);
    c.m_pPostbuildInfoDescs.DestBufferKeys.push_back(info.ResourceKey);
    c.m_pPostbuildInfoDescs.DestBufferOffsets.push_back(info.Offset);
  }
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandList4EmitRaytracingAccelerationStructurePostbuildInfoCommand& c) {
  {
    GpuAddressService::GpuAddressInfo info =
        m_Manager.GetGpuAddressService().GetGpuAddressInfo(c.m_pDesc.Value->DestBuffer);
    c.m_pDesc.destBufferKey = info.ResourceKey;
    c.m_pDesc.destBufferOffset = info.Offset;
  }
  for (unsigned i = 0; i < c.m_NumSourceAccelerationStructures.Value; ++i) {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pSourceAccelerationStructureData.Value[i]);
    c.m_pSourceAccelerationStructureData.InterfaceKeys[i] = info.ResourceKey;
    c.m_pSourceAccelerationStructureData.Offsets[i] = info.Offset;
  }
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandList4CopyRaytracingAccelerationStructureCommand& c) {
  {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_DestAccelerationStructureData.Value, true);
    c.m_DestAccelerationStructureData.InterfaceKey = info.ResourceKey;
    c.m_DestAccelerationStructureData.Offset = info.Offset;
  }
  {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_SourceAccelerationStructureData.Value, true);
    c.m_SourceAccelerationStructureData.InterfaceKey = info.ResourceKey;
    c.m_SourceAccelerationStructureData.Offset = info.Offset;
  }
}

void CaptureCustomizationLayer::Pre(ID3D12GraphicsCommandList4DispatchRaysCommand& c) {
  {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pDesc.Value->RayGenerationShaderRecord.StartAddress);
    c.m_pDesc.RayGenerationShaderRecordKey = info.ResourceKey;
    c.m_pDesc.RayGenerationShaderRecordOffset = info.Offset;
  }
  {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pDesc.Value->MissShaderTable.StartAddress);
    c.m_pDesc.MissShaderTableKey = info.ResourceKey;
    c.m_pDesc.MissShaderTableOffset = info.Offset;
  }
  {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pDesc.Value->HitGroupTable.StartAddress);
    c.m_pDesc.HitGroupTableKey = info.ResourceKey;
    c.m_pDesc.HitGroupTableOffset = info.Offset;
  }
  {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pDesc.Value->CallableShaderTable.StartAddress);
    c.m_pDesc.CallableShaderTableKey = info.ResourceKey;
    c.m_pDesc.CallableShaderTableOffset = info.Offset;
  }
}

void CaptureCustomizationLayer::Pre(
    ID3D12GraphicsCommandListPreviewConvertLinearAlgebraMatrixCommand& c) {
  if (c.m_pDesc.Value) {
    c.m_pDesc.DestKey.resize(c.m_DescCount.Value);
    c.m_pDesc.DestOffset.resize(c.m_DescCount.Value);
    c.m_pDesc.SourceKey.resize(c.m_DescCount.Value);
    c.m_pDesc.SourceOffset.resize(c.m_DescCount.Value);
    for (unsigned i = 0; i < c.m_DescCount.Value; ++i) {
      if (c.m_pDesc.Value[i].DataDesc.DestVA) {
        GpuAddressService::GpuAddressInfo info =
            m_Manager.GetGpuAddressService().GetGpuAddressInfo(c.m_pDesc.Value[i].DataDesc.DestVA);
        c.m_pDesc.DestKey[i] = info.ResourceKey;
        c.m_pDesc.DestOffset[i] = info.Offset;
      }
      if (c.m_pDesc.Value[i].DataDesc.SrcVA) {
        GpuAddressService::GpuAddressInfo info =
            m_Manager.GetGpuAddressService().GetGpuAddressInfo(c.m_pDesc.Value[i].DataDesc.SrcVA);
        c.m_pDesc.SourceKey[i] = info.ResourceKey;
        c.m_pDesc.SourceOffset[i] = info.Offset;
      }
    }
  }
}

void CaptureCustomizationLayer::Pre(
    ID3D12CommandListRaytracing2ExecuteIndirectRTASOperationsCommand& c) {
  if (!c.m_pDescs.Value) {
    return;
  }
  auto resolveGpuAddress = [&](D3D12_GPU_VIRTUAL_ADDRESS address, bool raytracingAS = false) {
    GpuAddressService::GpuAddressInfo info =
        m_Manager.GetGpuAddressService().GetGpuAddressInfo(address, raytracingAS);
    c.m_pDescs.DataKeys.push_back(info.ResourceKey);
    c.m_pDescs.DataOffsets.push_back(info.Offset);
  };

  for (unsigned i = 0; i < c.m_NumOperationDescs.Value; ++i) {
    const D3D12_RTAS_OPERATION_DESC& desc = c.m_pDescs.Value[i];
    if (!desc.pBatchedOperationData) {
      continue;
    }
    if (desc.Inputs.Type == D3D12_RTAS_OPERATION_TYPE_PARTITIONED_TLAS) {
      const D3D12_RTAS_PARTITIONED_TLAS_OPERATION_DATA& data = *desc.pPartitionedTlasOperationData;
      resolveGpuAddress(data.SourceAccelerationStructureData, true);
      resolveGpuAddress(data.DestAccelerationStructureData, true);
      resolveGpuAddress(data.ScratchAccelerationStructureData);
      resolveGpuAddress(data.IndirectPartitionedTlasOpCount);
      resolveGpuAddress(data.IndirectPartitionedTlasOps);
    } else {
      const D3D12_RTAS_BATCHED_OPERATION_DATA& data = *desc.pBatchedOperationData;
      resolveGpuAddress(data.BatchResultData, true);
      resolveGpuAddress(data.BatchScratchData);
      resolveGpuAddress(data.ResultAddressArray.StartAddress);
      resolveGpuAddress(data.ResultSizeArray.StartAddress);
      resolveGpuAddress(data.IndirectArgumentArray.StartAddress);
      resolveGpuAddress(data.IndirectArgumentArraySize);
      resolveGpuAddress(data.ToolsInfo);
    }
  }
}

void CaptureCustomizationLayer::Pre(ID3D12Resource3GetCastableFormatsCommand& c) {
  if (c.m_pCastableFormats.Value) {
    c.m_pCastableFormats.Size = c.m_Object.Value->GetCastableFormatsCount();
  }
}

void CaptureCustomizationLayer::Pre(ID3D12CommandListGpuCopyDescriptorsCopyDescriptorsCommand& c) {
  if (!c.m_pRanges.Value) {
    return;
  }
  for (unsigned i = 0; i < c.m_NumRanges.Value; ++i) {
    DescriptorHandleArgument<D3D12_GPU_DESCRIPTOR_HANDLE> destHandle{
        c.m_pRanges.Value[i].DestRangeStart};
    FillGpuDescriptorHandleArgument(destHandle, c.m_DescriptorHeapsType.Value);
    c.m_pRanges.DestHeapKeys[i] = destHandle.InterfaceKey;
    c.m_pRanges.DestIndexes[i] = destHandle.Index;

    DescriptorHandleArgument<D3D12_GPU_DESCRIPTOR_HANDLE> sourceHandle{
        c.m_pRanges.Value[i].SrcRangeStart};
    FillGpuDescriptorHandleArgument(sourceHandle, c.m_DescriptorHeapsType.Value);
    c.m_pRanges.SourceHeapKeys[i] = sourceHandle.InterfaceKey;
    c.m_pRanges.SourceIndexes[i] = sourceHandle.Index;
  }
}

void CaptureCustomizationLayer::Pre(INTC_D3D12_CreateDeviceExtensionContextCommand& c) {
  if (c.m_pExtensionAppInfo.Value) {
    c.m_pExtensionAppInfo.ApplicationName = c.m_pExtensionAppInfo.Value->pApplicationName;
    c.m_pExtensionAppInfo.EngineName = c.m_pExtensionAppInfo.Value->pEngineName;
  }
}

void CaptureCustomizationLayer::Pre(INTC_D3D12_CreateDeviceExtensionContext1Command& c) {
  if (c.m_pExtensionAppInfo.Value) {
    c.m_pExtensionAppInfo.ApplicationName = c.m_pExtensionAppInfo.Value->pApplicationName;
    c.m_pExtensionAppInfo.EngineName = c.m_pExtensionAppInfo.Value->pEngineName;
  }
}

void CaptureCustomizationLayer::Pre(INTC_D3D12_CreateDeviceExtensionContext2Command& c) {
  if (c.m_pExtensionAppInfo.Value) {
    c.m_pExtensionAppInfo.ApplicationName = c.m_pExtensionAppInfo.Value->pApplicationName;
    c.m_pExtensionAppInfo.EngineName = c.m_pExtensionAppInfo.Value->pEngineName;
  }
}

void CaptureCustomizationLayer::Pre(INTC_D3D12_SetApplicationInfoCommand& c) {
  if (c.m_pExtensionAppInfo.Value) {
    c.m_pExtensionAppInfo.ApplicationName = c.m_pExtensionAppInfo.Value->pApplicationName;
    c.m_pExtensionAppInfo.EngineName = c.m_pExtensionAppInfo.Value->pEngineName;
  }
}

void CaptureCustomizationLayer::Pre(INTC_D3D12_CreateComputePipelineStateCommand& c) {
  c.m_pDesc.Cs = c.m_pDesc.Value->CS.pShaderBytecode;
  c.m_pDesc.CompileOptions = c.m_pDesc.Value->CompileOptions;
  c.m_pDesc.InternalOptions = c.m_pDesc.Value->InternalOptions;
}

void CaptureCustomizationLayer::Pre(IDMLDeviceCreateBindingTableCommand& c) {
  if (!c.m_desc.Value) {
    return;
  }
  DescriptorHandleArgument<D3D12_CPU_DESCRIPTOR_HANDLE> cpuDescHandle = {
      c.m_desc.Value->CPUDescriptorHandle};
  FillCpuDescriptorHandleArgument(cpuDescHandle, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  c.m_desc.TableFields.CpuDescHandleKey = cpuDescHandle.InterfaceKey;
  c.m_desc.TableFields.CpuDescHandleIndex = cpuDescHandle.Index;

  DescriptorHandleArgument<D3D12_GPU_DESCRIPTOR_HANDLE> gpuDescHandle = {
      c.m_desc.Value->GPUDescriptorHandle};
  FillGpuDescriptorHandleArgument(gpuDescHandle, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  c.m_desc.TableFields.GpuDescHandleKey = gpuDescHandle.InterfaceKey;
  c.m_desc.TableFields.GpuDescHandleIndex = gpuDescHandle.Index;
}

void CaptureCustomizationLayer::Pre(IDMLBindingTableResetCommand& c) {
  DescriptorHandleArgument<D3D12_CPU_DESCRIPTOR_HANDLE> cpuDescHandle = {
      c.m_desc.Value->CPUDescriptorHandle};
  FillCpuDescriptorHandleArgument(cpuDescHandle, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  c.m_desc.TableFields.CpuDescHandleKey = cpuDescHandle.InterfaceKey;
  c.m_desc.TableFields.CpuDescHandleIndex = cpuDescHandle.Index;

  DescriptorHandleArgument<D3D12_GPU_DESCRIPTOR_HANDLE> gpuDescHandle = {
      c.m_desc.Value->GPUDescriptorHandle};
  FillGpuDescriptorHandleArgument(gpuDescHandle, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  c.m_desc.TableFields.GpuDescHandleKey = gpuDescHandle.InterfaceKey;
  c.m_desc.TableFields.GpuDescHandleIndex = gpuDescHandle.Index;
}

void CaptureCustomizationLayer::Pre(NvAPI_D3D12_BuildRaytracingAccelerationStructureExCommand& c) {
  {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pParams.Value->pDesc->destAccelerationStructureData, true);
    c.m_pParams.DestAccelerationStructureKey = info.ResourceKey;
    c.m_pParams.DestAccelerationStructureOffset = info.Offset;
  }
  if (c.m_pParams.Value->pDesc->sourceAccelerationStructureData) {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pParams.Value->pDesc->sourceAccelerationStructureData, true);
    c.m_pParams.SourceAccelerationStructureKey = info.ResourceKey;
    c.m_pParams.SourceAccelerationStructureOffset = info.Offset;
  }
  {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pParams.Value->pDesc->scratchAccelerationStructureData);
    c.m_pParams.ScratchAccelerationStructureKey = info.ResourceKey;
    c.m_pParams.ScratchAccelerationStructureOffset = info.Offset;
  }

  auto resolveInputsGpuAddress = [&](D3D12_GPU_VIRTUAL_ADDRESS address) {
    GpuAddressService::GpuAddressInfo info =
        m_Manager.GetGpuAddressService().GetGpuAddressInfo(address);
    c.m_pParams.InputKeys.push_back(info.ResourceKey);
    c.m_pParams.InputOffsets.push_back(info.Offset);
  };

  if (c.m_pParams.Value->pDesc->inputs.type ==
      D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL) {
    resolveInputsGpuAddress(c.m_pParams.Value->pDesc->inputs.instanceDescs);
  } else {
    for (unsigned i = 0; i < c.m_pParams.Value->pDesc->inputs.numDescs; ++i) {
      const NVAPI_D3D12_RAYTRACING_GEOMETRY_DESC_EX& desc =
          c.m_pParams.Value->pDesc->inputs.descsLayout == D3D12_ELEMENTS_LAYOUT_ARRAY
              ? *(NVAPI_D3D12_RAYTRACING_GEOMETRY_DESC_EX*)((char*)(c.m_pParams.Value->pDesc->inputs
                                                                        .pGeometryDescs) +
                                                            c.m_pParams.Value->pDesc->inputs
                                                                    .geometryDescStrideInBytes *
                                                                i)
              : *c.m_pParams.Value->pDesc->inputs.ppGeometryDescs[i];
      if (desc.type == NVAPI_D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES_EX) {
        resolveInputsGpuAddress(desc.triangles.Transform3x4);
        resolveInputsGpuAddress(desc.triangles.IndexBuffer);
        resolveInputsGpuAddress(desc.triangles.VertexBuffer.StartAddress);
      } else if (desc.type == NVAPI_D3D12_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS_EX) {
        resolveInputsGpuAddress(desc.aabbs.AABBs.StartAddress);
      } else if (desc.type == NVAPI_D3D12_RAYTRACING_GEOMETRY_TYPE_OMM_TRIANGLES_EX) {
        resolveInputsGpuAddress(desc.ommTriangles.triangles.Transform3x4);
        resolveInputsGpuAddress(desc.ommTriangles.triangles.IndexBuffer);
        resolveInputsGpuAddress(desc.ommTriangles.triangles.VertexBuffer.StartAddress);
        resolveInputsGpuAddress(
            desc.ommTriangles.ommAttachment.opacityMicromapIndexBuffer.StartAddress);
        resolveInputsGpuAddress(desc.ommTriangles.ommAttachment.opacityMicromapArray);
      } else if (desc.type == NVAPI_D3D12_RAYTRACING_GEOMETRY_TYPE_DMM_TRIANGLES_EX) {
        resolveInputsGpuAddress(desc.dmmTriangles.triangles.Transform3x4);
        resolveInputsGpuAddress(desc.dmmTriangles.triangles.IndexBuffer);
        resolveInputsGpuAddress(desc.dmmTriangles.triangles.VertexBuffer.StartAddress);
        resolveInputsGpuAddress(
            desc.dmmTriangles.dmmAttachment.triangleMicromapIndexBuffer.StartAddress);
        resolveInputsGpuAddress(
            desc.dmmTriangles.dmmAttachment.trianglePrimitiveFlagsBuffer.StartAddress);
        resolveInputsGpuAddress(
            desc.dmmTriangles.dmmAttachment.vertexBiasAndScaleBuffer.StartAddress);
        resolveInputsGpuAddress(
            desc.dmmTriangles.dmmAttachment.vertexDisplacementVectorBuffer.StartAddress);
        resolveInputsGpuAddress(desc.dmmTriangles.dmmAttachment.displacementMicromapArray);
      } else if (desc.type == NVAPI_D3D12_RAYTRACING_GEOMETRY_TYPE_SPHERES_EX) {
        resolveInputsGpuAddress(desc.spheres.vertexPositionBuffer.StartAddress);
        resolveInputsGpuAddress(desc.spheres.vertexRadiusBuffer.StartAddress);
        resolveInputsGpuAddress(desc.spheres.indexBuffer.StartAddress);
      } else if (desc.type == NVAPI_D3D12_RAYTRACING_GEOMETRY_TYPE_LSS_EX) {
        resolveInputsGpuAddress(desc.lss.vertexPositionBuffer.StartAddress);
        resolveInputsGpuAddress(desc.lss.vertexRadiusBuffer.StartAddress);
        resolveInputsGpuAddress(desc.lss.indexBuffer.StartAddress);
      }
    }
  }

  for (unsigned i = 0; i < c.m_pParams.Value->numPostbuildInfoDescs; ++i) {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pParams.Value->pPostbuildInfoDescs[i].DestBuffer);
    c.m_pParams.DestPostBuildBufferKeys.push_back(info.ResourceKey);
    c.m_pParams.DestPostBuildBufferOffsets.push_back(info.Offset);
  }
}

void CaptureCustomizationLayer::Pre(NvAPI_D3D12_BuildRaytracingOpacityMicromapArrayCommand& c) {
  if (c.m_pParams.Value->pDesc) {
    {
      GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
          c.m_pParams.Value->pDesc->destOpacityMicromapArrayData);
      c.m_pParams.DestOpacityMicromapArrayDataKey = info.ResourceKey;
      c.m_pParams.DestOpacityMicromapArrayDataOffset = info.Offset;
    }

    {
      GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
          c.m_pParams.Value->pDesc->inputs.inputBuffer);
      c.m_pParams.InputBufferKey = info.ResourceKey;
      c.m_pParams.InputBufferOffset = info.Offset;
    }

    {
      GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
          c.m_pParams.Value->pDesc->inputs.perOMMDescs.StartAddress);
      c.m_pParams.PerOMMDescsKey = info.ResourceKey;
      c.m_pParams.PerOMMDescsOffset = info.Offset;
    }

    {
      GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
          c.m_pParams.Value->pDesc->scratchOpacityMicromapArrayData);
      c.m_pParams.ScratchOpacityMicromapArrayDataKey = info.ResourceKey;
      c.m_pParams.ScratchOpacityMicromapArrayDataOffset = info.Offset;
    }
  }

  for (unsigned i = 0; i < c.m_pParams.Value->numPostbuildInfoDescs; ++i) {
    GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
        c.m_pParams.Value->pPostbuildInfoDescs[i].destBuffer);
    c.m_pParams.DestPostBuildBufferKeys.push_back(info.ResourceKey);
    c.m_pParams.DestPostBuildBufferOffsets.push_back(info.Offset);
  }
}

void CaptureCustomizationLayer::Pre(
    NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperationCommand& c) {
  if (c.m_pParams.Value && c.m_pParams.Value->pDesc) {
    {
      GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
          c.m_pParams.Value->pDesc->batchResultData);
      c.m_pParams.BatchResultDataKey = info.ResourceKey;
      c.m_pParams.BatchResultDataOffset = info.Offset;
    }

    {
      GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
          c.m_pParams.Value->pDesc->batchScratchData);
      c.m_pParams.BatchScratchDataKey = info.ResourceKey;
      c.m_pParams.BatchScratchDataOffset = info.Offset;
    }

    {
      GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
          c.m_pParams.Value->pDesc->destinationAddressArray.StartAddress);
      c.m_pParams.DestinationAddressArrayKey = info.ResourceKey;
      c.m_pParams.DestinationAddressArrayOffset = info.Offset;
    }

    {
      GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
          c.m_pParams.Value->pDesc->resultSizeArray.StartAddress);
      c.m_pParams.ResultSizeArrayKey = info.ResourceKey;
      c.m_pParams.ResultSizeArrayOffset = info.Offset;
    }

    {
      GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
          c.m_pParams.Value->pDesc->indirectArgArray.StartAddress);
      c.m_pParams.IndirectArgArrayKey = info.ResourceKey;
      c.m_pParams.IndirectArgArrayOffset = info.Offset;
    }

    {
      GpuAddressService::GpuAddressInfo info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(
          c.m_pParams.Value->pDesc->indirectArgCount);
      c.m_pParams.IndirectArgCountKey = info.ResourceKey;
      c.m_pParams.IndirectArgCountOffset = info.Offset;
    }
  }
}

void CaptureCustomizationLayer::Pre(NvAPI_D3D12_BuildRaytracingPartitionedTlasIndirectCommand& c) {
  auto& params = c.m_pParams;
  if (!params.Value || !params.Value->pDesc) {
    return;
  }
  if (!Configurator::Get().directx.recorder.storeAddressPinning) {
    static std::once_flag warning;
    std::call_once(warning, [] {
      LOG_WARNING << "NvAPI partitioned TLAS replay requires pinned addresses. "
                     "Record with DirectX.Recorder.StoreAddressPinning enabled.";
    });
  }
  const auto& desc = *params.Value->pDesc;
  auto resolveGpuAddress = [&](D3D12_GPU_VIRTUAL_ADDRESS address, ObjectKey& key, unsigned& offset,
                               bool raytracingAS = false) {
    auto info = m_Manager.GetGpuAddressService().GetGpuAddressInfo(address, raytracingAS);
    key = info.ResourceKey;
    offset = info.Offset;
  };
  resolveGpuAddress(desc.srcAccelerationStructureData, params.SourceKey, params.SourceOffset, true);
  resolveGpuAddress(desc.destAccelerationStructureData, params.DestKey, params.DestOffset, true);
  resolveGpuAddress(desc.scratchAccelerationStructureData, params.ScratchKey, params.ScratchOffset);
  resolveGpuAddress(desc.indirectOpCount, params.IndirectOpCountKey, params.IndirectOpCountOffset);
  resolveGpuAddress(desc.indirectOps, params.IndirectOpsKey, params.IndirectOpsOffset);
}

void CaptureCustomizationLayer::Post(IDStorageFactoryOpenFileCommand& c) {
  m_DirectStorageService.OpenFile(c);
}

void CaptureCustomizationLayer::Pre(IDStorageQueueEnqueueRequestCommand& c) {
  m_DirectStorageService.EnqueueRequest(c);
  m_DirectStorageService.BeginQueueCall(c.m_Object.Key, c.m_Object.Value);
}

void CaptureCustomizationLayer::Post(IDStorageQueueEnqueueRequestCommand& c) {
  m_DirectStorageService.EndQueueCall(c.m_Object.Key, c.m_Object.Value, c.Skip ? 0 : 1, c.ThreadId);
}

void CaptureCustomizationLayer::Pre(IDStorageQueue3EnqueueRequestsCommand& c) {
  m_DirectStorageService.EnqueueRequests(c);
  m_DirectStorageService.BeginQueueCall(c.m_Object.Key, c.m_Object.Value);
}

void CaptureCustomizationLayer::Post(IDStorageQueue3EnqueueRequestsCommand& c) {
  m_DirectStorageService.EndQueueCall(c.m_Object.Key, c.m_Object.Value,
                                      c.Skip ? 0 : c.m_numRequests.Value, c.ThreadId);
}

void CaptureCustomizationLayer::Pre(IDStorageQueueEnqueueStatusCommand& c) {
  m_DirectStorageService.BeginQueueCall(c.m_Object.Key, c.m_Object.Value);
}

void CaptureCustomizationLayer::Post(IDStorageQueueEnqueueStatusCommand& c) {
  m_DirectStorageService.EndQueueCall(c.m_Object.Key, c.m_Object.Value, c.Skip ? 0 : 1, c.ThreadId);
}

void CaptureCustomizationLayer::Pre(IDStorageQueueEnqueueSignalCommand& c) {
  m_DirectStorageService.BeginQueueCall(c.m_Object.Key, c.m_Object.Value);
}

void CaptureCustomizationLayer::Post(IDStorageQueueEnqueueSignalCommand& c) {
  m_DirectStorageService.EndQueueCall(c.m_Object.Key, c.m_Object.Value, c.Skip ? 0 : 1, c.ThreadId);
}

void CaptureCustomizationLayer::Pre(IDStorageQueue1EnqueueSetEventCommand& c) {
  m_DirectStorageService.BeginQueueCall(c.m_Object.Key, c.m_Object.Value);
}

void CaptureCustomizationLayer::Post(IDStorageQueue1EnqueueSetEventCommand& c) {
  m_DirectStorageService.EndQueueCall(c.m_Object.Key, c.m_Object.Value, c.Skip ? 0 : 1, c.ThreadId);
}

void CaptureCustomizationLayer::Pre(IDStorageQueueSubmitCommand& c) {
  m_DirectStorageService.BeginQueueCall(c.m_Object.Key, c.m_Object.Value);
}

void CaptureCustomizationLayer::Post(IDStorageQueueSubmitCommand& c) {
  m_DirectStorageService.EndQueueCall(c.m_Object.Key, c.m_Object.Value, 0, c.ThreadId);
}

void CaptureCustomizationLayer::Pre(xefgSwapChainD3D12InitFromSwapChainCommand& c) {
  LOG_INFO << "xefgSwapChainD3D12InitFromSwapChainCommand: pApplicaitonSwapChain: "
           << c.m_pInitParams.Value->pApplicationSwapChain;
  IDXGISwapChain* swapChain = c.m_pInitParams.Value->pApplicationSwapChain;
  IUnknownWrapper* wrapper = m_Manager.FindWrapper(swapChain);
  if (wrapper) {
    m_Manager.RemoveWrapper(wrapper);
    delete wrapper;
  }
}

void CaptureCustomizationLayer::Pre(xefgSwapChainD3D12InitFromSwapChainDescCommand& c) {
  RECT rect;
  BOOL ret = GetClientRect(c.m_hWnd.Value, &rect);
  GITS_ASSERT(ret);

  CreateWindowMetaCommand createWindowCommand(c.ThreadId);
  createWindowCommand.Key = m_Manager.CreateCommandKey();
  createWindowCommand.m_hWnd.Value = c.m_hWnd.Value;
  createWindowCommand.m_width.Value = rect.right - rect.left;
  createWindowCommand.m_height.Value = rect.bottom - rect.top;
  createWindowCommand.m_width.Value = std::max(
      static_cast<unsigned>(createWindowCommand.m_width.Value), c.m_pSwapChainDesc.Value->Width);
  createWindowCommand.m_height.Value = std::max(
      static_cast<unsigned>(createWindowCommand.m_height.Value), c.m_pSwapChainDesc.Value->Height);

  m_Recorder.Record(createWindowCommand.Key, new CreateWindowMetaSerializer(createWindowCommand));
}

void CaptureCustomizationLayer::FillGpuAddressArgument(D3D12_GPU_VIRTUAL_ADDRESS_Argument& arg) {
  if (arg.Value) {
    GpuAddressService::GpuAddressInfo info =
        m_Manager.GetGpuAddressService().GetGpuAddressInfo(arg.Value);
    arg.InterfaceKey = info.ResourceKey;
    arg.Offset = info.Offset;
  }
}

void CaptureCustomizationLayer::FillGpuDescriptorHandleArgument(
    DescriptorHandleArgument<D3D12_GPU_DESCRIPTOR_HANDLE>& arg,
    D3D12_DESCRIPTOR_HEAP_TYPE heapType) {

  CaptureDescriptorHandleService::HandleInfo info =
      m_Manager.GetDescriptorHandleService().GetDescriptorHandleInfo(
          heapType, CaptureDescriptorHandleService::HandleType::GpuHandle, arg.Value.ptr);

  arg.InterfaceKey = info.InterfaceKey;
  arg.Index = info.Index;
}

void CaptureCustomizationLayer::FillCpuDescriptorHandleArgument(
    DescriptorHandleArgument<D3D12_CPU_DESCRIPTOR_HANDLE>& arg,
    D3D12_DESCRIPTOR_HEAP_TYPE heapType) {

  CaptureDescriptorHandleService::HandleInfo info =
      m_Manager.GetDescriptorHandleService().GetDescriptorHandleInfo(
          heapType, CaptureDescriptorHandleService::HandleType::CpuHandle, arg.Value.ptr);

  arg.InterfaceKey = info.InterfaceKey;
  arg.Index = info.Index;
}

void CaptureCustomizationLayer::Post(ID3D12ObjectSetPrivateDataInterfaceCommand& c) {
  m_DestructionCallbackService.PostSetPrivateDataInterface(c);
}

void CaptureCustomizationLayer::Post(IDXGIObjectSetPrivateDataInterfaceCommand& c) {
  m_DestructionCallbackService.PostSetPrivateDataInterface(c);
}

void CaptureCustomizationLayer::Pre(ID3DDestructionNotifierRegisterDestructionCallbackCommand& c) {
  m_DestructionCallbackService.PreRegisterDestructionCallback(c);
}

void CaptureCustomizationLayer::Post(ID3DDestructionNotifierRegisterDestructionCallbackCommand& c) {
  m_DestructionCallbackService.PostRegisterDestructionCallback(c);
}

} // namespace DirectX
} // namespace gits

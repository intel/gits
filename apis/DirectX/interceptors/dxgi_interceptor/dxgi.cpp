// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "d3d12RecorderInterface.h"
#include "gitsLoader.h"

#include <string>
#include <filesystem>
#include <fstream>
#include <cassert>
#include <detours.h>

gits::DirectX::DXGIDispatchTable g_dispatchTableSystem;
gits::DirectX::DXGIDispatchTable g_dispatchTableWrapper;

using ApplyCompatResolutionQuirkingPtr = void(WINAPI*)(UINT* width, UINT* height);
using CompatStringPtr = HRESULT(WINAPI*)(const char* name, SIZE_T* size, char* value, bool unknown);
using CompatValuePtr = BOOL(WINAPI*)(const char* name, UINT64* value);
using DXGIDumpJournalPtr = void(WINAPI*)(void* outputFunction);
using PIXBeginCapturePtr = HRESULT(WINAPI*)(DWORD captureFlags, const void* captureParameters);
using PIXEndCapturePtr = HRESULT(WINAPI*)(BOOL discard);
using PIXGetCaptureStatePtr = DWORD(WINAPI*)();
using SetAppCompatStringPointerPtr = void(WINAPI*)(SIZE_T bufferLength, const char* compatString);
using UpdateHMDEmulationStatusPtr = HRESULT(WINAPI*)(bool enabled);
using DXGID3D10CreateDevicePtr = HRESULT(WINAPI*)(HMODULE d3d10Core,
                                                  IDXGIFactory* factory,
                                                  IDXGIAdapter* adapter,
                                                  UINT flags,
                                                  const D3D_FEATURE_LEVEL* featureLevels,
                                                  UINT featureLevelCount,
                                                  void** device);
using DXGID3D10CreateLayeredDevicePtr =
    HRESULT(WINAPI*)(IDXGIAdapter* adapter, UINT flags, void* unknown, REFIID riid, void** device);
using DXGID3D10GetLayeredDeviceSizePtr = SIZE_T(WINAPI*)(const void* layers, UINT numLayers);
using DXGID3D10RegisterLayersPtr = HRESULT(WINAPI*)(const void* layers, UINT numLayers);
using DXGIReportAdapterConfigurationPtr = HRESULT(WINAPI*)(void* configuration);

struct DXGIDispatchTableForwarded {
  decltype(DXGIDisableVBlankVirtualization)* DXGIDisableVBlankVirtualization{nullptr};
  decltype(DXGIGetDebugInterface)* DXGIGetDebugInterface{nullptr};
  ApplyCompatResolutionQuirkingPtr ApplyCompatResolutionQuirking{};
  CompatStringPtr CompatString{};
  CompatValuePtr CompatValue{};
  DXGIDumpJournalPtr DXGIDumpJournal{};
  PIXBeginCapturePtr PIXBeginCapture{};
  PIXEndCapturePtr PIXEndCapture{};
  PIXGetCaptureStatePtr PIXGetCaptureState{};
  SetAppCompatStringPointerPtr SetAppCompatStringPointer{};
  UpdateHMDEmulationStatusPtr UpdateHMDEmulationStatus{};
  DXGID3D10CreateDevicePtr DXGID3D10CreateDevice{};
  DXGID3D10CreateLayeredDevicePtr DXGID3D10CreateLayeredDevice{};
  DXGID3D10GetLayeredDeviceSizePtr DXGID3D10GetLayeredDeviceSize{};
  DXGID3D10RegisterLayersPtr DXGID3D10RegisterLayers{};
  DXGIReportAdapterConfigurationPtr DXGIReportAdapterConfiguration{};
};
DXGIDispatchTableForwarded g_dispatchTableForwarded;

HMODULE g_systemDll{0};
std::unique_ptr<gits::CGitsLoader> g_gitsLoader;

bool g_appCompatStringPending{false};
SIZE_T g_appCompatStringBufferLength{0};
const char* g_appCompatString{nullptr};

void initializeForwardedDispatchTable() {
  g_dispatchTableForwarded.DXGIDisableVBlankVirtualization =
      reinterpret_cast<decltype(DXGIDisableVBlankVirtualization)*>(
          GetProcAddress(g_systemDll, "DXGIDisableVBlankVirtualization"));
  g_dispatchTableForwarded.DXGIGetDebugInterface =
      reinterpret_cast<decltype(DXGIGetDebugInterface)*>(
          GetProcAddress(g_systemDll, "DXGIGetDebugInterface"));
  g_dispatchTableForwarded.ApplyCompatResolutionQuirking =
      reinterpret_cast<ApplyCompatResolutionQuirkingPtr>(
          GetProcAddress(g_systemDll, "ApplyCompatResolutionQuirking"));
  g_dispatchTableForwarded.CompatString =
      reinterpret_cast<CompatStringPtr>(GetProcAddress(g_systemDll, "CompatString"));
  g_dispatchTableForwarded.CompatValue =
      reinterpret_cast<CompatValuePtr>(GetProcAddress(g_systemDll, "CompatValue"));
  g_dispatchTableForwarded.DXGIDumpJournal =
      reinterpret_cast<DXGIDumpJournalPtr>(GetProcAddress(g_systemDll, "DXGIDumpJournal"));
  g_dispatchTableForwarded.PIXBeginCapture =
      reinterpret_cast<PIXBeginCapturePtr>(GetProcAddress(g_systemDll, "PIXBeginCapture"));
  g_dispatchTableForwarded.PIXEndCapture =
      reinterpret_cast<PIXEndCapturePtr>(GetProcAddress(g_systemDll, "PIXEndCapture"));
  g_dispatchTableForwarded.PIXGetCaptureState =
      reinterpret_cast<PIXGetCaptureStatePtr>(GetProcAddress(g_systemDll, "PIXGetCaptureState"));
  g_dispatchTableForwarded.SetAppCompatStringPointer =
      reinterpret_cast<SetAppCompatStringPointerPtr>(
          GetProcAddress(g_systemDll, "SetAppCompatStringPointer"));
  g_dispatchTableForwarded.UpdateHMDEmulationStatus = reinterpret_cast<UpdateHMDEmulationStatusPtr>(
      GetProcAddress(g_systemDll, "UpdateHMDEmulationStatus"));
  g_dispatchTableForwarded.DXGID3D10CreateDevice = reinterpret_cast<DXGID3D10CreateDevicePtr>(
      GetProcAddress(g_systemDll, "DXGID3D10CreateDevice"));
  g_dispatchTableForwarded.DXGID3D10CreateLayeredDevice =
      reinterpret_cast<DXGID3D10CreateLayeredDevicePtr>(
          GetProcAddress(g_systemDll, "DXGID3D10CreateLayeredDevice"));
  g_dispatchTableForwarded.DXGID3D10GetLayeredDeviceSize =
      reinterpret_cast<DXGID3D10GetLayeredDeviceSizePtr>(
          GetProcAddress(g_systemDll, "DXGID3D10GetLayeredDeviceSize"));
  g_dispatchTableForwarded.DXGID3D10RegisterLayers = reinterpret_cast<DXGID3D10RegisterLayersPtr>(
      GetProcAddress(g_systemDll, "DXGID3D10RegisterLayers"));
  g_dispatchTableForwarded.DXGIReportAdapterConfiguration =
      reinterpret_cast<DXGIReportAdapterConfigurationPtr>(
          GetProcAddress(g_systemDll, "DXGIReportAdapterConfiguration"));

  if (g_appCompatStringPending && g_dispatchTableForwarded.SetAppCompatStringPointer) {
    g_dispatchTableForwarded.SetAppCompatStringPointer(g_appCompatStringBufferLength,
                                                       g_appCompatString);
  }
}

void initializeDispatchTable() {
  static bool s_initialized = false;
  if (s_initialized) {
    return;
  }
  s_initialized = true;

  g_systemDll = LoadLibrary("C:\\Windows\\System32\\dxgi.dll");
  assert(g_systemDll);

  initializeForwardedDispatchTable();

  g_dispatchTableSystem.CreateDXGIFactory = reinterpret_cast<decltype(CreateDXGIFactory)*>(
      GetProcAddress(g_systemDll, "CreateDXGIFactory"));

  g_dispatchTableSystem.CreateDXGIFactory1 = reinterpret_cast<decltype(CreateDXGIFactory1)*>(
      GetProcAddress(g_systemDll, "CreateDXGIFactory1"));

  g_dispatchTableSystem.CreateDXGIFactory2 = reinterpret_cast<decltype(CreateDXGIFactory2)*>(
      GetProcAddress(g_systemDll, "CreateDXGIFactory2"));

  g_dispatchTableSystem.DXGIDeclareAdapterRemovalSupport =
      reinterpret_cast<decltype(DXGIDeclareAdapterRemovalSupport)*>(
          GetProcAddress(g_systemDll, "DXGIDeclareAdapterRemovalSupport"));

  g_dispatchTableSystem.DXGIGetDebugInterface1 =
      reinterpret_cast<decltype(DXGIGetDebugInterface1)*>(
          GetProcAddress(g_systemDll, "DXGIGetDebugInterface1"));
}

void hookDxgi() {
  static bool s_initialized = false;
  if (s_initialized) {
    return;
  }
  s_initialized = true;

  initializeDispatchTable();

  LONG ret = DetourTransactionBegin();
  assert(ret == NO_ERROR);

  ret = DetourUpdateThread(GetCurrentThread());
  assert(ret == NO_ERROR);

  ret = DetourAttach(&g_dispatchTableSystem.CreateDXGIFactory, CreateDXGIFactory);
  assert(ret == NO_ERROR);
  ret = DetourAttach(&g_dispatchTableSystem.CreateDXGIFactory1, CreateDXGIFactory1);
  assert(ret == NO_ERROR);
  ret = DetourAttach(&g_dispatchTableSystem.CreateDXGIFactory2, CreateDXGIFactory2);
  assert(ret == NO_ERROR);
  ret = DetourAttach(&g_dispatchTableSystem.DXGIDeclareAdapterRemovalSupport,
                     DXGIDeclareAdapterRemovalSupport);
  assert(ret == NO_ERROR);
  ret = DetourAttach(&g_dispatchTableSystem.DXGIGetDebugInterface1, DXGIGetDebugInterface1);
  assert(ret == NO_ERROR);

  ret = DetourTransactionCommit();
  assert(ret == NO_ERROR);
}

void initialize() {
  static bool s_initialized = false;
  if (s_initialized) {
    return;
  }
  s_initialized = true;

  g_gitsLoader = std::make_unique<gits::CGitsLoader>("GITSRecorderD3D12");

  initializeDispatchTable();

  auto* recorderWrapper =
      reinterpret_cast<gits::DirectX::IRecorderWrapper*>(g_gitsLoader->GetRecorderWrapperPtr());
  recorderWrapper->ExchangeDXGIDispatchTables(g_dispatchTableSystem, g_dispatchTableWrapper);
}

HRESULT WINAPI CreateDXGIFactory(REFIID riid, void** ppFactory) {
  initialize();
  return g_dispatchTableWrapper.CreateDXGIFactory(riid, ppFactory);
}

HRESULT WINAPI CreateDXGIFactory1(REFIID riid, void** ppFactory) {
  initialize();
  return g_dispatchTableWrapper.CreateDXGIFactory1(riid, ppFactory);
}

HRESULT WINAPI CreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory) {
  initialize();
  return g_dispatchTableWrapper.CreateDXGIFactory2(Flags, riid, ppFactory);
}

HRESULT WINAPI DXGIDeclareAdapterRemovalSupport() {
  initialize();
  return g_dispatchTableWrapper.DXGIDeclareAdapterRemovalSupport();
}

HRESULT WINAPI DXGIDisableVBlankVirtualization() {
  return g_dispatchTableForwarded.DXGIDisableVBlankVirtualization();
}

HRESULT WINAPI DXGIGetDebugInterface(REFIID riid, void** pDebug) {
  return g_dispatchTableForwarded.DXGIGetDebugInterface(riid, pDebug);
}

void WINAPI ApplyCompatResolutionQuirking(UINT* width, UINT* height) {
  g_dispatchTableForwarded.ApplyCompatResolutionQuirking(width, height);
}

HRESULT WINAPI CompatString(const char* name, SIZE_T* size, char* value, bool unknown) {
  return g_dispatchTableForwarded.CompatString(name, size, value, unknown);
}

BOOL WINAPI CompatValue(const char* name, UINT64* value) {
  return g_dispatchTableForwarded.CompatValue(name, value);
}

void WINAPI DXGIDumpJournal(void* outputFunction) {
  g_dispatchTableForwarded.DXGIDumpJournal(outputFunction);
}

HRESULT WINAPI PIXBeginCapture(DWORD captureFlags, const void* captureParameters) {
  return g_dispatchTableForwarded.PIXBeginCapture(captureFlags, captureParameters);
}

HRESULT WINAPI PIXEndCapture(BOOL discard) {
  return g_dispatchTableForwarded.PIXEndCapture(discard);
}

DWORD WINAPI PIXGetCaptureState() {
  return g_dispatchTableForwarded.PIXGetCaptureState();
}

void WINAPI SetAppCompatStringPointer(SIZE_T bufferLength, const char* compatString) {
  if (!g_dispatchTableForwarded.SetAppCompatStringPointer) {
    g_appCompatStringBufferLength = bufferLength;
    g_appCompatString = compatString;
    g_appCompatStringPending = true;
    return;
  }
  g_dispatchTableForwarded.SetAppCompatStringPointer(bufferLength, compatString);
}

HRESULT WINAPI UpdateHMDEmulationStatus(bool enabled) {
  return g_dispatchTableForwarded.UpdateHMDEmulationStatus(enabled);
}

HRESULT WINAPI DXGID3D10CreateDevice(HMODULE d3d10Core,
                                     IDXGIFactory* factory,
                                     IDXGIAdapter* adapter,
                                     UINT flags,
                                     const D3D_FEATURE_LEVEL* featureLevels,
                                     UINT featureLevelCount,
                                     void** device) {
  return g_dispatchTableForwarded.DXGID3D10CreateDevice(d3d10Core, factory, adapter, flags,
                                                        featureLevels, featureLevelCount, device);
}

HRESULT WINAPI DXGID3D10CreateLayeredDevice(
    IDXGIAdapter* adapter, UINT flags, void* unknown, REFIID riid, void** device) {
  return g_dispatchTableForwarded.DXGID3D10CreateLayeredDevice(adapter, flags, unknown, riid,
                                                               device);
}

SIZE_T WINAPI DXGID3D10GetLayeredDeviceSize(const void* layers, UINT numLayers) {
  return g_dispatchTableForwarded.DXGID3D10GetLayeredDeviceSize(layers, numLayers);
}

HRESULT WINAPI DXGID3D10RegisterLayers(const void* layers, UINT numLayers) {
  return g_dispatchTableForwarded.DXGID3D10RegisterLayers(layers, numLayers);
}

HRESULT WINAPI DXGIReportAdapterConfiguration(void* configuration) {
  return g_dispatchTableForwarded.DXGIReportAdapterConfiguration(configuration);
}

HRESULT WINAPI DXGIGetDebugInterface1(UINT Flags, REFIID riid, void** pDebug) {
  initialize();
  return g_dispatchTableWrapper.DXGIGetDebugInterface1(Flags, riid, pDebug);
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {

  switch (fdwReason) {
  case DLL_PROCESS_ATTACH:
    hookDxgi();
    break;
  case DLL_PROCESS_DETACH:
    if (!lpvReserved) {
      if (g_systemDll) {
        FreeLibrary(g_systemDll);
      }
      g_gitsLoader.reset();
    }
    break;
  }
  return TRUE;
}

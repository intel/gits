// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "dstorageInterception.h"
#include "d3d12RecorderInterface.h"

#include <cassert>
#include <mutex>
#include <detours.h>
#include <winternl.h>

namespace gits {
namespace DirectX {

static DStorageDispatchTable g_DStorageDispatchTableSystem{};
static DStorageDispatchTable g_DStorageDispatchTableWrapper{};
static GetRecorderWrapperFunction g_GetRecorderWrapper{};

static void InitializeDStorage() {
  static std::once_flag s_initialized;
  std::call_once(s_initialized, [] {
    g_GetRecorderWrapper()->ExchangeDStorageDispatchTables(g_DStorageDispatchTableSystem,
                                                           g_DStorageDispatchTableWrapper);
  });
}

static HRESULT WINAPI DStorageSetConfigurationHook(DSTORAGE_CONFIGURATION const* configuration) {
  InitializeDStorage();
  return g_DStorageDispatchTableWrapper.DStorageSetConfiguration(configuration);
}

static HRESULT WINAPI DStorageSetConfiguration1Hook(DSTORAGE_CONFIGURATION1 const* configuration) {
  InitializeDStorage();
  return g_DStorageDispatchTableWrapper.DStorageSetConfiguration1(configuration);
}

static HRESULT WINAPI DStorageSetConfiguration2Hook(DSTORAGE_CONFIGURATION2 const* configuration) {
  InitializeDStorage();
  return g_DStorageDispatchTableWrapper.DStorageSetConfiguration2(configuration);
}

static HRESULT WINAPI DStorageGetFactoryHook(REFIID riid, void** ppv) {
  InitializeDStorage();
  return g_DStorageDispatchTableWrapper.DStorageGetFactory(riid, ppv);
}

static HRESULT WINAPI DStorageCreateCompressionCodecHook(DSTORAGE_COMPRESSION_FORMAT format,
                                                         UINT32 numThreads,
                                                         REFIID riid,
                                                         void** ppv) {
  InitializeDStorage();
  return g_DStorageDispatchTableWrapper.DStorageCreateCompressionCodec(format, numThreads, riid,
                                                                       ppv);
}

template <typename T>
static void AttachHook(T*& systemFunction, T* hook) {
  if (!systemFunction) {
    return;
  }
  LONG ret = DetourAttach(&systemFunction, hook);
  assert(ret == NO_ERROR);
}

// Called under the loader lock, so it must not load libraries or initialize the recorder
static void HookDStorage(HMODULE dstorageDll) {
  static bool s_initialized = false;
  if (s_initialized) {
    return;
  }
  s_initialized = true;

  // Hooks point into dstorage.dll, so it must stay loaded until the process exits
  HMODULE pinnedDll{};
  BOOL pinned =
      GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(dstorageDll), &pinnedDll);
  assert(pinned);

  g_DStorageDispatchTableSystem.DStorageSetConfiguration =
      reinterpret_cast<decltype(DStorageSetConfiguration)*>(
          GetProcAddress(dstorageDll, "DStorageSetConfiguration"));
  g_DStorageDispatchTableSystem.DStorageSetConfiguration1 =
      reinterpret_cast<decltype(DStorageSetConfiguration1)*>(
          GetProcAddress(dstorageDll, "DStorageSetConfiguration1"));
  g_DStorageDispatchTableSystem.DStorageSetConfiguration2 =
      reinterpret_cast<decltype(DStorageSetConfiguration2)*>(
          GetProcAddress(dstorageDll, "DStorageSetConfiguration2"));
  g_DStorageDispatchTableSystem.DStorageGetFactory =
      reinterpret_cast<decltype(DStorageGetFactory)*>(
          GetProcAddress(dstorageDll, "DStorageGetFactory"));
  g_DStorageDispatchTableSystem.DStorageCreateCompressionCodec =
      reinterpret_cast<decltype(DStorageCreateCompressionCodec)*>(
          GetProcAddress(dstorageDll, "DStorageCreateCompressionCodec"));

  LONG ret = DetourTransactionBegin();
  assert(ret == NO_ERROR);

  ret = DetourUpdateThread(GetCurrentThread());
  assert(ret == NO_ERROR);

  AttachHook(g_DStorageDispatchTableSystem.DStorageSetConfiguration, DStorageSetConfigurationHook);
  AttachHook(g_DStorageDispatchTableSystem.DStorageSetConfiguration1,
             DStorageSetConfiguration1Hook);
  AttachHook(g_DStorageDispatchTableSystem.DStorageSetConfiguration2,
             DStorageSetConfiguration2Hook);
  AttachHook(g_DStorageDispatchTableSystem.DStorageGetFactory, DStorageGetFactoryHook);
  AttachHook(g_DStorageDispatchTableSystem.DStorageCreateCompressionCodec,
             DStorageCreateCompressionCodecHook);

  ret = DetourTransactionCommit();
  assert(ret == NO_ERROR);
}

struct LdrDllNotificationData {
  ULONG Flags;
  const UNICODE_STRING* FullDllName;
  const UNICODE_STRING* BaseDllName;
  PVOID DllBase;
  ULONG SizeOfImage;
};
using LdrDllNotificationFunction = VOID(CALLBACK*)(ULONG reason,
                                                   const LdrDllNotificationData* data,
                                                   PVOID context);
using LdrRegisterDllNotificationPtr = NTSTATUS(NTAPI*)(ULONG flags,
                                                       LdrDllNotificationFunction callback,
                                                       PVOID context,
                                                       PVOID* cookie);
constexpr ULONG LDR_DLL_NOTIFICATION_REASON_LOADED = 1;

static VOID CALLBACK OnDllNotification(ULONG reason,
                                       const LdrDllNotificationData* data,
                                       PVOID context) {
  if (reason != LDR_DLL_NOTIFICATION_REASON_LOADED) {
    return;
  }
  const UNICODE_STRING* name = data->BaseDllName;
  if (CompareStringOrdinal(name->Buffer, name->Length / sizeof(WCHAR), L"dstorage.dll", -1, TRUE) ==
      CSTR_EQUAL) {
    HookDStorage(static_cast<HMODULE>(data->DllBase));
  }
}

void InterceptDStorage(GetRecorderWrapperFunction getRecorderWrapper) {
  g_GetRecorderWrapper = getRecorderWrapper;

  HMODULE dstorageDll = GetModuleHandle("dstorage.dll");
  if (dstorageDll) {
    HookDStorage(dstorageDll);
    return;
  }

  auto registerDllNotification = reinterpret_cast<LdrRegisterDllNotificationPtr>(
      GetProcAddress(GetModuleHandle("ntdll.dll"), "LdrRegisterDllNotification"));
  assert(registerDllNotification);
  PVOID cookie{};
  NTSTATUS status = registerDllNotification(0, OnDllNotification, nullptr, &cookie);
  assert(status == 0);
}

} // namespace DirectX
} // namespace gits

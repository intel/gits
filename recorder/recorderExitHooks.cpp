// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "platform.h"
#include "tools_lite.h"
#include "messageBus.h"
#include "log.h"

#ifdef GITS_PLATFORM_WINDOWS
#include <Windows.h>

// Following is a hack to allow for graceful termination of GITS recorder.
// GITS recorder spawns threads to offload IO from application thread.
// This causes problems for cases where stream is recorded until the end
// of the application, because ExitProcess in first kills all threads
// other then current thread and then calls DLL main functions of loaded
// modules. GITS can't handle such situation correctly because threads are
// terminated without a chance to leave consistent state - in general
// cleanup after them will be impossible from DLL main function.
// To work around, we overwrite ExitProcess function with a to jump
// to our custom procedure which deals with GITS shutdown when its still
// possible cleanly.
char exitProcessHead[12];
FARPROC exitProcessAddr;

void STDCALL GitsExitProcess(UINT uExitCode) {
  gits::MessageBus::get().publish({gits::PUBLISHER_RECORDER, gits::TOPIC_PROGRAM_EXIT},
                                  std::make_shared<gits::ProgramMessage>());
  LOG_INFO << "Recording done";

  // Restore code of ExitProcess, now that we intercepted it.
  DWORD oldProtect;
  VirtualProtect(exitProcessAddr, 32, PAGE_EXECUTE_READWRITE, &oldProtect);
  std::copy_n(exitProcessHead, sizeof(exitProcessHead), (char*)exitProcessAddr);
  VirtualProtect(exitProcessAddr, 32, oldProtect, &oldProtect);

  ExitProcess(uExitCode);
}

char terminateProcessHead[12];
FARPROC terminateProcessAddr;

namespace {

void RestoreTerminateProcess();
void InstrumentTerminateProcess();

} // namespace

void STDCALL GitsTerminateProcess(_In_ HANDLE hProcess, _In_ UINT uExitCode) {
  if (GetProcessId(hProcess) == GetCurrentProcessId()) {
    gits::MessageBus::get().publish({gits::PUBLISHER_RECORDER, gits::TOPIC_PROGRAM_EXIT},
                                    std::make_shared<gits::ProgramMessage>());
    LOG_INFO << "Recording done by TerminateProcess() ";
  }
  RestoreTerminateProcess();
  TerminateProcess(hProcess, uExitCode);
  InstrumentTerminateProcess();
}

namespace {

void routeEntryPoint(PROC src, PROC dst) {
#if defined GITS_ARCH_X86
  const int ptrOffset = 1;
  unsigned char routingCode[] = {0xB8, 0, 0, 0, 0, 0xFF, 0xE0};
#elif defined GITS_ARCH_X64
  const int ptrOffset = 2;
  unsigned char routingCode[] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
#endif
  void* addr_value = (void*)dst;
  unsigned char* addr = (unsigned char*)&addr_value;
  std::copy(addr, addr + sizeof(void*), &routingCode[ptrOffset]);
  std::copy(routingCode, routingCode + sizeof(routingCode), (unsigned char*)src);
}

void InstrumentExitProcess() {
  HMODULE kern = GetModuleHandle("Kernel32.dll");
  exitProcessAddr = GetProcAddress(kern, "ExitProcess");

  DWORD oldProtect;
  VirtualProtect(exitProcessAddr, 32, PAGE_EXECUTE_READWRITE, &oldProtect);
  // Save what we will overwrite.
  std::copy_n((char*)exitProcessAddr, sizeof(exitProcessHead), exitProcessHead);
  // Route to gits cleanup function.
  routeEntryPoint(exitProcessAddr, (PROC)&GitsExitProcess);
  VirtualProtect(exitProcessAddr, 32, oldProtect, &oldProtect);
}

void InstrumentTerminateProcess() {
  HMODULE kern = GetModuleHandle("Kernel32.dll");
  terminateProcessAddr = GetProcAddress(kern, "TerminateProcess");

  DWORD oldProtect;
  VirtualProtect(terminateProcessAddr, 32, PAGE_EXECUTE_READWRITE, &oldProtect);
  // Save what we will overwrite.
  std::copy_n((char*)terminateProcessAddr, sizeof(terminateProcessHead), terminateProcessHead);
  // Route to gits cleanup function.
  routeEntryPoint(terminateProcessAddr, (PROC)&GitsTerminateProcess);
  VirtualProtect(terminateProcessAddr, 32, oldProtect, &oldProtect);
}

void RestoreTerminateProcess() {
  DWORD oldProtect;
  VirtualProtect(terminateProcessAddr, 32, PAGE_EXECUTE_READWRITE, &oldProtect);
  std::copy_n(terminateProcessHead, sizeof(terminateProcessHead), (char*)terminateProcessAddr);
  VirtualProtect(terminateProcessAddr, 32, oldProtect, &oldProtect);
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
  switch (ul_reason_for_call) {
  case DLL_PROCESS_ATTACH:
    InstrumentExitProcess();
    InstrumentTerminateProcess();
    break;
  case DLL_THREAD_ATTACH:
    break;
  case DLL_THREAD_DETACH:
    break;
  case DLL_PROCESS_DETACH:
    break;
  }
  return TRUE;
}

#elif defined GITS_PLATFORM_LINUX
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <mutex>

#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

// Linux counterpart of the ExitProcess instrumentation. exit() is routed to the GITS shutdown
// before it runs the exit handlers and the destructors of static objects, so the recorder, its
// plugins and MessageBus are still alive. _exit/_Exit skip those, so they are routed too.
namespace {

// Serializes finishing the recording and ending the process, so a second exiting thread waits
// until the stream is closed and the process ends. Recursive, so exiting while the stream is
// closed on the same thread does not deadlock.
std::recursive_mutex g_FinalizeMutex;
bool g_RecordingFinished = false;
pid_t g_RecordingProcessId = 0;
// Set without the mutex, which a thread closing the stream can hold.
std::atomic<bool> g_QuickExit = false;
// Set once exit() runs, with its status.
std::atomic<bool> g_ProcessExiting = false;
std::atomic<int> g_ExitStatus = 0;

void FinishRecordingUnlocked() {
  if (g_RecordingFinished) {
    return;
  }
  g_RecordingFinished = true;

  gits::MessageBus::get().publish({gits::PUBLISHER_RECORDER, gits::TOPIC_PROGRAM_EXIT},
                                  std::make_shared<gits::ProgramMessage>());
  LOG_INFO << "Recording done";
}

#if defined GITS_ARCH_X64
// movabs rax, imm64; jmp rax
constexpr size_t EXIT_PATCH_SIZE = 12;
#elif defined GITS_ARCH_A64
// ldr x16, #8; br x16; .quad imm64. x16 is the intra-procedure-call scratch register, and BTI
// landing pads accept br through it.
constexpr size_t EXIT_PATCH_SIZE = 16;
#else
#error "Linux exit hooks are not implemented for this architecture"
#endif

// libc .text is mapped r-x; temporarily elevate to rwx only while patching.
constexpr int LIBC_TEXT_PROT = PROT_READ | PROT_EXEC;
constexpr int PATCHABLE_TEXT_PROT = PROT_READ | PROT_WRITE | PROT_EXEC;

struct ExitHook {
  void* Address = nullptr;
  unsigned char Original[EXIT_PATCH_SIZE] = {};
  bool Installed = false;
};

ExitHook g_ProcessExitHook; // "exit"
ExitHook g_ExitHook;        // "_exit"
ExitHook g_ExitUpperHook;   // "_Exit"

// The instruction cache is not coherent with data writes on AArch64.
void WriteCode(void* dst, const void* src) {
  std::memcpy(dst, src, EXIT_PATCH_SIZE);
  auto* begin = static_cast<char*>(dst);
  __builtin___clear_cache(begin, begin + EXIT_PATCH_SIZE);
}

void RouteEntryPoint(void* src, void* dst) {
#if defined GITS_ARCH_X64
  const int ptrOffset = 2;
  unsigned char routingCode[EXIT_PATCH_SIZE] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
#elif defined GITS_ARCH_A64
  const int ptrOffset = 8;
  unsigned char routingCode[EXIT_PATCH_SIZE] = {};
  const uint32_t instructions[] = {0x58000050, 0xD61F0200};
  std::memcpy(routingCode, instructions, sizeof(instructions));
#endif
  auto addrValue = reinterpret_cast<uintptr_t>(dst);
  std::memcpy(&routingCode[ptrOffset], &addrValue, sizeof(void*));
  WriteCode(src, routingCode);
}

bool SetProtection(void* address, size_t size, int prot) {
  const long pageSize = sysconf(_SC_PAGESIZE);
  if (pageSize <= 0 || address == nullptr || size == 0) {
    return false;
  }
  auto start = reinterpret_cast<uintptr_t>(address) & ~(static_cast<uintptr_t>(pageSize) - 1);
  auto end = reinterpret_cast<uintptr_t>(address) + size;
  return mprotect(reinterpret_cast<void*>(start), end - start, prot) == 0;
}

// Runs when the library is loaded, before the logger is initialized, so it reports to stderr.
bool InstallExitHook(ExitHook& hook, const char* name, void* replacement) {
  void* address = dlsym(RTLD_DEFAULT, name);
  if (address == nullptr) {
    std::cerr << "GITS: Failed to find libc symbol for exit hook: " << name << std::endl;
    return false;
  }
  if (!SetProtection(address, EXIT_PATCH_SIZE, PATCHABLE_TEXT_PROT)) {
    std::cerr << "GITS: Failed to make libc " << name << " writable for exit hook" << std::endl;
    return false;
  }
  std::memcpy(hook.Original, address, EXIT_PATCH_SIZE);
  hook.Address = address;
  RouteEntryPoint(address, replacement);
  hook.Installed = SetProtection(address, EXIT_PATCH_SIZE, LIBC_TEXT_PROT);
  if (!hook.Installed) {
    std::cerr << "GITS: Failed to restore libc code page protection after exit hook patch"
              << std::endl;
    // Best effort: put original bytes back while still writable.
    WriteCode(address, hook.Original);
    return false;
  }
  return true;
}

// Returns false if the original code cannot be written back, so the libc entry still routes to
// the hook.
bool RemoveExitHook(ExitHook& hook) {
  if (!hook.Installed) {
    return true;
  }
  if (!SetProtection(hook.Address, EXIT_PATCH_SIZE, PATCHABLE_TEXT_PROT)) {
    return false;
  }
  WriteCode(hook.Address, hook.Original);
  hook.Installed = false;
  // Also runs when the library is unloaded, after the logger is destroyed.
  if (!SetProtection(hook.Address, EXIT_PATCH_SIZE, LIBC_TEXT_PROT)) {
    std::cerr << "GITS: Failed to restore libc code page protection after exit hook patch"
              << std::endl;
  }
  return true;
}

// The system call the real _exit and _Exit end the process with. Making it directly leaves their
// code patched, as another thread may be executing it.
[[noreturn]] void ExitProcessGroup(int status) {
  syscall(SYS_exit_group, status);
  __builtin_unreachable();
}

using LibcExitFn = void (*)(int);

// exit does not return, so the hook is not installed again.
void CallRealExit(ExitHook& hook, int status) {
  if (!RemoveExitHook(hook)) {
    // Calling the still routed entry would re-enter the hook.
    std::cerr << "GITS: Failed to restore libc exit; ending the process without running its exit "
                 "handlers"
              << std::endl;
    std::fflush(nullptr);
    ExitProcessGroup(status);
  }
  reinterpret_cast<LibcExitFn>(hook.Address)(status);
}

// Forked child: do not take the mutex (can deadlock after multithreaded fork()) or finalize.
// quick_exit(): GITS fatal errors end in it, possibly on a thread that closing the stream waits
// for, so the recording is not finished.
bool SkipFinish() {
  return getpid() != g_RecordingProcessId || g_QuickExit;
}

void GitsProcessExit(int status) {
  g_ExitStatus = status;
  g_ProcessExiting = true;
  if (!SkipFinish()) {
    std::lock_guard<std::recursive_mutex> lock(g_FinalizeMutex);
    FinishRecordingUnlocked();
  }
  // Without the mutex: the real exit() runs the exit handlers and then calls _exit.
  CallRealExit(g_ProcessExitHook, status);
}

void FinishAndExitProcessGroup(const char* name, int status) {
  if (SkipFinish()) {
    ExitProcessGroup(status);
  }

  std::lock_guard<std::recursive_mutex> lock(g_FinalizeMutex);
  // The real exit() ends in _exit; log only on the first finish path.
  if (!g_RecordingFinished) {
    LOG_INFO << "Closing recorder due to " << name << "(" << status << ")";
  }
  FinishRecordingUnlocked();
  ExitProcessGroup(status);
}

void GitsExit(int status) {
  FinishAndExitProcessGroup("_exit", status);
}

void GitsExitUpper(int status) {
  FinishAndExitProcessGroup("_Exit", status);
}

void MarkQuickExit() {
  g_QuickExit = true;
}

__attribute__((constructor)) void InstrumentLibcExits() {
  g_RecordingProcessId = getpid();
  if (std::at_quick_exit(MarkQuickExit) != 0) {
    std::cerr << "GITS: Cannot record safely without the quick_exit handler; aborting" << std::endl;
    std::abort();
  }
  if (!InstallExitHook(g_ProcessExitHook, "exit", reinterpret_cast<void*>(&GitsProcessExit))) {
    std::cerr << "GITS: Cannot record safely without the exit hook; aborting" << std::endl;
    std::abort();
  }
  if (!InstallExitHook(g_ExitHook, "_exit", reinterpret_cast<void*>(&GitsExit))) {
    std::cerr << "GITS: Cannot record safely without the _exit hook; aborting" << std::endl;
    std::abort();
  }
  // On many libcs these are aliases of the same function; hooking twice corrupts the restore path.
  void* const exitUpperAddr = dlsym(RTLD_DEFAULT, "_Exit");
  if (exitUpperAddr != nullptr && exitUpperAddr != g_ExitHook.Address &&
      !InstallExitHook(g_ExitUpperHook, "_Exit", reinterpret_cast<void*>(&GitsExitUpper))) {
    std::cerr << "GITS: Cannot record safely without the _Exit hook; aborting" << std::endl;
    std::abort();
  }
}

// Unloading the library must not leave libc routed into its unmapped code. It is too late to
// finish the recording here: exit() already destroyed the plugins and possibly MessageBus.
__attribute__((destructor)) void RestoreLibcExits() {
  bool restored = true;
  for (ExitHook* hook : {&g_ProcessExitHook, &g_ExitHook, &g_ExitUpperHook}) {
    restored = RemoveExitHook(*hook) && restored;
  }
  if (restored) {
    return;
  }
  // The library can be unmapped after its destructors, so end the process before that.
  if (g_ProcessExiting) {
    std::cerr << "GITS: Failed to restore libc exit functions; ending the process" << std::endl;
    std::fflush(nullptr);
    ExitProcessGroup(g_ExitStatus);
  }
  std::cerr << "GITS: Failed to restore libc exit functions; aborting, as unloading the recorder "
               "library would leave them routed into its unmapped code"
            << std::endl;
  std::abort();
}

} // namespace

#endif

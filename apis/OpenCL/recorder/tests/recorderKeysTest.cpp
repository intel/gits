// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "captureManager.h"
#include "configurator.h"
#include "handleArgumentUpdaters.h"
#include "handleMapService.h"
#include "referenceCountService.h"

#include <cstdint>
#include <iostream>
#include <string>

// Which objects get keys without a stream: the capture manager decides it from the layers, and
// the arguments of the commands get keys as it decided. The manager is configured without a
// stream and without a layer.

namespace gits::opencl {

namespace {

unsigned g_Failures = 0;

void Check(const std::string& what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

// A layer that reads only the identifier and the name of a command, as Statistics and Benchmark
// do, and one that reads the keys of objects, as every other layer does.
class NameReader : public Layer {
public:
  NameReader() : Layer("NameReader") {}
  bool UsesHandleKeys() const override {
    return false;
  }
};

class KeyReader : public Layer {
public:
  KeyReader() : Layer("KeyReader") {}
};

// The objects get keys when a stream is recorded, or when a layer before or after the driver
// reads them.
void TestDecision() {
  NameReader names;
  KeyReader keys;
  Check("without a stream or a layer, the objects get no keys", !ObjectsGetKeys(false, {}, {}));
  Check("without a stream, a layer that reads no keys gives the objects none",
        !ObjectsGetKeys(false, {&names}, {&names}));
  Check("a layer that reads keys before the driver gives the objects keys",
        ObjectsGetKeys(false, {&keys, &names}, {&names}));
  Check("a layer that reads keys after the driver gives the objects keys",
        ObjectsGetKeys(false, {&names}, {&names, &keys}));
  Check("a stream gives the objects keys without a layer", ObjectsGetKeys(true, {}, {}));
  Check("a stream gives the objects keys with a layer that reads none",
        ObjectsGetKeys(true, {&names}, {&names}));
}

// An object of the type T that a command created, then took and released, gets no key.
template <typename T>
void CheckNoKey(CaptureManager& manager, const char* type, uintptr_t address) {
  const auto handle = reinterpret_cast<T>(address);
  HandleArgument<T> created(handle);
  UpdateOutputHandle(manager, created);
  HandleArgument<T> taken(handle);
  UpdateHandle(manager, taken);
  HandleArgument<T> released(handle);
  UpdateReleasedHandle(manager, released);
  Check(std::string("a created ") + type + " gets no key", created.Key == 0);
  Check("nor does one a command takes or releases", taken.Key == 0 && released.Key == 0);
  Check("and its handle is not mapped", HandleMapService::Get().TryGetKey(handle) == 0);
}

// An object of the type T that a command created gets a key, which the commands that take it
// give it, until its last release.
template <typename T>
void CheckKey(CaptureManager& manager, const char* type, uintptr_t address) {
  const auto handle = reinterpret_cast<T>(address);
  HandleArgument<T> created(handle);
  UpdateOutputHandle(manager, created);
  HandleArgument<T> taken(handle);
  UpdateHandle(manager, taken);
  Check(std::string("a created ") + type + " gets a key", created.Key != 0);
  Check("which is mapped and counted", HandleMapService::Get().TryGetKey(handle) == created.Key &&
                                           ReferenceCountService::Get().IsCounted(created.Key));
  Check("and given to a command that takes it", taken.Key == created.Key);
  Check("and read without the mapping of handles", AlwaysMappedKey(handle) == created.Key);
  HandleArgument<T> released(handle);
  UpdateReleasedHandle(manager, released);
  Check("and its last release ends it", released.Key == created.Key && ReleaseHandle(released) &&
                                            HandleMapService::Get().TryGetKey(handle) == 0);
}

// Without a stream and without a layer that reads keys, only contexts and semaphores get keys.
void TestManagerWithoutKeyReaders() {
  auto& manager = CaptureManager::Get();
  Check("the manager has no layer",
        manager.GetPreLayers().empty() && manager.GetPostLayers().empty());
  Check("the manager maps no handles", !manager.MapsHandles());
  CheckNoKey<cl_mem>(manager, "memory object", 0x1000);
  CheckNoKey<cl_kernel>(manager, "kernel", 0x2000);
  CheckNoKey<cl_command_queue>(manager, "queue", 0x3000);
  CheckNoKey<cl_event>(manager, "event", 0x4000);
  CheckKey<cl_context>(manager, "context", 0x5000);
  CheckKey<cl_semaphore_khr>(manager, "semaphore", 0x6000);
}

} // namespace

} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  auto& config = gits::Configurator::GetMutable().common;
  config.recorder.enabled = false;
  config.shared.trace.enabled = false;
  config.recorder.plugins.clear();
  TestDecision();
  TestManagerWithoutKeyReaders();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All recorder key tests passed" << std::endl;
  return 0;
}

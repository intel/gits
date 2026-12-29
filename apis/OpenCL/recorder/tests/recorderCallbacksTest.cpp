// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "captureManager.h"
#include "clDispatchAuto.h"
#include "configurator.h"
#include "recorderWrappers.h"

#include <cstdint>
#include <iostream>

// Calls wrappers of the recorder that take callbacks of the application, with fake functions of a
// driver, without a stream and with a plugin enabled. The driver gets callbacks of the recorder
// only once a layer waits for commands. A plugin waits for completed commands with the functions
// the capture manager gives it, whose wait must not reach the driver in such a callback.

namespace gits::opencl {

namespace {

unsigned g_Failures = 0;
unsigned g_Waits = 0;
unsigned g_Callbacks = 0;
// What the plugins of the recorder are given.
PluginDriverFunctions g_Plugin;

bool InCallback() {
  return g_Plugin.InApplicationCallback != nullptr && g_Plugin.InApplicationCallback();
}

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

const auto QUEUE = reinterpret_cast<cl_command_queue>(uintptr_t{0x2000});
const auto BUFFER = reinterpret_cast<cl_mem>(uintptr_t{0x3000});
const auto EVENT = reinterpret_cast<cl_event>(uintptr_t{0x4000});

cl_int CL_API_CALL FakeWaitForEvents(cl_uint, const cl_event*) {
  ++g_Waits;
  return CL_SUCCESS;
}

// The callback the driver got last for an event.
void(CL_CALLBACK* g_DriverGot)(cl_event, cl_int, void*) = nullptr;

// The driver calls each callback during the call that gives it, as it may.
cl_int CL_API_CALL FakeSetEventCallback(cl_event event,
                                        cl_int type,
                                        void(CL_CALLBACK* notify)(cl_event, cl_int, void*),
                                        void* userData) {
  g_DriverGot = notify;
  notify(event, type, userData);
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeSetMemObjectDestructorCallback(cl_mem memObject,
                                                      void(CL_CALLBACK* notify)(cl_mem, void*),
                                                      void* userData) {
  notify(memObject, userData);
  return CL_SUCCESS;
}

cl_int CL_API_CALL
FakeEnqueueSvmFree(cl_command_queue queue,
                   cl_uint count,
                   void* pointers[],
                   void(CL_CALLBACK* freeFunction)(cl_command_queue, cl_uint, void*[], void*),
                   void* userData,
                   cl_uint,
                   const cl_event*,
                   cl_event*) {
  freeFunction(queue, count, pointers, userData);
  return CL_SUCCESS;
}

// What a plugin does at a command of the callback: it waits for a command it found complete.
void WaitAsAPlugin(void* userData) {
  Check("a callback gets the user data of the application", userData == &g_Callbacks);
  ++g_Callbacks;
  Check("a plugin is told of the callback", InCallback());
  Check("the wait succeeds", g_Plugin.clWaitForEvents(1, &EVENT) == CL_SUCCESS);
}

void CL_CALLBACK EventCallback(cl_event, cl_int, void* userData) {
  WaitAsAPlugin(userData);
}

void CL_CALLBACK MemObjectCallback(cl_mem, void* userData) {
  WaitAsAPlugin(userData);
}

void CL_CALLBACK SvmFreeCallback(cl_command_queue, cl_uint, void*[], void* userData) {
  WaitAsAPlugin(userData);
}

void CL_CALLBACK PlainCallback(cl_event, cl_int, void*) {}

template <typename Function>
Function Wrapper(const char* name) {
  return reinterpret_cast<Function>(FindRecorderWrapper(name));
}

// A layer of a plugin, which waits for commands, as that of the Dump plugin, or does not.
class TestLayer : public Layer {
public:
  explicit TestLayer(bool waits) : Layer("CallbacksTest"), m_Waits(waits) {}
  bool WaitsForCommands() const override {
    return m_Waits;
  }

private:
  bool m_Waits;
};

void TestCallbacksWithoutAWaitingLayer() {
  TestLayer layer(false);
  FollowCallbacksForLayers({&layer});
  Wrapper<decltype(&::clSetEventCallback)>("clSetEventCallback")(EVENT, CL_COMPLETE, &PlainCallback,
                                                                 nullptr);
  Check("without a layer that waits, the driver gets the application's callback",
        g_DriverGot == &PlainCallback);
}

void TestCallbacksOfTheApplication() {
  TestLayer layer(true);
  FollowCallbacksForLayers({&layer});
  Wrapper<decltype(&::clSetEventCallback)>("clSetEventCallback")(EVENT, CL_COMPLETE, &EventCallback,
                                                                 &g_Callbacks);
  Check("no plugin waits in a callback of an event", g_Callbacks == 1 && g_Waits == 0);
  Wrapper<decltype(&::clSetMemObjectDestructorCallback)>("clSetMemObjectDestructorCallback")(
      BUFFER, &MemObjectCallback, &g_Callbacks);
  Check("nor in one of a memory object", g_Callbacks == 2 && g_Waits == 0);
  uint8_t memory[64] = {};
  void* pointers[] = {memory};
  Wrapper<decltype(&::clEnqueueSVMFree)>("clEnqueueSVMFree")(QUEUE, 1, pointers, &SvmFreeCallback,
                                                             &g_Callbacks, 0, nullptr, nullptr);
  Check("nor in one of a free", g_Callbacks == 3 && g_Waits == 0);
  Check("outside of callbacks a plugin is told of none", !InCallback());
  g_Plugin.clWaitForEvents(1, &EVENT);
  Check("and its wait reaches the driver", g_Waits == 1);
}

} // namespace

} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  auto& config = gits::Configurator::GetMutable().common;
  config.recorder.enabled = false;
  config.shared.trace.enabled = false;
  // No plugin of this name exists, so no layer gets the commands.
  config.recorder.plugins = {"CallbacksTest"};
  g_DispatchTable.clWaitForEvents.store(&FakeWaitForEvents);
  g_DispatchTable.clSetEventCallback.store(&FakeSetEventCallback);
  g_DispatchTable.clSetMemObjectDestructorCallback.store(&FakeSetMemObjectDestructorCallback);
  g_DispatchTable.clEnqueueSVMFree.store(&FakeEnqueueSvmFree);
  g_Plugin = RecorderPluginDriverFunctions();
  TestCallbacksWithoutAWaitingLayer();
  TestCallbacksOfTheApplication();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All recorder callback tests passed" << std::endl;
  return 0;
}

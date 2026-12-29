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

#include <catch2/catch_test_macros.hpp>

#include <cstdint>

// Calls wrappers of the recorder that take callbacks of the application, with fake functions of a
// driver, without a stream and with a plugin enabled. The driver gets callbacks of the recorder
// only once a layer waits for commands. A plugin waits for completed commands with the functions
// the capture manager gives it, whose wait must not reach the driver in such a callback.

namespace gits::opencl {

namespace {

unsigned g_Waits = 0;
unsigned g_Callbacks = 0;
struct CallbackResult {
  void* UserData;
  bool InCallback;
  cl_int WaitStatus;
};
CallbackResult g_LastCallback{};

// What the plugins of the recorder are given.
PluginDriverFunctions g_Plugin;

bool InCallback() {
  return g_Plugin.InApplicationCallback != nullptr && g_Plugin.InApplicationCallback();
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
  ++g_Callbacks;
  g_LastCallback = {userData, InCallback(), g_Plugin.clWaitForEvents(1, &EVENT)};
}

void CheckCallback(const char* kind, unsigned count) {
  INFO(kind);
  REQUIRE(g_Callbacks == count);
  CHECK(g_LastCallback.UserData == &g_Callbacks);
  CHECK(g_LastCallback.InCallback);
  CHECK(g_LastCallback.WaitStatus == CL_SUCCESS);
  CHECK(g_Waits == 0);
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
  UNSCOPED_INFO("without a layer that waits, the driver gets the application's callback");
  CHECK(g_DriverGot == &PlainCallback);
}

void TestCallbacksOfTheApplication() {
  TestLayer layer(true);
  FollowCallbacksForLayers({&layer});
  Wrapper<decltype(&::clSetEventCallback)>("clSetEventCallback")(EVENT, CL_COMPLETE, &EventCallback,
                                                                 &g_Callbacks);
  CheckCallback("event", 1);
  Wrapper<decltype(&::clSetMemObjectDestructorCallback)>("clSetMemObjectDestructorCallback")(
      BUFFER, &MemObjectCallback, &g_Callbacks);
  CheckCallback("memory object destructor", 2);
  uint8_t memory[64] = {};
  void* pointers[] = {memory};
  Wrapper<decltype(&::clEnqueueSVMFree)>("clEnqueueSVMFree")(QUEUE, 1, pointers, &SvmFreeCallback,
                                                             &g_Callbacks, 0, nullptr, nullptr);
  CheckCallback("SVM free", 3);
  UNSCOPED_INFO("outside of callbacks a plugin is told of none");
  CHECK(!InCallback());
  g_Plugin.clWaitForEvents(1, &EVENT);
  UNSCOPED_INFO("and its wait reaches the driver");
  CHECK(g_Waits == 1);
}

TEST_CASE("OpenCL recorder callbacks: callbacks before and after enabling a waiting layer",
          "[OpenCL][recorderCallbacks]") {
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
}

} // namespace

} // namespace gits::opencl

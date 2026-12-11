// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// The entry points of the GITS layer for the OpenCL ICD loader (cl_loader_layers), which
// the generated layerAuto.def exports. A loader that finds the layer asks for its
// description with clGetLayerInfo and initializes it once, with clInitLayer or
// clInitLayerWithProperties: it passes the ICD dispatch table of the functions below the
// layer and gets back a table of the functions to call in their place. From then on the
// loader sends every call of an application to the functions of that table.
//
// The layer passes the calls on to the recorder, as the interceptor does (see
// recorderInterface.h). The functions of the table it is given are the real functions the
// recorder forwards to, and the table it returns holds the recorder's wrappers. The two
// functions that return extension functions to applications are members of the table, so
// the recorder wraps those functions as it does for the interceptor.
//
// Which commands the table holds, and where, is found by the compiler in CL/cl_icd.h
// (see layerDispatchAuto.h). The tables of the loader and of the layer need not be of the
// same size; the layer forwards the commands that both have.

#include "clTypes.h"
#include "layerDispatchAuto.h"
#include "recorderInterface.h"
#include "recorderLoader.h"

#include <intrin.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <string>

namespace gits::opencl {

namespace {

// The name the recorder's log and the reports of failures refer to this library by.
constexpr char LAYER[] = "layer";

// What clGetLayerInfo reports.
constexpr char LAYER_NAME[] = "CL_LAYER_INTEL_opencl_GITS_recorder";
constexpr cl_layer_api_version LAYER_API_VERSION = CL_LAYER_API_VERSION_100;

// The ICD dispatch table consists of function pointers only, one per member.
constexpr size_t TABLE_SIZE = sizeof(cl_icd_dispatch) / sizeof(void*);
using FunctionTable = std::array<void*, TABLE_SIZE>;
static_assert(sizeof(FunctionTable) == sizeof(cl_icd_dispatch) &&
                  alignof(FunctionTable) == alignof(cl_icd_dispatch),
              "cl_icd_dispatch is not a sequence of function pointers");

constexpr IcdDispatchMembers MEMBERS = FindIcdDispatchMembers<cl_icd_dispatch>();

// Whether `members` are all the members of the ICD dispatch table, each one once.
consteval bool AreWholeTable(const IcdDispatchMembers& members) {
  if (members.Count != TABLE_SIZE) {
    return false;
  }
  std::array<bool, TABLE_SIZE> found{};
  for (size_t i = 0; i < members.Count; ++i) {
    const size_t index = members.Members[i].Index;
    if (index >= TABLE_SIZE || found[index]) {
      return false;
    }
    found[index] = true;
  }
  return true;
}
static_assert(AreWholeTable(MEMBERS),
              "CL/cl_icd.h declares a member of cl_icd_dispatch that is not a command the "
              "recorder intercepts. The OpenCL registry the code is generated from has to "
              "describe every command of the table.");

// The functions below the layer, as far as the tables of the loader and of the layer both
// reach. Written before the recorder is given FindTargetFunction and not changed after.
FunctionTable g_TargetFunctions{};

// The table the loader calls instead: the recorder's wrappers of those functions.
FunctionTable g_LayerFunctions{};

// The table for a loader whose calls the layer does not forward. The loader calls the
// function below the layer wherever a layer leaves a member null.
constexpr FunctionTable NO_FUNCTIONS{};

std::mutex g_InitializationMutex;
bool g_Initialized = false;      // Whether a loader has initialized the layer.
IRecorder* g_Recorder = nullptr; // The recorder, once it is loaded.

void* OPENCL_RECORDER_CALL FindTargetFunction(const char* name) {
  for (size_t i = 0; i < MEMBERS.Count; ++i) {
    if (std::strcmp(MEMBERS.Members[i].Name, name) == 0) {
      return g_TargetFunctions[MEMBERS.Members[i].Index];
    }
  }
  return nullptr;
}

// Makes the recorder forward to the first `numEntries` functions of `targetDispatch` and
// fills g_LayerFunctions with its wrappers of them. `loaderAddress` is an address in the
// library initializing the layer. Returns false, leaving g_LayerFunctions empty, if the
// recorder does not accept the lookup of the layer.
bool ForwardThroughRecorder(cl_uint numEntries,
                            const cl_icd_dispatch* targetDispatch,
                            const void* loaderAddress) {
  // The loader stays loaded like the layer itself does (see LoadRecorder): the recorder
  // keeps calling the functions of its table. A loader that could be unloaded would also
  // initialize the layer again when it is loaded the next time, with other functions,
  // and neither the recorder nor the wrappers applications hold could follow.
  KeepLibraryLoaded(loaderAddress);

  IRecorder& recorder = LoadRecorder();
  g_Recorder = &recorder;

  const size_t commonSize = std::min<size_t>(numEntries, TABLE_SIZE);
  std::memcpy(g_TargetFunctions.data(), targetDispatch, commonSize * sizeof(void*));
  switch (recorder.SetRealFunctionLookup(LAYER, &FindTargetFunction)) {
  case LookupResult::Accepted:
    break;
  case LookupResult::AnotherInUse:
    // The calls the loader sends here may have been through the recorder already, on
    // their way from an interceptor to the loader, and the layer cannot tell which.
    recorder.LogWarning("The OpenCL layer forwards no call to the GITS recorder, so that "
                        "no call is handled twice. GITS does not observe the calls that "
                        "reach the OpenCL library of the layer in another way than "
                        "through the recorder.");
    return false;
  case LookupResult::Refused:
    return false;
  }

  size_t forwarded = 0;
  for (size_t i = 0; i < MEMBERS.Count; ++i) {
    const IcdDispatchMember& member = MEMBERS.Members[i];
    if (g_TargetFunctions[member.Index] == nullptr) {
      continue;
    }
    void* wrapper = recorder.GetWrapper(member.Name);
    if (wrapper == nullptr) {
      throw std::runtime_error(std::string("The OpenCL recorder has no wrapper of ") + member.Name);
    }
    g_LayerFunctions[member.Index] = wrapper;
    ++forwarded;
  }

  recorder.LogInfo(("The OpenCL layer forwards " + std::to_string(forwarded) + " of the " +
                    std::to_string(numEntries) +
                    " functions in the dispatch table of the OpenCL library.")
                       .c_str());
  if (numEntries > TABLE_SIZE) {
    recorder.LogWarning(("The dispatch table of the OpenCL library has " +
                         std::to_string(numEntries - TABLE_SIZE) +
                         " functions more than the OpenCL headers GITS was built with. GITS "
                         "does not observe calls to them.")
                            .c_str());
  }
  return true;
}

cl_int InitializeLayer(cl_uint numEntries,
                       const cl_icd_dispatch* targetDispatch,
                       cl_uint* numEntriesRet,
                       const cl_icd_dispatch** layerDispatchRet,
                       const void* loaderAddress) noexcept {
  if (numEntries == 0 || targetDispatch == nullptr || numEntriesRet == nullptr ||
      layerDispatchRet == nullptr) {
    return CL_INVALID_VALUE;
  }
  try {
    const std::lock_guard lock(g_InitializationMutex);
    const FunctionTable* layerFunctions = &NO_FUNCTIONS;
    if (!g_Initialized) {
      g_Initialized = true;
      if (ForwardThroughRecorder(numEntries, targetDispatch, loaderAddress)) {
        layerFunctions = &g_LayerFunctions;
      }
    } else {
      // The recorder forwards to the functions of one table.
      g_Recorder->LogWarning("The OpenCL layer was initialized again, by another OpenCL "
                             "library of this process. GITS does not observe the calls made "
                             "through that library.");
    }
    *numEntriesRet = static_cast<cl_uint>(TABLE_SIZE);
    *layerDispatchRet = reinterpret_cast<const cl_icd_dispatch*>(layerFunctions->data());
    return CL_SUCCESS;
  } catch (const std::exception& exception) {
    FatalLoaderError(LAYER, "initialization", exception.what());
  } catch (...) {
    FatalLoaderError(LAYER, "initialization", "Unknown error");
  }
}

} // namespace

} // namespace gits::opencl

CL_API_ENTRY cl_int CL_API_CALL clGetLayerInfo(cl_layer_info param_name,
                                               size_t param_value_size,
                                               void* param_value,
                                               size_t* param_value_size_ret) {
  const void* value = nullptr;
  size_t valueSize = 0;
  switch (param_name) {
  case CL_LAYER_API_VERSION:
    value = &gits::opencl::LAYER_API_VERSION;
    valueSize = sizeof(gits::opencl::LAYER_API_VERSION);
    break;
  case CL_LAYER_NAME:
    value = gits::opencl::LAYER_NAME;
    valueSize = sizeof(gits::opencl::LAYER_NAME);
    break;
  default:
    return CL_INVALID_VALUE;
  }
  if (param_value != nullptr) {
    if (param_value_size < valueSize) {
      return CL_INVALID_VALUE;
    }
    std::memcpy(param_value, value, valueSize);
  }
  if (param_value_size_ret != nullptr) {
    *param_value_size_ret = valueSize;
  }
  return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL clInitLayer(cl_uint num_entries,
                                            const cl_icd_dispatch* target_dispatch,
                                            cl_uint* num_entries_ret,
                                            const cl_icd_dispatch** layer_dispatch_ret) {
  return gits::opencl::InitializeLayer(num_entries, target_dispatch, num_entries_ret,
                                       layer_dispatch_ret, _ReturnAddress());
}

CL_API_ENTRY cl_int CL_API_CALL
clInitLayerWithProperties(cl_uint num_entries,
                          const cl_icd_dispatch* target_dispatch,
                          cl_uint* num_entries_ret,
                          const cl_icd_dispatch** layer_dispatch_ret,
                          const cl_layer_properties* properties) {
  // The extension defines no property.
  if (properties != nullptr && properties[0] != CL_LAYER_PROPERTIES_LIST_END) {
    return CL_INVALID_PROPERTY;
  }
  return gits::opencl::InitializeLayer(num_entries, target_dispatch, num_entries_ret,
                                       layer_dispatch_ret, _ReturnAddress());
}

CL_API_ENTRY cl_int CL_API_CALL clDeinitLayer() {
  // A loader calls this before it is unloaded. The layer keeps its loader in memory, so
  // that happens only when the process ends, and there is nothing to undo then: the layer
  // owns no resources, and the recorder library ends its own work when the process ends.
  // Its code may no longer be usable by now, so it is not called from here.
  return CL_SUCCESS;
}

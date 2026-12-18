// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "directx.h"
#include "ccodeStructsAuto.h"
#include "ccodeStream.h"
#include "ccodeTypes.h"
#include "keyUtils.h"

#include <ostream>
#include <sstream>
#include <string>
#include <type_traits>

namespace gits {
namespace DirectX {
namespace ccode {

void declareObject(const std::string& type, ObjectKey key);

template <template <typename> typename Arg, typename T>
void argumentToCpp(Arg<T>& arg, CppParameterInfo& info, CppParameterOutput& out) {
  static_assert(!(std::is_arithmetic_v<T> || std::is_enum_v<T>),
                "Trivial argument types must use CommandPrinter::addArgumentValue");
  toCpp(arg.Value, info, out);
}

template <typename T>
  requires std::is_function_v<std::remove_pointer_t<T>>
void argumentToCpp(Argument<T>& arg, CppParameterInfo& info, CppParameterOutput& out) {
  GITS_ASSERT(false, "argumentToCpp not implemented for function pointer arguments");
}

template <typename T>
void argumentToCpp(PointerArgument<T>& arg, CppParameterInfo& info, CppParameterOutput& out) {
  toCpp(arg.Value, info, out);
}

template <typename T, int N>
void argumentToCpp(StaticArrayArgument<T, N>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out) {
  GITS_ASSERT(N == info.size.value());
  toCpp(arg.Value, info, out);
}

template <typename T>
void argumentToCpp(ArrayArgument<T>& arg, CppParameterInfo& info, CppParameterOutput& out) {
  toCpp(arg.Value, info, out);
}

// Template for interface arguments
template <typename T>
void argumentToCpp(InterfaceArgument<T>& arg, CppParameterInfo& info, CppParameterOutput& out) {
  out.initialization = "";
  out.decorator = "";
  if (arg.Value) {
    out.value = "g_" + objKeyToStr(arg.Key);
  } else {
    out.value = "nullptr";
  }
}

template <typename T>
void argumentToCpp(InterfaceOutputArgument<T>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out) {
  out.initialization = "";
  out.decorator = "";

  if (arg.Key != ObjectKey{}) {
    out.value = "g_" + objKeyToStr(arg.Key);
    out.decorator = "(" + info.type + "**)&";
  } else {
    out.value = "nullptr";
    return;
  }

  declareObject(info.type, arg.Key);
}

template <typename T>
void argumentToCpp(InterfaceArrayArgument<T>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out) {
  if (arg.Size == 0) {
    out.initialization = "";
    out.value = "nullptr";
    out.decorator = "";
    return;
  }

  std::ostringstream ss;
  ss << info.type << "* " << info.name << "[" << arg.Size << "];" << std::endl;
  for (unsigned i = 0; i < arg.Size; ++i) {
    if (arg.Value[i]) {
      ss << info.name << "[" << i << "] = " << objKeyToPtrStr(arg.Keys[i]) << ";" << std::endl;
    } else {
      ss << info.name << "[" << i << "] = nullptr;" << std::endl;
    }
  }
  out.initialization = ss.str();
  out.value = info.name;
  out.decorator = "";
}

template <typename T>
void argumentToCpp(ContextArgument<T>& arg, CppParameterInfo& info, CppParameterOutput& out) {
  out.initialization = "";
  out.decorator = "";
  // arg.Value may be nullptr but arg.Key can still be valid (e.g. for Intel Extension calls)
  if (arg.Key != ObjectKey{}) {
    out.value = "g_" + objKeyToStr(arg.Key);
  } else {
    out.value = "nullptr";
  }
}

template <typename T>
void argumentToCpp(ContextOutputArgument<T>& arg, CppParameterInfo& info, CppParameterOutput& out) {
  out.initialization = "";
  out.decorator = "";

  if (arg.Key != ObjectKey{}) {
    out.value = "g_" + objKeyToStr(arg.Key);
    out.decorator = "&";
  } else {
    out.value = "nullptr";
    return;
  }

  declareObject(info.type, arg.Key);
}

// Overloads for specific argument types
void argumentToCpp(Argument<IID>& arg, CppParameterInfo& info, CppParameterOutput& out);
void argumentToCpp(Argument<xess_app_log_callback_t>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(Argument<xell_app_log_callback_t>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(Argument<xell_latency_marker_type_t>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(Argument<xefg_swapchain_app_log_callback_t>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(BufferArgument& arg, CppParameterInfo& info, CppParameterOutput& out);
void argumentToCpp(OutputBufferArgument& arg, CppParameterInfo& info, CppParameterOutput& out);
void argumentToCpp(ShaderIdentifierArgument& arg, CppParameterInfo& info, CppParameterOutput& out);
void argumentToCpp(DescriptorHandleArrayArgument<D3D12_CPU_DESCRIPTOR_HANDLE>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(DescriptorHandleArgument<D3D12_CPU_DESCRIPTOR_HANDLE>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(DescriptorHandleArgument<D3D12_GPU_DESCRIPTOR_HANDLE>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(LPCWSTR_Argument& arg, CppParameterInfo& info, CppParameterOutput& out);
void argumentToCpp(LPCSTR_Argument& arg, CppParameterInfo& info, CppParameterOutput& out);
void argumentToCpp(D3D12_GPU_VIRTUAL_ADDRESS_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_GPU_VIRTUAL_ADDRESSs_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_GRAPHICS_PIPELINE_STATE_DESC_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_TEXTURE_COPY_LOCATION_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_RESOURCE_BARRIERs_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_INDEX_BUFFER_VIEW_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_CONSTANT_BUFFER_VIEW_DESC_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_VERTEX_BUFFER_VIEWs_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_STREAM_OUTPUT_BUFFER_VIEWs_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_WRITEBUFFERIMMEDIATE_PARAMETERs_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_PIPELINE_STATE_STREAM_DESC_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_STATE_OBJECT_DESC_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(PointerArgument<D3D12_DISPATCH_RAYS_DESC>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_SHADER_RESOURCE_VIEW_DESC_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(ArrayArgument<D3D12_RESIDENCY_PRIORITY>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_RENDER_PASS_RENDER_TARGET_DESCs_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_RENDER_PASS_DEPTH_STENCIL_DESC_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_EXTENSION_ARGUMENTS_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_EXTENDED_OPERATION_DATA_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(PointerArgument<D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(PointerArgument<D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(ArrayArgument<D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(
    PointerArgument<D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC>& arg,
    CppParameterInfo& info,
    CppParameterOutput& out);
void argumentToCpp(D3D12_BARRIER_GROUPs_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_TEXTURE_COPY_DESCs_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_CLEAR_TEXTURE_DESCs_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(BoxArraysArgument& arg, CppParameterInfo& info, CppParameterOutput& out);
void argumentToCpp(CastableFormatArraysArgument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(ArrayArgument<D3D12_COPY_DESCRIPTORS_RANGE>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(D3D12_FILL_BUFFER_DESCs_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(ArrayArgument<D3D12_RTAS_OPERATION_DESC>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(DML_BINDING_TABLE_DESC_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(DML_GRAPH_DESC_Argument& arg, CppParameterInfo& info, CppParameterOutput& out);
void argumentToCpp(DML_BINDING_DESC_Argument& arg, CppParameterInfo& info, CppParameterOutput& out);
void argumentToCpp(DML_BINDING_DESCs_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(DML_OPERATOR_DESC_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(xess_d3d12_init_params_t_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(xess_d3d12_execute_params_t_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(DML_CheckFeatureSupport_BufferArgument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(xell_frame_report_t_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(xefg_swapchain_d3d12_init_params_t_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(xefg_swapchain_d3d12_resource_data_t_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(DSTORAGE_QUEUE_DESC_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(DSTORAGE_QUEUE_DESC1_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(DSTORAGE_REQUEST_Argument& arg, CppParameterInfo& info, CppParameterOutput& out);
void argumentToCpp(DSTORAGE_REQUESTs_Argument& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(PointerArgument<NVAPI_D3D12_SET_CREATE_PIPELINE_STATE_OPTIONS_PARAMS>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(PointerArgument<NVAPI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_EX_PARAMS>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(PointerArgument<NVAPI_BUILD_RAYTRACING_OPACITY_MICROMAP_ARRAY_PARAMS>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(
    PointerArgument<NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS>& arg,
    CppParameterInfo& info,
    CppParameterOutput& out);
void argumentToCpp(PointerArgument<NVAPI_BUILD_RAYTRACING_PARTITIONED_TLAS_INDIRECT_PARAMS>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);
void argumentToCpp(PointerArgument<INTC_D3D12_COMPUTE_PIPELINE_STATE_DESC>& arg,
                   CppParameterInfo& info,
                   CppParameterOutput& out);

} // namespace ccode
} // namespace DirectX
} // namespace gits

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// OpenCL types, constants and command declarations. Include this header instead of the
// Khronos ones: it selects the API version and the optional parts of the headers, so every
// translation unit sees the same declarations.
//
// The settings below make the Khronos headers declare the whole OpenCL XML registry, which
// the generated code covers: the newest core version, deprecated commands, and extensions
// the registry marks experimental. What the supplementary registries add to it has no
// Khronos header and is declared by the generated clSupplementaryAuto.h.

#pragma once

#define CL_TARGET_OPENCL_VERSION 310
#define CL_USE_DEPRECATED_OPENCL_1_0_APIS
#define CL_USE_DEPRECATED_OPENCL_1_1_APIS
#define CL_USE_DEPRECATED_OPENCL_1_2_APIS
#define CL_USE_DEPRECATED_OPENCL_2_0_APIS
#define CL_USE_DEPRECATED_OPENCL_2_1_APIS
#define CL_USE_DEPRECATED_OPENCL_2_2_APIS
#define CL_ENABLE_BETA_EXTENSIONS

#include <CL/cl.h>
#include <CL/cl_egl.h>
#include <CL/cl_ext.h>
#include <CL/cl_gl.h>
#include <CL/cl_icd.h>
#include <CL/cl_layer.h>

// Sharing extensions that need the headers of an API existing on one platform only.
#if defined(_WIN32)
#include <CL/cl_d3d10.h>
#include <CL/cl_d3d11.h>
#include <CL/cl_dx9_media_sharing.h>
#else
#include <CL/cl_va_api_media_sharing_intel.h>
#endif

// Builds on the declarations above.
#include "clSupplementaryAuto.h"

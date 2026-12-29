// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Level Zero types, constants and function declarations. Include this header instead of the
// Level Zero ones, so every translation unit sees the same declarations: those of the
// specification (the core, tools, sysman and runtime namespaces), of the tables of function
// pointers, and of the functions of the loader itself.

#pragma once

#include <ze_api.h>
#include <ze_ddi.h>
#include <zer_api.h>
#include <zer_ddi.h>
#include <zes_api.h>
#include <zes_ddi.h>
#include <zet_api.h>
#include <zet_ddi.h>

#include <layers/zel_tracing_api.h>
#include <layers/zel_tracing_ddi.h>
#include <layers/zel_tracing_register_cb.h>
#include <loader/ze_loader.h>

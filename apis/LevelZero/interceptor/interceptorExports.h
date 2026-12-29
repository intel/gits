// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

// Marks a definition as one of the Level Zero entry points this library provides. On
// Windows the generated interceptorAuto.def exports them.
#define ZE_INTERCEPTOR_EXPORT extern "C"

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

namespace gits {
namespace DirectX {

class IRecorderWrapper;

using GetRecorderWrapperFunction = IRecorderWrapper* (*)();

// Hooks the dstorage.dll exports as soon as dstorage.dll is in the process, which can be before the
// first D3D12 call
void InterceptDStorage(GetRecorderWrapperFunction getRecorderWrapper);

} // namespace DirectX
} // namespace gits

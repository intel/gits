// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "stateObjectTracker.h"

#include <fstream>

namespace gits {
namespace DirectX {

// Dumps the state object, the state object it was grown from and its collections
void DumpStateObject(std::ofstream& stream, const StateObjectTracker::StateObject& stateObject);

} // namespace DirectX
} // namespace gits

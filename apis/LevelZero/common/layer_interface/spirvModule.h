// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>

namespace gits::levelzero {

// The size of the value of each specialization constant of the SPIR-V module of `size` bytes
// at `module`, by its identifier (SpecId). A boolean takes 1 byte, as the driver reads it.
// Throws for bytes that are not a SPIR-V module.
std::map<uint32_t, size_t> SpecializationConstantSizes(const uint8_t* module, size_t size);

} // namespace gits::levelzero

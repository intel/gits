// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <cstdint>
#include <functional>

// Registers the objects of OpenGL in stream::CrossApiObjectRegistry for the commands of other APIs
// that share them, such as those of OpenCL with cl_khr_gl_sharing. A WGL context is a context of
// the kind Context; an object of the other kinds is named within the share group of the WGL
// context the scope gives, and a sync object by its handle.
namespace gits::opengl {

void RegisterRecordedCrossApiObjects();

// The player gives the device context of its own window in place of a recorded one, which
// `deviceContext` resolves.
void RegisterReplayedCrossApiObjects(std::function<uint64_t(uint64_t)> deviceContext);

} // namespace gits::opengl

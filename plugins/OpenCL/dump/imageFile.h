// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace gits::opencl {

enum class ImageFileFormat {
  Png,
  Jpeg,
};

// The format and the type of an image, which tell how its texels are written to an image file.
struct ImageLayout {
  cl_image_format Format{};
  cl_mem_object_type Type{};
};

// Converts `width` x `height` tightly packed texels of `format` to 8-bit RGB, dropping alpha, as
// the resource dumps of Vulkan do. Unsigned normalized values map from 0-1 and signed
// normalized values from -1-1 to 0-255, and floating point values are clamped to 0-1. A single
// channel is written to red. Returns false for a format without a conversion, such as one of
// integers.
bool ConvertToRgb8(const cl_image_format& format,
                   const uint8_t* texels,
                   size_t width,
                   size_t height,
                   std::vector<uint8_t>& rgb);

enum class ImageFileResult {
  Written,
  // Not a 2D image, a 2D image array or a 3D image, which are not written.
  NotTwoDimensional,
  NoConversion,
  WriteFailed,
};

// Writes each of the `slices` slices of `texels`, a tightly packed region of `width` x `height`
// texels of an image, of which the first is the slice `firstSlice` of the image, to an image
// file named `name`, followed by _array_<layer> for a 2D image array and _slice_<slice> for a
// 3D image, as the resource dumps of Vulkan name them, and the extension of `fileFormat`.
ImageFileResult WriteImageFiles(const std::filesystem::path& name,
                                const ImageLayout& image,
                                ImageFileFormat fileFormat,
                                const uint8_t* texels,
                                size_t width,
                                size_t height,
                                size_t slices,
                                size_t firstSlice);

} // namespace gits::opencl

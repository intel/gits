// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "imageFile.h"

#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <optional>
#include <string>

namespace gits::opencl {

namespace {

enum class Component {
  Unorm8,
  Snorm8,
  Unorm16,
  Snorm16,
  Half,
  Float,
};

std::optional<Component> ComponentOf(cl_channel_type type) {
  switch (type) {
  case CL_UNORM_INT8:
    return Component::Unorm8;
  case CL_SNORM_INT8:
    return Component::Snorm8;
  case CL_UNORM_INT16:
    return Component::Unorm16;
  case CL_SNORM_INT16:
    return Component::Snorm16;
  case CL_HALF_FLOAT:
    return Component::Half;
  case CL_FLOAT:
    return Component::Float;
  default:
    return std::nullopt;
  }
}

size_t ComponentSize(Component component) {
  switch (component) {
  case Component::Unorm8:
  case Component::Snorm8:
    return 1;
  case Component::Unorm16:
  case Component::Snorm16:
  case Component::Half:
    return 2;
  case Component::Float:
    return 4;
  }
  return 0;
}

// The channels of a texel, and which of them are red, green and blue; -1 for none.
struct ChannelOrder {
  size_t Channels{};
  int Rgb[3]{-1, -1, -1};
};

std::optional<ChannelOrder> ChannelOrderOf(cl_channel_order order) {
  switch (order) {
  case CL_R:
  case CL_Rx:
  case CL_A:
  case CL_INTENSITY:
  case CL_LUMINANCE:
  case CL_DEPTH:
    return ChannelOrder{1, {0, -1, -1}};
  case CL_RG:
  case CL_RGx:
    return ChannelOrder{2, {0, 1, -1}};
  case CL_RA:
    return ChannelOrder{2, {0, -1, -1}};
  case CL_sRGB:
    return ChannelOrder{3, {0, 1, 2}};
  case CL_RGBA:
  case CL_sRGBA:
  case CL_sRGBx:
    return ChannelOrder{4, {0, 1, 2}};
  case CL_BGRA:
  case CL_sBGRA:
    return ChannelOrder{4, {2, 1, 0}};
  case CL_ARGB:
    return ChannelOrder{4, {1, 2, 3}};
  case CL_ABGR:
    return ChannelOrder{4, {3, 2, 1}};
  default:
    return std::nullopt;
  }
}

uint8_t ToByte(float value) {
  if (!(value > 0.0f)) {
    return 0;
  }
  if (value >= 1.0f) {
    return 255;
  }
  return static_cast<uint8_t>(value * 255.0f + 0.5f);
}

float SignedToUnit(float value) {
  return (std::max(value, -1.0f) + 1.0f) * 0.5f;
}

float HalfToFloat(uint16_t half) {
  const uint32_t mantissa = half & 0x3ff;
  const int exponent = (half >> 10) & 0x1f;
  float value{};
  if (exponent == 0) {
    value = std::ldexp(static_cast<float>(mantissa), -24);
  } else if (exponent == 31) {
    value = mantissa != 0 ? NAN : INFINITY;
  } else {
    value = std::ldexp(static_cast<float>(mantissa | 0x400), exponent - 25);
  }
  return (half & 0x8000) != 0 ? -value : value;
}

uint8_t ComponentToByte(Component component, const uint8_t* data) {
  switch (component) {
  case Component::Unorm8:
    return data[0];
  case Component::Snorm8:
    return ToByte(SignedToUnit(static_cast<int8_t>(data[0]) / 127.0f));
  case Component::Unorm16: {
    uint16_t value{};
    std::memcpy(&value, data, sizeof(value));
    return static_cast<uint8_t>(value >> 8);
  }
  case Component::Snorm16: {
    int16_t value{};
    std::memcpy(&value, data, sizeof(value));
    return ToByte(SignedToUnit(value / 32767.0f));
  }
  case Component::Half: {
    uint16_t value{};
    std::memcpy(&value, data, sizeof(value));
    return ToByte(HalfToFloat(value));
  }
  case Component::Float: {
    float value{};
    std::memcpy(&value, data, sizeof(value));
    return ToByte(value);
  }
  }
  return 0;
}

// CL_UNORM_INT_101010 of CL_RGB or CL_RGBx: red in bits 29-20, green in 19-10, blue in 9-0.
bool IsPacked101010(const cl_image_format& format) {
  return format.image_channel_data_type == CL_UNORM_INT_101010 &&
         (format.image_channel_order == CL_RGB || format.image_channel_order == CL_RGBx);
}

// The bytes of a texel of `format`, or zero if the format has no conversion.
size_t TexelSize(const cl_image_format& format) {
  if (IsPacked101010(format)) {
    return sizeof(uint32_t);
  }
  const std::optional<Component> component = ComponentOf(format.image_channel_data_type);
  const std::optional<ChannelOrder> order = ChannelOrderOf(format.image_channel_order);
  return component && order ? ComponentSize(*component) * order->Channels : 0;
}

bool WriteBinary(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(reinterpret_cast<const char*>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
  // Closing flushes the buffered bytes, which may fail as well.
  file.close();
  return !file.fail();
}

bool WriteRgb8Image(const std::filesystem::path& path,
                    ImageFileFormat fileFormat,
                    size_t width,
                    size_t height,
                    const std::vector<uint8_t>& rgb) {
  constexpr int channels = 3;
  // The image is encoded in memory, as the stb file functions do not report write errors.
  std::vector<uint8_t> encoded;
  const auto append = [](void* context, void* data, int size) {
    auto& bytes = *static_cast<std::vector<uint8_t>*>(context);
    const auto* begin = static_cast<const uint8_t*>(data);
    bytes.insert(bytes.end(), begin, begin + size);
  };
  int ok = 0;
  if (fileFormat == ImageFileFormat::Jpeg) {
    constexpr int jpegQuality = 95;
    ok = stbi_write_jpg_to_func(append, &encoded, static_cast<int>(width), static_cast<int>(height),
                                channels, rgb.data(), jpegQuality);
  } else {
    ok = stbi_write_png_to_func(append, &encoded, static_cast<int>(width), static_cast<int>(height),
                                channels, rgb.data(), static_cast<int>(width * channels));
  }
  return ok != 0 && WriteBinary(path, encoded);
}

} // namespace

bool ConvertToRgb8(const cl_image_format& format,
                   const uint8_t* texels,
                   size_t width,
                   size_t height,
                   std::vector<uint8_t>& rgb) {
  const size_t texelCount = width * height;
  if (IsPacked101010(format)) {
    rgb.assign(texelCount * 3, 0);
    for (size_t i = 0; i < texelCount; ++i) {
      uint32_t value{};
      std::memcpy(&value, texels + i * sizeof(value), sizeof(value));
      for (size_t c = 0; c < 3; ++c) {
        rgb[i * 3 + c] = static_cast<uint8_t>(((value >> (20 - 10 * c)) & 0x3ff) >> 2);
      }
    }
    return true;
  }
  const size_t texelSize = TexelSize(format);
  if (texelSize == 0) {
    return false;
  }
  const Component component = *ComponentOf(format.image_channel_data_type);
  const ChannelOrder order = *ChannelOrderOf(format.image_channel_order);
  const size_t componentSize = ComponentSize(component);
  rgb.assign(texelCount * 3, 0);
  for (size_t i = 0; i < texelCount; ++i) {
    const uint8_t* in = texels + i * texelSize;
    for (size_t c = 0; c < 3; ++c) {
      const int channel = order.Rgb[c];
      if (channel >= 0) {
        rgb[i * 3 + c] = ComponentToByte(component, in + channel * componentSize);
      }
    }
  }
  return true;
}

ImageFileResult WriteImageFiles(const std::filesystem::path& name,
                                const ImageLayout& image,
                                ImageFileFormat fileFormat,
                                const uint8_t* texels,
                                size_t width,
                                size_t height,
                                size_t slices,
                                size_t firstSlice) {
  const char* suffix = nullptr;
  switch (image.Type) {
  case CL_MEM_OBJECT_IMAGE2D:
    break;
  case CL_MEM_OBJECT_IMAGE2D_ARRAY:
    suffix = "_array_";
    break;
  case CL_MEM_OBJECT_IMAGE3D:
    suffix = "_slice_";
    break;
  default:
    return ImageFileResult::NotTwoDimensional;
  }
  const size_t texelSize = TexelSize(image.Format);
  if (texelSize == 0) {
    return ImageFileResult::NoConversion;
  }
  const size_t sliceBytes = texelSize * width * height;
  std::vector<uint8_t> rgb;
  ImageFileResult result = ImageFileResult::Written;
  for (size_t slice = 0; slice < slices; ++slice) {
    ConvertToRgb8(image.Format, texels + slice * sliceBytes, width, height, rgb);
    std::filesystem::path path = name;
    if (suffix != nullptr) {
      path += suffix + std::to_string(firstSlice + slice);
    }
    path += fileFormat == ImageFileFormat::Jpeg ? ".jpg" : ".png";
    if (!WriteRgb8Image(path, fileFormat, width, height, rgb)) {
      result = ImageFileResult::WriteFailed;
    }
  }
  return result;
}

} // namespace gits::opencl

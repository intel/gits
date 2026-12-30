// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "resourceDump.h"
#include "arguments.h"
#include "resourceSizeUtils.h"
#include "resourceStateEnhanced.h"
#include "log.h"
#include "imageWriter.h"

#include <fstream>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>
#include <wincodec.h>

namespace gits {
namespace DirectX {

namespace {

unsigned GetPlaneSlice(const D3D12_RESOURCE_DESC& desc, unsigned subresource) {
  unsigned arraySize =
      desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : desc.DepthOrArraySize;
  unsigned planeSize = std::max<unsigned>(desc.MipLevels, 1) * std::max<unsigned>(arraySize, 1);
  return subresource / planeSize;
}

// Layout of a depth stencil subresource copied to a buffer. Depth is copied as one value per
// pixel in the size of its depth format (24 bit depth in the lower bits of 32 bit), stencil
// as one byte per pixel.
enum class DepthStencilData {
  None,
  DepthFloat32,
  DepthUnorm24,
  DepthUnorm16,
  Stencil
};

DepthStencilData GetDepthStencilData(const D3D12_RESOURCE_DESC& desc, unsigned subresource) {
  const bool depthPlane = GetPlaneSlice(desc, subresource) == 0;
  const bool depthStencil = (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0;

  switch (desc.Format) {
  case DXGI_FORMAT_R32G8X24_TYPELESS:
  case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
  case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
  case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
    return depthPlane ? DepthStencilData::DepthFloat32 : DepthStencilData::Stencil;
  case DXGI_FORMAT_R24G8_TYPELESS:
  case DXGI_FORMAT_D24_UNORM_S8_UINT:
  case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
  case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
    return depthPlane ? DepthStencilData::DepthUnorm24 : DepthStencilData::Stencil;
  case DXGI_FORMAT_D32_FLOAT:
    return DepthStencilData::DepthFloat32;
  case DXGI_FORMAT_D16_UNORM:
    return DepthStencilData::DepthUnorm16;
  case DXGI_FORMAT_R32_TYPELESS:
    return depthStencil ? DepthStencilData::DepthFloat32 : DepthStencilData::None;
  case DXGI_FORMAT_R16_TYPELESS:
    return depthStencil ? DepthStencilData::DepthUnorm16 : DepthStencilData::None;
  default:
    return DepthStencilData::None;
  }
}

size_t GetPixelSize(DepthStencilData data) {
  switch (data) {
  case DepthStencilData::DepthFloat32:
  case DepthStencilData::DepthUnorm24:
    return 4;
  case DepthStencilData::DepthUnorm16:
    return 2;
  default:
    return 1;
  }
}

double ReadDepth(const uint8_t* pixel, DepthStencilData data) {
  switch (data) {
  case DepthStencilData::DepthFloat32: {
    float value{};
    std::memcpy(&value, pixel, sizeof(value));
    return value;
  }
  case DepthStencilData::DepthUnorm24: {
    uint32_t value{};
    std::memcpy(&value, pixel, sizeof(value));
    return (value & 0xFFFFFF) / 16777215.0;
  }
  case DepthStencilData::DepthUnorm16: {
    uint16_t value{};
    std::memcpy(&value, pixel, sizeof(value));
    return value / 65535.0;
  }
  default:
    return 0.0;
  }
}

using Color = std::array<uint8_t, 3>;

uint8_t StretchToByte(double value, double minValue, double maxValue) {
  // Also not met by NaN
  if (!(maxValue > minValue && value > minValue)) {
    return 0;
  }
  const double stretched = std::min((value - minValue) / (maxValue - minValue), 1.0);
  return static_cast<uint8_t>(stretched * std::numeric_limits<uint8_t>::max() + 0.5);
}

void ApplyRescaleRange(const std::optional<std::pair<float, float>>& rescaleRange,
                       double& minValue,
                       double& maxValue) {
  if (rescaleRange.has_value() && maxValue > minValue) {
    const double range = maxValue - minValue;
    maxValue = minValue + rescaleRange->second * range;
    minValue += rescaleRange->first * range;
  }
}

// Assigns a distinct color to each value of stencil or of a palette index, the same in every
// dump. The bits of a value are distributed over the most significant bits of the channels, so
// that value 0 is black and low values, which are the most common, differ the most.
std::array<Color, 256> CreatePalette() {
  std::array<Color, 256> palette{};
  for (unsigned value = 0; value < palette.size(); ++value) {
    unsigned shift = 7;
    for (unsigned bits = value; bits; bits >>= 3, --shift) {
      for (unsigned channel = 0; channel < 3; ++channel) {
        palette[value][channel] |= static_cast<uint8_t>(((bits >> channel) & 1) << shift);
      }
    }
  }
  return palette;
}

const std::array<Color, 256>& GetPalette() {
  static const std::array<Color, 256> palette = CreatePalette();
  return palette;
}

template <typename GetColor>
void WritePixels(const ::DirectX::Image& srcImage,
                 size_t pixelSize,
                 const ::DirectX::Image& destImage,
                 GetColor&& getColor) {
  for (size_t y = 0; y < srcImage.height; ++y) {
    const uint8_t* src = srcImage.pixels + y * srcImage.rowPitch;
    uint8_t* dest = destImage.pixels + y * destImage.rowPitch;
    for (size_t x = 0; x < srcImage.width; ++x, src += pixelSize, dest += 4) {
      const Color color = getColor(src);
      dest[0] = color[0];
      dest[1] = color[1];
      dest[2] = color[2];
      dest[3] = std::numeric_limits<uint8_t>::max();
    }
  }
}

// Depth is stretched from the range of the values in the image to grayscale, as depth values
// tend to occupy a small part of the range of the format. Stencil is shown in palette colors,
// as its values are identifiers or bit masks rather than magnitudes.
HRESULT ConvertDepthStencil(const ::DirectX::Image& srcImage,
                            DepthStencilData data,
                            const std::optional<std::pair<float, float>>& rescaleRange,
                            ::DirectX::ScratchImage& destScratchImage) {
  HRESULT hr = destScratchImage.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, srcImage.width,
                                             srcImage.height, 1, 1);
  if (hr != S_OK) {
    return hr;
  }
  const ::DirectX::Image* destImage = destScratchImage.GetImage(0, 0, 0);
  const size_t pixelSize = GetPixelSize(data);

  if (data == DepthStencilData::Stencil) {
    WritePixels(srcImage, pixelSize, *destImage,
                [](const uint8_t* pixel) { return GetPalette()[*pixel]; });
    return S_OK;
  }

  double minDepth = std::numeric_limits<double>::max();
  double maxDepth = std::numeric_limits<double>::lowest();
  for (size_t y = 0; y < srcImage.height; ++y) {
    const uint8_t* src = srcImage.pixels + y * srcImage.rowPitch;
    for (size_t x = 0; x < srcImage.width; ++x, src += pixelSize) {
      const double depth = ReadDepth(src, data);
      if (std::isfinite(depth)) {
        minDepth = std::min(minDepth, depth);
        maxDepth = std::max(maxDepth, depth);
      }
    }
  }
  ApplyRescaleRange(rescaleRange, minDepth, maxDepth);

  WritePixels(srcImage, pixelSize, *destImage, [&](const uint8_t* pixel) {
    const uint8_t gray = StretchToByte(ReadDepth(pixel, data), minDepth, maxDepth);
    return Color{gray, gray, gray};
  });

  return S_OK;
}

// The palette of a palettized texture is not a part of it, so its indices are shown in palette
// colors, as stencil is.
HRESULT ConvertPaletteIndices(const ::DirectX::Image& srcImage,
                              ::DirectX::ScratchImage& destScratchImage) {
  // The index is in the lower bits and alpha in the upper ones, except for IA44
  size_t pixelSize = 1;
  unsigned indexShift = 0;
  uint8_t indexMask = 0xFF;
  switch (srcImage.format) {
  case DXGI_FORMAT_AI44:
    indexMask = 0x0F;
    break;
  case DXGI_FORMAT_IA44:
    indexShift = 4;
    indexMask = 0x0F;
    break;
  case DXGI_FORMAT_A8P8:
    pixelSize = 2;
    break;
  default:
    break;
  }

  HRESULT hr = destScratchImage.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, srcImage.width,
                                             srcImage.height, 1, 1);
  if (hr != S_OK) {
    return hr;
  }
  WritePixels(srcImage, pixelSize, *destScratchImage.GetImage(0, 0, 0), [&](const uint8_t* pixel) {
    return GetPalette()[(*pixel >> indexShift) & indexMask];
  });

  return S_OK;
}

enum class ColorChannels {
  Red,
  Alpha,
  RedGreen,
  Color
};

ColorChannels GetColorChannels(DXGI_FORMAT format) {
  switch (format) {
  case DXGI_FORMAT_R32_FLOAT:
  case DXGI_FORMAT_R32_UINT:
  case DXGI_FORMAT_R32_SINT:
  case DXGI_FORMAT_R16_FLOAT:
  case DXGI_FORMAT_R16_UNORM:
  case DXGI_FORMAT_R16_UINT:
  case DXGI_FORMAT_R16_SNORM:
  case DXGI_FORMAT_R16_SINT:
  case DXGI_FORMAT_R8_UNORM:
  case DXGI_FORMAT_R8_UINT:
  case DXGI_FORMAT_R8_SNORM:
  case DXGI_FORMAT_R8_SINT:
  case DXGI_FORMAT_R1_UNORM:
  case DXGI_FORMAT_BC4_UNORM:
  case DXGI_FORMAT_BC4_SNORM:
    return ColorChannels::Red;
  case DXGI_FORMAT_A8_UNORM:
    return ColorChannels::Alpha;
  case DXGI_FORMAT_R32G32_FLOAT:
  case DXGI_FORMAT_R32G32_UINT:
  case DXGI_FORMAT_R32G32_SINT:
  case DXGI_FORMAT_R16G16_FLOAT:
  case DXGI_FORMAT_R16G16_UNORM:
  case DXGI_FORMAT_R16G16_UINT:
  case DXGI_FORMAT_R16G16_SNORM:
  case DXGI_FORMAT_R16G16_SINT:
  case DXGI_FORMAT_R8G8_UNORM:
  case DXGI_FORMAT_R8G8_UINT:
  case DXGI_FORMAT_R8G8_SNORM:
  case DXGI_FORMAT_R8G8_SINT:
  case DXGI_FORMAT_BC5_UNORM:
  case DXGI_FORMAT_BC5_SNORM:
    return ColorChannels::RedGreen;
  default:
    return ColorChannels::Color;
  }
}

struct ColorMapping {
  ColorChannels Channels{};
  // Values mapped to black and white, unless they are taken from the image
  double MinValue{};
  double MaxValue{};
  // Takes the mapped values from the range of the values in the image
  bool Stretch{};
  // Channels are stretched from a common range, which keeps the hue
  bool CommonRange{};
  // Leaves the brightest pixels out of the range, as they would make the rest of the image dark
  bool ClipHighlights{};
};

// Normalized values are mapped from the range of their format, so their images can be compared
// directly. Float and integer values have no such range, so they are stretched from the range
// of the values in the image. No mapping is returned for the formats written as they are.
std::optional<ColorMapping> GetColorMapping(DXGI_FORMAT format, bool rescale) {
  if (::DirectX::IsPlanar(format) || ::DirectX::IsPalettized(format) ||
      ::DirectX::IsTypeless(format)) {
    return std::nullopt;
  }

  ColorMapping mapping{};
  mapping.Channels = GetColorChannels(format);
  const bool color = mapping.Channels == ColorChannels::Color;

  switch (::DirectX::FormatDataType(format)) {
  case ::DirectX::FORMAT_TYPE_UNORM:
    if (rescale) {
      if (format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
          (color && ::DirectX::IsCompressed(format))) {
        return std::nullopt;
      }
    } else if (color || mapping.Channels == ColorChannels::RedGreen) {
      return std::nullopt;
    }
    mapping.MaxValue = 1.0;
    mapping.Stretch = rescale;
    mapping.CommonRange = color;
    break;
  case ::DirectX::FORMAT_TYPE_SNORM:
    mapping.MinValue = -1.0;
    mapping.MaxValue = 1.0;
    mapping.Stretch = rescale;
    mapping.CommonRange = color;
    break;
  case ::DirectX::FORMAT_TYPE_FLOAT:
    mapping.Stretch = true;
    mapping.CommonRange = color;
    mapping.ClipHighlights = color && !rescale;
    break;
  case ::DirectX::FORMAT_TYPE_UINT:
  case ::DirectX::FORMAT_TYPE_SINT:
    mapping.Stretch = true;
    break;
  default:
    return std::nullopt;
  }
  return mapping;
}

HRESULT ConvertColor(const ::DirectX::Image& srcImage,
                     const ColorMapping& mapping,
                     const std::optional<std::pair<float, float>>& rescaleRange,
                     ::DirectX::ScratchImage& destScratchImage) {
  const ::DirectX::Image* image = &srcImage;
  ::DirectX::ScratchImage decompressedImage;
  if (::DirectX::IsCompressed(srcImage.format)) {
    HRESULT hr = ::DirectX::Decompress(srcImage, DXGI_FORMAT_R32G32B32A32_FLOAT, decompressedImage);
    if (hr != S_OK) {
      return hr;
    }
    image = decompressedImage.GetImage(0, 0, 0);
  }

  const unsigned firstChannel = mapping.Channels == ColorChannels::Alpha ? 3 : 0;
  unsigned channelCount = 1;
  if (mapping.Channels == ColorChannels::RedGreen) {
    channelCount = 2;
  } else if (mapping.Channels == ColorChannels::Color) {
    channelCount = 3;
  }

  std::array<double, 3> minValues{};
  std::array<double, 3> maxValues{};
  minValues.fill(mapping.MinValue);
  maxValues.fill(mapping.MaxValue);

  if (mapping.Stretch) {
    minValues.fill(std::numeric_limits<double>::max());
    maxValues.fill(std::numeric_limits<double>::lowest());
    std::vector<float> pixelMaxValues;
    if (mapping.ClipHighlights) {
      pixelMaxValues.reserve(image->width * image->height);
    }

    HRESULT hr = ::DirectX::EvaluateImage(
        *image, [&](const ::DirectX::XMVECTOR* pixels, size_t width, size_t) {
          for (size_t x = 0; x < width; ++x) {
            bool finite = false;
            float pixelMaxValue = std::numeric_limits<float>::lowest();
            for (unsigned i = 0; i < channelCount; ++i) {
              const float value = ::DirectX::XMVectorGetByIndex(pixels[x], firstChannel + i);
              if (std::isfinite(value)) {
                minValues[i] = std::min<double>(minValues[i], value);
                maxValues[i] = std::max<double>(maxValues[i], value);
                pixelMaxValue = std::max(pixelMaxValue, value);
                finite = true;
              }
            }
            if (mapping.ClipHighlights && finite) {
              pixelMaxValues.push_back(pixelMaxValue);
            }
          }
        });
    if (hr != S_OK) {
      return hr;
    }

    if (mapping.CommonRange) {
      minValues.fill(*std::min_element(minValues.begin(), minValues.end()));
      maxValues.fill(*std::max_element(maxValues.begin(), maxValues.end()));
    }
    if (!pixelMaxValues.empty()) {
      const double notClippedPixels = 0.995;
      auto clipValue = pixelMaxValues.begin() +
                       static_cast<size_t>((pixelMaxValues.size() - 1) * notClippedPixels);
      std::nth_element(pixelMaxValues.begin(), clipValue, pixelMaxValues.end());
      // Not when most of the image has a single value, as nothing would be left to show
      if (*clipValue > minValues[0]) {
        maxValues.fill(*clipValue);
      }
    }
    for (unsigned i = 0; i < channelCount; ++i) {
      ApplyRescaleRange(rescaleRange, minValues[i], maxValues[i]);
    }
  }

  HRESULT hr =
      destScratchImage.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, image->width, image->height, 1, 1);
  if (hr != S_OK) {
    return hr;
  }
  const ::DirectX::Image* destImage = destScratchImage.GetImage(0, 0, 0);

  return ::DirectX::EvaluateImage(
      *image, [&](const ::DirectX::XMVECTOR* pixels, size_t width, size_t y) {
        uint8_t* dest = destImage->pixels + y * destImage->rowPitch;
        for (size_t x = 0; x < width; ++x, dest += 4) {
          Color color{};
          for (unsigned i = 0; i < channelCount; ++i) {
            const float value = ::DirectX::XMVectorGetByIndex(pixels[x], firstChannel + i);
            color[i] = StretchToByte(value, minValues[i], maxValues[i]);
          }
          if (channelCount == 1) {
            color[1] = color[2] = color[0];
          }
          dest[0] = color[0];
          dest[1] = color[1];
          dest[2] = color[2];
          dest[3] = std::numeric_limits<uint8_t>::max();
        }
      });
}

DXGI_FORMAT GetResolveFormat(const D3D12_RESOURCE_DESC& desc,
                             unsigned subresource,
                             DXGI_FORMAT subresourceFormat) {
  unsigned planeSlice = GetPlaneSlice(desc, subresource);

  switch (desc.Format) {
  case DXGI_FORMAT_R32G8X24_TYPELESS:
  case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
  case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
  case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
    return planeSlice == 0 ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS
                           : DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
  case DXGI_FORMAT_R24G8_TYPELESS:
  case DXGI_FORMAT_D24_UNORM_S8_UINT:
  case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
  case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
    return planeSlice == 0 ? DXGI_FORMAT_R24_UNORM_X8_TYPELESS : DXGI_FORMAT_X24_TYPELESS_G8_UINT;
  default:
    return subresourceFormat;
  }
}

} // namespace

ResourceDump::ResourceDump(ImageFormat format, const std::string& textureRescaleRange)
    : m_Format(format) {
  if (!textureRescaleRange.empty()) {
    try {
      float min = std::stof(textureRescaleRange);
      size_t pos = textureRescaleRange.find('-');
      if (pos == std::string::npos) {
        throw std::invalid_argument("TextureRescaleRange: missing '-' separator");
      }
      float max = std::stof(textureRescaleRange.substr(pos + 1));
      if (min < 0 || min > 1 || min > max || max < 0 || max > 1) {
        throw std::invalid_argument("TextureRescaleRange: values out of range");
      }
      m_TextureRescaleRange = std::make_pair(min, max);
    } catch (...) {
      LOG_ERROR << "Improper TextureRescaleRange.";
    }
  }
}

ResourceDump::~ResourceDump() {
  WaitUntilDumped();
}

void ResourceDump::WaitUntilDumped() {
  std::vector<GpuExecutionTracker::Executable*>& executables =
      m_GpuExecutionTracker.GetReadyExecutables();
  for (GpuExecutionTracker::Executable* executable : executables) {
    ThreadInfo* threadInfo = static_cast<ThreadInfo*>(executable);
    if (threadInfo->DumpThread->joinable()) {
      threadInfo->DumpThread->join();
    }
    delete threadInfo;
  }
  executables.clear();
}

void ResourceDump::DumpResource(ID3D12GraphicsCommandList* commandList,
                                ID3D12Resource* resource,
                                unsigned subresource,
                                BarrierState resourceState,
                                const std::wstring& dumpName,
                                unsigned mipLevel,
                                DXGI_FORMAT format) {

  DumpInfo* dumpInfo = new DumpInfo();
  dumpInfo->Subresource = subresource;
  dumpInfo->DumpName = dumpName;
  dumpInfo->MipLevel = mipLevel;
  dumpInfo->SubresourceFormat = format;

  StageResource(commandList, resource, resourceState, *dumpInfo);
}

void ResourceDump::StageResource(ID3D12GraphicsCommandList* commandList,
                                 ID3D12Resource* resource,
                                 BarrierState resourceState,
                                 DumpInfo& dumpInfo,
                                 bool dependent) {

  Microsoft::WRL::ComPtr<ID3D12Device> device;
  HRESULT hr = resource->GetDevice(IID_PPV_ARGS(&device));
  GITS_ASSERT(hr == S_OK);

  dumpInfo.Desc = resource->GetDesc();
  if (dumpInfo.Desc.Format == DXGI_FORMAT_420_OPAQUE) {
    // The layout of the format is not defined, so its data can't be copied
    static bool logged = false;
    if (!logged) {
      LOG_WARNING << "ResourceDump - textures in 420_OPAQUE format can't be dumped.";
      logged = true;
    }
    if (!dependent) {
      m_StagedResources[commandList].push_back(&dumpInfo);
    }
    return;
  }

  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  if (dumpInfo.Desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
    D3D12_RESOURCE_DESC desc = dumpInfo.Desc;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    desc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;

    UINT64 size{};
    GetCopyableFootprintsSafe(device.Get(), &desc, dumpInfo.Subresource, 1, 0, &footprint, nullptr,
                              nullptr, &size);
    dumpInfo.Size = size;
    dumpInfo.Width = footprint.Footprint.Width;
    dumpInfo.Height = footprint.Footprint.Height;
    dumpInfo.RowPitch = footprint.Footprint.RowPitch;
    dumpInfo.SubresourceFormat =
        GetDumpableFormat(footprint.Footprint.Format, dumpInfo.SubresourceFormat);
  } else if (!dumpInfo.Size || dumpInfo.Offset + dumpInfo.Size > dumpInfo.Desc.Width) {
    if (dumpInfo.Size) {
      static bool logged = false;
      if (!logged) {
        LOG_WARNING << "ResourceDump - size of buffer region adjusted not to exceed buffer "
                       "boundaries.";
        logged = true;
      }
    }
    dumpInfo.Size = dumpInfo.Desc.Width - dumpInfo.Offset;
  }
  {
    D3D12_HEAP_PROPERTIES heapProperties{};
    heapProperties.Type = D3D12_HEAP_TYPE_READBACK;
    heapProperties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    heapProperties.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    heapProperties.CreationNodeMask = 1;
    heapProperties.VisibleNodeMask = 1;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = dumpInfo.Size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    HRESULT hr = device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &desc,
                                                 D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 IID_PPV_ARGS(&dumpInfo.StagingBuffer));
    if (hr != S_OK) {
      if (hr == E_OUTOFMEMORY) {
        LOG_ERROR << "Resource dumping - create staging buffer failed - E_OUTOFMEMORY - try with "
                     "less resources.";
      } else {
        LOG_ERROR << "Resource dumping - create staging buffer failed - 0x" << std::hex << hr
                  << std::dec << " - try with less resources.";
      }
      exit(EXIT_FAILURE);
    }
  }
  if (dumpInfo.Desc.SampleDesc.Count > 1) {
    {
      D3D12_HEAP_PROPERTIES heapProperties{};
      heapProperties.Type = D3D12_HEAP_TYPE_DEFAULT;
      heapProperties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
      heapProperties.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
      heapProperties.CreationNodeMask = 1;
      heapProperties.VisibleNodeMask = 1;

      D3D12_RESOURCE_DESC desc = dumpInfo.Desc;
      desc.SampleDesc.Count = 1;
      desc.SampleDesc.Quality = 0;
      desc.Flags = D3D12_RESOURCE_FLAG_NONE;
      desc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;

      HRESULT hr = device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &desc,
                                                   D3D12_RESOURCE_STATE_RESOLVE_DEST, nullptr,
                                                   IID_PPV_ARGS(&dumpInfo.ResolvedResource));
      if (hr != S_OK) {
        if (hr == E_OUTOFMEMORY) {
          LOG_ERROR
              << "Resource dumping - create resolved resource failed - E_OUTOFMEMORY - try with "
                 "less resources.";
        } else {
          LOG_ERROR << "Resource dumping - create resolved resource failed - 0x" << std::hex << hr
                    << std::dec << " - try with less resources.";
        }
        exit(EXIT_FAILURE);
      }
    }

    ResourceStateEnhanced resourceStateEnhanced(commandList, resource, resourceState,
                                                dumpInfo.Subresource);
    resourceStateEnhanced.SetState(D3D12_RESOURCE_STATE_RESOLVE_SOURCE);

    DXGI_FORMAT resolveFormat =
        GetResolveFormat(dumpInfo.Desc, dumpInfo.Subresource, dumpInfo.SubresourceFormat);
    if (resolveFormat == DXGI_FORMAT_X32_TYPELESS_G8X24_UINT ||
        resolveFormat == DXGI_FORMAT_X24_TYPELESS_G8_UINT) {
      // Stencil can't be resolved by averaging, MIN/MAX resolve modes have to be used
      Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList1> commandList1;
      HRESULT hr = commandList->QueryInterface(IID_PPV_ARGS(&commandList1));
      GITS_ASSERT(hr == S_OK);
      commandList1->ResolveSubresourceRegion(dumpInfo.ResolvedResource.Get(), dumpInfo.Subresource,
                                             0, 0, resource, dumpInfo.Subresource, nullptr,
                                             resolveFormat, D3D12_RESOLVE_MODE_MAX);
    } else {
      commandList->ResolveSubresource(dumpInfo.ResolvedResource.Get(), dumpInfo.Subresource,
                                      resource, dumpInfo.Subresource, resolveFormat);
    }

    resourceStateEnhanced.RevertState();
  }

  ID3D12Resource* copySourceResource = resource;
  ResourceStateEnhanced resourceStateEnhanced(commandList, resource, resourceState,
                                              dumpInfo.Subresource);
  if (dumpInfo.ResolvedResource.Get()) {
    copySourceResource = dumpInfo.ResolvedResource.Get();
    resourceStateEnhanced = ResourceStateEnhanced(commandList, copySourceResource,
                                                  BarrierState(D3D12_RESOURCE_STATE_RESOLVE_DEST),
                                                  dumpInfo.Subresource);
  }
  resourceStateEnhanced.SetState(D3D12_RESOURCE_STATE_COPY_SOURCE);

  if (dumpInfo.Desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
    commandList->CopyBufferRegion(dumpInfo.StagingBuffer.Get(), dumpInfo.Subresource, resource,
                                  dumpInfo.Offset, dumpInfo.Size);
  } else {
    D3D12_TEXTURE_COPY_LOCATION dest{};
    dest.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dest.pResource = dumpInfo.StagingBuffer.Get();
    dest.PlacedFootprint.Footprint = footprint.Footprint;
    dest.PlacedFootprint.Offset = 0;
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.pResource = copySourceResource;
    src.SubresourceIndex = dumpInfo.Subresource;
    commandList->CopyTextureRegion(&dest, 0, 0, 0, &src, nullptr);
  }

  if (!dumpInfo.ResolvedResource.Get()) {
    resourceStateEnhanced.RevertState();
  }

  if (!dependent) {
    m_StagedResources[commandList].push_back(&dumpInfo);
  }
}

void ResourceDump::ExecuteCommandLists(CommandKey key,
                                       ObjectKey commandQueueKey,
                                       ID3D12CommandQueue* commandQueue,
                                       ID3D12CommandList** commandLists,
                                       unsigned commandListNum) {

  bool found = false;
  for (unsigned i = 0; i < commandListNum; ++i) {
    auto it = m_StagedResources.find(commandLists[i]);
    if (it != m_StagedResources.end()) {
      found = true;
      break;
    }
  }
  if (!found) {
    return;
  }

  WaitUntilDumped();

  ThreadInfo* threadInfo = new ThreadInfo();
  SignalFence(commandQueue, *threadInfo);
  for (unsigned i = 0; i < commandListNum; ++i) {
    auto it = m_StagedResources.find(commandLists[i]);
    if (it != m_StagedResources.end()) {
      for (DumpInfo* dumpInfo : it->second) {
        threadInfo->DumpInfos.emplace_back(dumpInfo);
      }
      m_StagedResources.erase(it);
    }
  }

  threadInfo->DumpThread =
      std::make_unique<std::thread>(&ResourceDump::DumpStagedResources, this, threadInfo);

  m_GpuExecutionTracker.Execute(key, commandQueueKey, threadInfo);
}

void ResourceDump::CommandQueueWait(CommandKey key,
                                    ObjectKey commandQueueKey,
                                    ObjectKey fenceKey,
                                    UINT64 fenceValue) {
  m_GpuExecutionTracker.CommandQueueWait(key, commandQueueKey, fenceKey, fenceValue);
}

void ResourceDump::CommandQueueSignal(CommandKey key,
                                      ObjectKey commandQueueKey,
                                      ObjectKey fenceKey,
                                      UINT64 fenceValue) {
  m_GpuExecutionTracker.CommandQueueSignal(key, commandQueueKey, fenceKey, fenceValue);
}

void ResourceDump::FenceSignal(CommandKey key, ObjectKey fenceKey, UINT64 fenceValue) {
  m_GpuExecutionTracker.FenceSignal(key, fenceKey, fenceValue);
}

void ResourceDump::DirectStorageQueueWait(CommandKey key,
                                          ObjectKey queueKey,
                                          ObjectKey fenceKey,
                                          UINT64 fenceValue) {
  m_GpuExecutionTracker.DirectStorageQueueWait(key, queueKey, fenceKey, fenceValue);
}

void ResourceDump::DirectStorageQueueSignal(CommandKey key,
                                            ObjectKey queueKey,
                                            ObjectKey fenceKey,
                                            UINT64 fenceValue) {
  m_GpuExecutionTracker.DirectStorageQueueSignal(key, queueKey, fenceKey, fenceValue);
}

void ResourceDump::DirectStorageQueueSubmit(ObjectKey queueKey) {
  m_GpuExecutionTracker.DirectStorageQueueSubmit(queueKey);
}

void ResourceDump::DumpStagedResources(ThreadInfo* threadInfo) {

  struct Cleanup : public gits::noncopyable {
    Cleanup(ThreadInfo* threadInfo_) : threadInfo(threadInfo_) {}
    ~Cleanup() {
      for (auto& it : threadInfo->DumpInfos) {
        it.reset();
      }
    }
    Cleanup(const Cleanup&) = delete;
    Cleanup& operator=(const Cleanup&) = delete;
    ThreadInfo* threadInfo;
  } cleanup(threadInfo);

  do {
    WaitForSingleObject(threadInfo->FenceEvent, 10000);
  } while (threadInfo->Fence->GetCompletedValue() < 1);

  for (auto& dumpInfo : threadInfo->DumpInfos) {
    DumpStagedResource(*dumpInfo);
  }
}

void ResourceDump::DumpStagedResource(DumpInfo& dumpInfo) {
  if (!dumpInfo.StagingBuffer) {
    return;
  }

  void* data{};
  HRESULT hr = dumpInfo.StagingBuffer->Map(0, nullptr, &data);
  if (hr != S_OK) {
    auto printHr = [](HRESULT hr) {
      if (hr == E_OUTOFMEMORY) {
        return std::string("E_OUTOFMEMORY");
      } else if (hr == DXGI_ERROR_DEVICE_REMOVED) {
        return std::string("DXGI_ERROR_DEVICE_REMOVED");
      } else {
        std::stringstream s;
        s << "0x" << std::hex << hr;
        return s.str();
      }
    };
    std::string dumpName(dumpInfo.DumpName.begin(), dumpInfo.DumpName.end());
    LOG_ERROR << "ResourceDump - Map failed " << printHr(hr) << " " << dumpName;
    return;
  }

  if (dumpInfo.Desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
    DumpBuffer(dumpInfo, data);
  } else {
    DumpTexture(dumpInfo, data);
  }

  dumpInfo.StagingBuffer->Unmap(0, nullptr);
}

void ResourceDump::SignalFence(ID3D12CommandQueue* commandQueue, ThreadInfo& threadInfo) {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  HRESULT hr = commandQueue->GetDevice(IID_PPV_ARGS(&device));
  GITS_ASSERT(hr == S_OK);
  hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&threadInfo.Fence));
  GITS_ASSERT(hr == S_OK);
  threadInfo.FenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
  GITS_ASSERT(threadInfo.FenceEvent);
  hr = threadInfo.Fence->SetEventOnCompletion(1, threadInfo.FenceEvent);
  GITS_ASSERT(hr == S_OK);
  hr = commandQueue->Signal(threadInfo.Fence.Get(), 1);
  GITS_ASSERT(hr == S_OK);
}

void ResourceDump::DumpBuffer(DumpInfo& dumpInfo, void* data) {
  std::ofstream stream((dumpInfo.DumpName + L".txt").c_str());
  uint8_t* byteData = static_cast<uint8_t*>(data);
  for (unsigned i = 0; i < dumpInfo.Desc.Width; ++i) {
    if (i % 8 == 0 && i > 0) {
      stream << "\n";
    }
    stream << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(byteData[i]);
  }
}

void ResourceDump::DumpTexture(DumpInfo& dumpInfo, void* data) {
  DXGI_FORMAT format = dumpInfo.SubresourceFormat;
  if (format == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS) {
    format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  } else if (format == DXGI_FORMAT_R24_UNORM_X8_TYPELESS) {
    format = DXGI_FORMAT_D24_UNORM_S8_UINT;
  }

  unsigned depth = dumpInfo.Desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D
                       ? dumpInfo.Desc.DepthOrArraySize
                       : 1;

  // The copied subresource has the size of the plane for planar formats, which can be smaller
  // than the texture, but is padded to whole blocks for block compressed formats
  size_t width = std::min<size_t>(dumpInfo.Width,
                                  std::max<size_t>(dumpInfo.Desc.Width >> dumpInfo.MipLevel, 1));
  size_t height = std::min<size_t>(dumpInfo.Height,
                                   std::max<size_t>(dumpInfo.Desc.Height >> dumpInfo.MipLevel, 1));

  if (m_Format == ImageFormat::DDS) {

    // For DDS, we can write the image directly without conversion
    size_t slicePitch = dumpInfo.Size / depth;
    for (unsigned slice = 0; slice < depth; ++slice) {
      std::wstring dumpNameW = dumpInfo.DumpName;
      if (depth > 1) {
        dumpNameW += L"_slice_" + std::to_wstring(slice);
      }
      uint8_t* pixels = reinterpret_cast<uint8_t*>(data) + slice * slicePitch;
      WriteImage(dumpNameW, ImageFormat::DDS, pixels, format, width, height, dumpInfo.RowPitch);
    }
    return;
  }

  KeepWicComAlive();

  DXGI_FORMAT destFormat =
      ::DirectX::IsSRGB(format) ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
  DepthStencilData depthStencilData = GetDepthStencilData(dumpInfo.Desc, dumpInfo.Subresource);
  std::optional<ColorMapping> colorMapping =
      GetColorMapping(format, m_TextureRescaleRange.has_value());

  for (unsigned slice = 0; slice < depth; ++slice) {

    std::wstring dumpNameW = dumpInfo.DumpName;
    if (depth > 1) {
      dumpNameW += L"_slice_" + std::to_wstring(slice);
    }
    std::string dumpNameA(dumpNameW.begin(), dumpNameW.end());

    ::DirectX::Image image{};
    image.width = width;
    image.height = height;
    image.format = format;
    image.rowPitch = dumpInfo.RowPitch;
    image.slicePitch = dumpInfo.Size / depth;
    image.pixels = reinterpret_cast<uint8_t*>(data) + slice * image.slicePitch;

    static thread_local bool initialized = false;
    const ::DirectX::Image* imageConverted{};
    ::DirectX::ScratchImage scratchImage;
    if (depthStencilData != DepthStencilData::None) {
      HRESULT hr =
          ConvertDepthStencil(image, depthStencilData, m_TextureRescaleRange, scratchImage);
      if (hr != S_OK) {
        LOG_ERROR << "Dumping " + dumpNameA + " format "
                  << FormatToString(dumpInfo.SubresourceFormat)
                  << " failed in depth stencil conversion 0x" << std::hex << hr << std::dec;
        return;
      }
      imageConverted = scratchImage.GetImage(0, 0, 0);
    } else if (::DirectX::IsPalettized(image.format)) {
      HRESULT hr = ConvertPaletteIndices(image, scratchImage);
      if (hr != S_OK) {
        LOG_ERROR << "Dumping " + dumpNameA + " format "
                  << FormatToString(dumpInfo.SubresourceFormat)
                  << " failed in palette index conversion 0x" << std::hex << hr << std::dec;
        return;
      }
      imageConverted = scratchImage.GetImage(0, 0, 0);
    } else if (colorMapping.has_value()) {
      HRESULT hr = ConvertColor(image, *colorMapping, m_TextureRescaleRange, scratchImage);
      if (hr != S_OK) {
        LOG_ERROR << "Dumping " + dumpNameA + " format "
                  << FormatToString(dumpInfo.SubresourceFormat) << " failed in color conversion 0x"
                  << std::hex << hr << std::dec;
        return;
      }
      imageConverted = scratchImage.GetImage(0, 0, 0);
    } else if (::DirectX::IsCompressed(image.format)) {
      HRESULT hr = ::DirectX::Decompress(image, destFormat, scratchImage);
      if (hr != S_OK) {
        LOG_ERROR << "Dumping " + dumpNameA + " format "
                  << FormatToString(dumpInfo.SubresourceFormat) << " failed in Decompress 0x"
                  << std::hex << hr << std::dec;
        return;
      }
      imageConverted = scratchImage.GetImage(0, 0, 0);
    } else if (image.format != DXGI_FORMAT_R8G8B8A8_UNORM &&
               image.format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
      HRESULT hr{};
      auto convert = [&]() {
        auto filter = ::DirectX::TEX_FILTER_DEFAULT;
        if (Configurator::Get().directx.player.portability.useStbImage) {
          // If stb_image is used, force non-WIC path since the goal is portability
          filter = ::DirectX::TEX_FILTER_FORCE_NON_WIC;
        }
        hr = ::DirectX::Convert(image, destFormat, filter, ::DirectX::TEX_THRESHOLD_DEFAULT,
                                scratchImage);
      };
      convert();
      if (!initialized && hr != S_OK) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        convert();
        initialized = true;
      }
      if (hr != S_OK) {
        LOG_ERROR << "Dumping " + dumpNameA + " format "
                  << FormatToString(dumpInfo.SubresourceFormat) << " failed 0x" << std::hex << hr
                  << std::dec;
        return;
      }

      imageConverted = scratchImage.GetImage(0, 0, 0);
    } else {
      imageConverted = &image;
    }
    if (!imageConverted) {
      LOG_ERROR << "Dumping " + dumpNameA + " format " << FormatToString(dumpInfo.SubresourceFormat)
                << " failed: imageConverted is nullptr";
      return;
    }

    WriteImage(dumpNameW, m_Format, imageConverted->pixels, imageConverted->format,
               imageConverted->width, imageConverted->height, imageConverted->rowPitch);
  }
}

DXGI_FORMAT ResourceDump::GetDumpableFormat(DXGI_FORMAT format, DXGI_FORMAT viewFormat) {
  // The format a typeless resource is viewed with tells how its data is to be interpreted
  if (viewFormat != DXGI_FORMAT_UNKNOWN && !::DirectX::IsTypeless(viewFormat) &&
      !::DirectX::IsDepthStencil(viewFormat) && ::DirectX::MakeTypeless(viewFormat) == format) {
    return viewFormat;
  }

  switch (format) {
  case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    return DXGI_FORMAT_R32G32B32A32_FLOAT;
  case DXGI_FORMAT_R32G32B32_TYPELESS:
    return DXGI_FORMAT_R32G32B32_FLOAT;
  case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    return DXGI_FORMAT_R16G16B16A16_UNORM;
  case DXGI_FORMAT_R32G32_TYPELESS:
    return DXGI_FORMAT_R32G32_FLOAT;
  case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    return DXGI_FORMAT_R10G10B10A2_UNORM;
  case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    return DXGI_FORMAT_R8G8B8A8_UNORM;
  case DXGI_FORMAT_R16G16_TYPELESS:
    return DXGI_FORMAT_R16G16_UNORM;
  case DXGI_FORMAT_R32_TYPELESS:
    return DXGI_FORMAT_R32_FLOAT;
  case DXGI_FORMAT_R8G8_TYPELESS:
    return DXGI_FORMAT_R8G8_UNORM;
  case DXGI_FORMAT_R16_TYPELESS:
    return DXGI_FORMAT_R16_UNORM;
  case DXGI_FORMAT_R8_TYPELESS:
    return DXGI_FORMAT_R8_UNORM;
  case DXGI_FORMAT_BC1_TYPELESS:
    return DXGI_FORMAT_BC1_UNORM;
  case DXGI_FORMAT_BC2_TYPELESS:
    return DXGI_FORMAT_BC2_UNORM;
  case DXGI_FORMAT_BC3_TYPELESS:
    return DXGI_FORMAT_BC3_UNORM;
  case DXGI_FORMAT_BC4_TYPELESS:
    return DXGI_FORMAT_BC4_UNORM;
  case DXGI_FORMAT_BC5_TYPELESS:
    return DXGI_FORMAT_BC5_UNORM;
  case DXGI_FORMAT_BC6H_TYPELESS:
    return DXGI_FORMAT_BC6H_UF16;
  case DXGI_FORMAT_BC7_TYPELESS:
    return DXGI_FORMAT_BC7_UNORM;
  case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    return DXGI_FORMAT_B8G8R8A8_UNORM;
  case DXGI_FORMAT_B8G8R8X8_TYPELESS:
    return DXGI_FORMAT_B8G8R8X8_UNORM;
  case DXGI_FORMAT_R32G8X24_TYPELESS:
  case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
  case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
  case DXGI_FORMAT_R24G8_TYPELESS:
  case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
  case DXGI_FORMAT_D24_UNORM_S8_UINT:
    return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
  case DXGI_FORMAT_D32_FLOAT:
    return DXGI_FORMAT_R32_FLOAT;
  default:
    return format;
  }
}

std::string ResourceDump::FormatToString(DXGI_FORMAT value) {
  switch (value) {
  case DXGI_FORMAT_UNKNOWN:
    return "UNKNOWN";
    break;
  case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    return "R32G32B32A32_TYPELESS";
    break;
  case DXGI_FORMAT_R32G32B32A32_FLOAT:
    return "R32G32B32A32_FLOAT";
    break;
  case DXGI_FORMAT_R32G32B32A32_UINT:
    return "R32G32B32A32_UINT";
    break;
  case DXGI_FORMAT_R32G32B32A32_SINT:
    return "R32G32B32A32_SINT";
    break;
  case DXGI_FORMAT_R32G32B32_TYPELESS:
    return "R32G32B32_TYPELESS";
    break;
  case DXGI_FORMAT_R32G32B32_FLOAT:
    return "R32G32B32_FLOAT";
    break;
  case DXGI_FORMAT_R32G32B32_UINT:
    return "R32G32B32_UINT";
    break;
  case DXGI_FORMAT_R32G32B32_SINT:
    return "R32G32B32_SINT";
    break;
  case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    return "R16G16B16A16_TYPELESS";
    break;
  case DXGI_FORMAT_R16G16B16A16_FLOAT:
    return "R16G16B16A16_FLOAT";
    break;
  case DXGI_FORMAT_R16G16B16A16_UNORM:
    return "R16G16B16A16_UNORM";
    break;
  case DXGI_FORMAT_R16G16B16A16_UINT:
    return "R16G16B16A16_UINT";
    break;
  case DXGI_FORMAT_R16G16B16A16_SNORM:
    return "R16G16B16A16_SNORM";
    break;
  case DXGI_FORMAT_R16G16B16A16_SINT:
    return "R16G16B16A16_SINT";
    break;
  case DXGI_FORMAT_R32G32_TYPELESS:
    return "R32G32_TYPELESS";
    break;
  case DXGI_FORMAT_R32G32_FLOAT:
    return "R32G32_FLOAT";
    break;
  case DXGI_FORMAT_R32G32_UINT:
    return "R32G32_UINT";
    break;
  case DXGI_FORMAT_R32G32_SINT:
    return "R32G32_SINT";
    break;
  case DXGI_FORMAT_R32G8X24_TYPELESS:
    return "R32G8X24_TYPELESS";
    break;
  case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    return "D32_FLOAT_S8X24_UINT";
    break;
  case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
    return "R32_FLOAT_X8X24_TYPELESS";
    break;
  case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
    return "X32_TYPELESS_G8X24_UINT";
    break;
  case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    return "R10G10B10A2_TYPELESS";
    break;
  case DXGI_FORMAT_R10G10B10A2_UNORM:
    return "R10G10B10A2_UNORM";
    break;
  case DXGI_FORMAT_R10G10B10A2_UINT:
    return "R10G10B10A2_UINT";
    break;
  case DXGI_FORMAT_R11G11B10_FLOAT:
    return "R11G11B10_FLOAT";
    break;
  case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    return "R8G8B8A8_TYPELESS";
    break;
  case DXGI_FORMAT_R8G8B8A8_UNORM:
    return "R8G8B8A8_UNORM";
    break;
  case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    return "R8G8B8A8_UNORM_SRGB";
    break;
  case DXGI_FORMAT_R8G8B8A8_UINT:
    return "R8G8B8A8_UINT";
    break;
  case DXGI_FORMAT_R8G8B8A8_SNORM:
    return "R8G8B8A8_SNORM";
    break;
  case DXGI_FORMAT_R8G8B8A8_SINT:
    return "R8G8B8A8_SINT";
    break;
  case DXGI_FORMAT_R16G16_TYPELESS:
    return "R16G16_TYPELESS";
    break;
  case DXGI_FORMAT_R16G16_FLOAT:
    return "R16G16_FLOAT";
    break;
  case DXGI_FORMAT_R16G16_UNORM:
    return "R16G16_UNORM";
    break;
  case DXGI_FORMAT_R16G16_UINT:
    return "R16G16_UINT";
    break;
  case DXGI_FORMAT_R16G16_SNORM:
    return "R16G16_SNORM";
    break;
  case DXGI_FORMAT_R16G16_SINT:
    return "R16G16_SINT";
    break;
  case DXGI_FORMAT_R32_TYPELESS:
    return "R32_TYPELESS";
    break;
  case DXGI_FORMAT_D32_FLOAT:
    return "D32_FLOAT";
    break;
  case DXGI_FORMAT_R32_FLOAT:
    return "R32_FLOAT";
    break;
  case DXGI_FORMAT_R32_UINT:
    return "R32_UINT";
    break;
  case DXGI_FORMAT_R32_SINT:
    return "R32_SINT";
    break;
  case DXGI_FORMAT_R24G8_TYPELESS:
    return "R24G8_TYPELESS";
    break;
  case DXGI_FORMAT_D24_UNORM_S8_UINT:
    return "D24_UNORM_S8_UINT";
    break;
  case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
    return "R24_UNORM_X8_TYPELESS";
    break;
  case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
    return "X24_TYPELESS_G8_UINT";
    break;
  case DXGI_FORMAT_R8G8_TYPELESS:
    return "R8G8_TYPELESS";
    break;
  case DXGI_FORMAT_R8G8_UNORM:
    return "R8G8_UNORM";
    break;
  case DXGI_FORMAT_R8G8_UINT:
    return "R8G8_UINT";
    break;
  case DXGI_FORMAT_R8G8_SNORM:
    return "R8G8_SNORM";
    break;
  case DXGI_FORMAT_R8G8_SINT:
    return "R8G8_SINT";
    break;
  case DXGI_FORMAT_R16_TYPELESS:
    return "R16_TYPELESS";
    break;
  case DXGI_FORMAT_R16_FLOAT:
    return "R16_FLOAT";
    break;
  case DXGI_FORMAT_D16_UNORM:
    return "D16_UNORM";
    break;
  case DXGI_FORMAT_R16_UNORM:
    return "R16_UNORM";
    break;
  case DXGI_FORMAT_R16_UINT:
    return "R16_UINT";
    break;
  case DXGI_FORMAT_R16_SNORM:
    return "R16_SNORM";
    break;
  case DXGI_FORMAT_R16_SINT:
    return "R16_SINT";
    break;
  case DXGI_FORMAT_R8_TYPELESS:
    return "R8_TYPELESS";
    break;
  case DXGI_FORMAT_R8_UNORM:
    return "R8_UNORM";
    break;
  case DXGI_FORMAT_R8_UINT:
    return "R8_UINT";
    break;
  case DXGI_FORMAT_R8_SNORM:
    return "R8_SNORM";
    break;
  case DXGI_FORMAT_R8_SINT:
    return "R8_SINT";
    break;
  case DXGI_FORMAT_A8_UNORM:
    return "A8_UNORM";
    break;
  case DXGI_FORMAT_R1_UNORM:
    return "R1_UNORM";
    break;
  case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
    return "R9G9B9E5_SHAREDEXP";
    break;
  case DXGI_FORMAT_R8G8_B8G8_UNORM:
    return "R8G8_B8G8_UNORM";
    break;
  case DXGI_FORMAT_G8R8_G8B8_UNORM:
    return "G8R8_G8B8_UNORM";
    break;
  case DXGI_FORMAT_BC1_TYPELESS:
    return "BC1_TYPELESS";
    break;
  case DXGI_FORMAT_BC1_UNORM:
    return "BC1_UNORM";
    break;
  case DXGI_FORMAT_BC1_UNORM_SRGB:
    return "BC1_UNORM_SRGB";
    break;
  case DXGI_FORMAT_BC2_TYPELESS:
    return "BC2_TYPELESS";
    break;
  case DXGI_FORMAT_BC2_UNORM:
    return "BC2_UNORM";
    break;
  case DXGI_FORMAT_BC2_UNORM_SRGB:
    return "BC2_UNORM_SRGB";
    break;
  case DXGI_FORMAT_BC3_TYPELESS:
    return "BC3_TYPELESS";
    break;
  case DXGI_FORMAT_BC3_UNORM:
    return "BC3_UNORM";
    break;
  case DXGI_FORMAT_BC3_UNORM_SRGB:
    return "BC3_UNORM_SRGB";
    break;
  case DXGI_FORMAT_BC4_TYPELESS:
    return "BC4_TYPELESS";
    break;
  case DXGI_FORMAT_BC4_UNORM:
    return "BC4_UNORM";
    break;
  case DXGI_FORMAT_BC4_SNORM:
    return "BC4_SNORM";
    break;
  case DXGI_FORMAT_BC5_TYPELESS:
    return "BC5_TYPELESS";
    break;
  case DXGI_FORMAT_BC5_UNORM:
    return "BC5_UNORM";
    break;
  case DXGI_FORMAT_BC5_SNORM:
    return "BC5_SNORM";
    break;
  case DXGI_FORMAT_B5G6R5_UNORM:
    return "B5G6R5_UNORM";
    break;
  case DXGI_FORMAT_B5G5R5A1_UNORM:
    return "B5G5R5A1_UNORM";
    break;
  case DXGI_FORMAT_B8G8R8A8_UNORM:
    return "B8G8R8A8_UNORM";
    break;
  case DXGI_FORMAT_B8G8R8X8_UNORM:
    return "B8G8R8X8_UNORM";
    break;
  case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
    return "R10G10B10_XR_BIAS_A2_UNORM";
    break;
  case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    return "B8G8R8A8_TYPELESS";
    break;
  case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    return "B8G8R8A8_UNORM_SRGB";
    break;
  case DXGI_FORMAT_B8G8R8X8_TYPELESS:
    return "B8G8R8X8_TYPELESS";
    break;
  case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    return "B8G8R8X8_UNORM_SRGB";
    break;
  case DXGI_FORMAT_BC6H_TYPELESS:
    return "BC6H_TYPELESS";
    break;
  case DXGI_FORMAT_BC6H_UF16:
    return "BC6H_UF16";
    break;
  case DXGI_FORMAT_BC6H_SF16:
    return "BC6H_SF16";
    break;
  case DXGI_FORMAT_BC7_TYPELESS:
    return "BC7_TYPELESS";
    break;
  case DXGI_FORMAT_BC7_UNORM:
    return "BC7_UNORM";
    break;
  case DXGI_FORMAT_BC7_UNORM_SRGB:
    return "BC7_UNORM_SRGB";
    break;
  case DXGI_FORMAT_AYUV:
    return "AYUV";
    break;
  case DXGI_FORMAT_Y410:
    return "Y410";
    break;
  case DXGI_FORMAT_Y416:
    return "Y416";
    break;
  case DXGI_FORMAT_NV12:
    return "NV12";
    break;
  case DXGI_FORMAT_P010:
    return "P010";
    break;
  case DXGI_FORMAT_P016:
    return "P016";
    break;
  case DXGI_FORMAT_420_OPAQUE:
    return "420_OPAQUE";
    break;
  case DXGI_FORMAT_YUY2:
    return "YUY2";
    break;
  case DXGI_FORMAT_Y210:
    return "Y210";
    break;
  case DXGI_FORMAT_Y216:
    return "Y216";
    break;
  case DXGI_FORMAT_NV11:
    return "NV11";
    break;
  case DXGI_FORMAT_AI44:
    return "AI44";
    break;
  case DXGI_FORMAT_IA44:
    return "IA44";
    break;
  case DXGI_FORMAT_P8:
    return "P8";
    break;
  case DXGI_FORMAT_A8P8:
    return "A8P8";
    break;
  case DXGI_FORMAT_B4G4R4A4_UNORM:
    return "B4G4R4A4_UNORM";
    break;
  case DXGI_FORMAT_P208:
    return "P208";
    break;
  case DXGI_FORMAT_V208:
    return "V208";
    break;
  case DXGI_FORMAT_V408:
    return "V408";
    break;
  case DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE:
    return "SAMPLER_FEEDBACK_MIN_MIP_OPAQUE";
    break;
  case DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE:
    return "SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE";
    break;
  case DXGI_FORMAT_A4B4G4R4_UNORM:
    return "A4B4G4R4_UNORM";
    break;
  case DXGI_FORMAT_FORCE_UINT:
    return "FORCE_UINT";
    break;
  default:
    return "unknown";
  }
}

} // namespace DirectX
} // namespace gits

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Host-only encode -> decode -> compare over the struct members the generated coders reach
// through a pointer-to-pointer (`const T* const*`). Those members need an offset table in the
// blob: the pointers the application handed us are meaningless in the player process, and the
// struct copied into the blob still holds the application's table pointer, so nothing can be
// written through it. Getting that wrong is silent - the decoded values are simply someone
// else's bytes - which is why it is worth a test that needs no driver.
//
// Covers every struct in vk.xml that currently hits those branches:
//   VkAccelerationStructureBuildGeometryInfoKHR::ppGeometries          (complex_struct)
//   VkMicromapBuildInfoEXT::ppUsageCounts                              (basic_struct)
//   VkAccelerationStructureTrianglesOpacityMicromapEXT::ppUsageCounts  (basic_struct)

#include "argumentCoders.h"
#include "argumentCodersAuto.h"
#include "commandCodersCustom.h"
#include "commandsCustom.h"

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <vector>

namespace {

// Encode src into a blob sized by GetSize, then decode it back in place. Returns the blob,
// which owns everything the decoded struct points at, so it must outlive the caller's use.
template <typename T>
std::vector<char> RoundTrip(const T& src, T*& outDecoded) {
  using gits::vulkan::Decode;
  using gits::vulkan::Encode;
  using gits::vulkan::GetSize;

  const uint32_t size = GetSize(&src, 1);
  UNSCOPED_INFO("GetSize covers at least the struct itself");
  REQUIRE(size >= sizeof(T));
  std::vector<char> blob(size, '\0');

  uint32_t encodeOffset = 0;
  Encode(&src, 1, blob.data(), encodeOffset);
  UNSCOPED_INFO("Encode stays within the size GetSize reserved");
  REQUIRE(encodeOffset <= size);

  outDecoded = reinterpret_cast<T*>(blob.data());
  uint32_t decodeOffset = 0;
  Decode(outDecoded, 1, blob.data(), decodeOffset);
  UNSCOPED_INFO("Decode consumes exactly what Encode produced");
  CHECK(decodeOffset == encodeOffset);
  return blob;
}

VkMicromapUsageEXT MakeUsage(uint32_t count, uint32_t subdivisionLevel, uint32_t format) {
  VkMicromapUsageEXT usage{};
  usage.count = count;
  usage.subdivisionLevel = subdivisionLevel;
  usage.format = format;
  return usage;
}

bool SameUsage(const VkMicromapUsageEXT& a, const VkMicromapUsageEXT& b) {
  return a.count == b.count && a.subdivisionLevel == b.subdivisionLevel && a.format == b.format;
}

// VkMicromapBuildInfoEXT::ppUsageCounts - the basic_struct pointer-to-pointer branch. The old
// encoder memcpy'd sizeof(VkMicromapUsageEXT) * count bytes straight out of an 8-byte-per-entry
// pointer table, both over-reading the heap and storing pointer bit patterns where values go.
TEST_CASE("Micromap build usage counts round-trip in table and flat form", "[Vulkan][coders]") {
  const VkMicromapUsageEXT u0 = MakeUsage(11, 2, 0);
  const VkMicromapUsageEXT u1 = MakeUsage(22, 3, 1);
  const VkMicromapUsageEXT u2 = MakeUsage(33, 4, 0);
  const VkMicromapUsageEXT* table[3] = {&u0, &u1, &u2};

  VkMicromapBuildInfoEXT src{};
  src.sType = VK_STRUCTURE_TYPE_MICROMAP_BUILD_INFO_EXT;
  src.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT;
  src.mode = VK_BUILD_MICROMAP_MODE_BUILD_EXT;
  src.usageCountsCount = 3;
  src.ppUsageCounts = table;
  src.data.deviceAddress = 0x1000;
  src.triangleArray.deviceAddress = 0x2000;
  src.triangleArrayStride = sizeof(VkMicromapTriangleEXT);

  VkMicromapBuildInfoEXT* decoded = nullptr;
  std::vector<char> blob = RoundTrip(src, decoded);

  UNSCOPED_INFO("ppUsageCounts: count round-trips");
  CHECK(decoded->usageCountsCount == 3);
  UNSCOPED_INFO("ppUsageCounts: the unused flat array stays null");
  CHECK(decoded->pUsageCounts == nullptr);
  UNSCOPED_INFO("ppUsageCounts: table pointer is non-null");
  REQUIRE(decoded->ppUsageCounts != nullptr);
  UNSCOPED_INFO("ppUsageCounts: table points into the blob, not at the source table");
  CHECK(decoded->ppUsageCounts != table);
  for (uint32_t i = 0; i < 3; ++i) {
    CAPTURE(i);
    const char* slot = reinterpret_cast<const char*>(decoded->ppUsageCounts[i]);
    UNSCOPED_INFO("ppUsageCounts entry points inside the blob");
    REQUIRE((slot >= blob.data() && slot < blob.data() + blob.size()));
  }
  UNSCOPED_INFO("ppUsageCounts[0] round-trips");
  CHECK(SameUsage(*decoded->ppUsageCounts[0], u0));
  UNSCOPED_INFO("ppUsageCounts[1] round-trips");
  CHECK(SameUsage(*decoded->ppUsageCounts[1], u1));
  UNSCOPED_INFO("ppUsageCounts[2] round-trips");
  CHECK(SameUsage(*decoded->ppUsageCounts[2], u2));

  // The flat form must keep working unchanged - VUID-VkMicromapBuildInfoEXT-pUsageCounts-07516
  // makes exactly one of the two non-null, and this is the one the capture path prefers.
  const VkMicromapUsageEXT flat[2] = {MakeUsage(44, 1, 0), MakeUsage(55, 5, 1)};
  VkMicromapBuildInfoEXT flatSrc{};
  flatSrc.sType = VK_STRUCTURE_TYPE_MICROMAP_BUILD_INFO_EXT;
  flatSrc.usageCountsCount = 2;
  flatSrc.pUsageCounts = flat;

  VkMicromapBuildInfoEXT* flatDecoded = nullptr;
  std::vector<char> flatBlob = RoundTrip(flatSrc, flatDecoded);
  UNSCOPED_INFO("pUsageCounts: the unused table stays null");
  CHECK(flatDecoded->ppUsageCounts == nullptr);
  UNSCOPED_INFO("pUsageCounts: array pointer is non-null");
  REQUIRE(flatDecoded->pUsageCounts != nullptr);
  UNSCOPED_INFO("pUsageCounts[0] round-trips");
  CHECK(SameUsage(flatDecoded->pUsageCounts[0], flat[0]));
  UNSCOPED_INFO("pUsageCounts[1] round-trips");
  CHECK(SameUsage(flatDecoded->pUsageCounts[1], flat[1]));
}

// VkAccelerationStructureTrianglesOpacityMicromapEXT::ppUsageCounts - same branch, and the
// struct the opacity micromap geometry extension chains onto a triangles geometry.
TEST_CASE("Opacity micromap usage counts round-trip through ppUsageCounts", "[Vulkan][coders]") {
  const VkMicromapUsageEXT u0 = MakeUsage(7, 2, 0);
  const VkMicromapUsageEXT* table[1] = {&u0};

  VkAccelerationStructureTrianglesOpacityMicromapEXT src{};
  src.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT;
  src.indexType = VK_INDEX_TYPE_UINT32;
  src.indexBuffer.deviceAddress = 0xBEEF0000;
  src.indexStride = 4;
  src.baseTriangle = 2;
  src.usageCountsCount = 1;
  src.ppUsageCounts = table;

  VkAccelerationStructureTrianglesOpacityMicromapEXT* decoded = nullptr;
  std::vector<char> blob = RoundTrip(src, decoded);

  UNSCOPED_INFO("OMM geometry: indexType round-trips");
  CHECK(decoded->indexType == VK_INDEX_TYPE_UINT32);
  UNSCOPED_INFO("OMM geometry: indexBuffer address round-trips");
  CHECK(decoded->indexBuffer.deviceAddress == 0xBEEF0000);
  UNSCOPED_INFO("OMM geometry: indexStride round-trips");
  CHECK(decoded->indexStride == 4);
  UNSCOPED_INFO("OMM geometry: baseTriangle round-trips");
  CHECK(decoded->baseTriangle == 2);
  UNSCOPED_INFO("OMM geometry: ppUsageCounts table points into the blob");
  REQUIRE((decoded->ppUsageCounts != nullptr && decoded->ppUsageCounts != table));
  REQUIRE(decoded->ppUsageCounts[0] != nullptr);
  UNSCOPED_INFO("OMM geometry: ppUsageCounts[0] round-trips");
  CHECK(SameUsage(*decoded->ppUsageCounts[0], u0));
}

// VkAccelerationStructureBuildGeometryInfoKHR::ppGeometries - the complex_struct branch, and
// the one that was already reachable before opacity micromap support: the old encoder wrote its
// offsets through the *application's* geometry table.
TEST_CASE("Acceleration structure geometries round-trip through ppGeometries", "[Vulkan][coders]") {
  VkAccelerationStructureGeometryKHR g0{};
  g0.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
  g0.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
  g0.geometry.triangles.sType =
      VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
  g0.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
  g0.geometry.triangles.vertexData.deviceAddress = 0xAAAA0000;
  g0.geometry.triangles.vertexStride = 12;
  g0.geometry.triangles.maxVertex = 99;
  g0.geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
  g0.geometry.triangles.indexData.deviceAddress = 0xBBBB0000;

  VkAccelerationStructureGeometryKHR g1{};
  g1.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
  g1.geometryType = VK_GEOMETRY_TYPE_AABBS_KHR;
  g1.geometry.aabbs.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR;
  g1.geometry.aabbs.data.deviceAddress = 0xCCCC0000;
  g1.geometry.aabbs.stride = 24;

  const VkAccelerationStructureGeometryKHR* table[2] = {&g0, &g1};

  VkAccelerationStructureBuildGeometryInfoKHR src{};
  src.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
  src.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
  src.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
  src.geometryCount = 2;
  src.ppGeometries = table;
  src.scratchData.deviceAddress = 0xDDDD0000;

  // Snapshot the application's table so the encoder writing through it would be visible.
  const VkAccelerationStructureGeometryKHR* tableBefore[2] = {table[0], table[1]};

  VkAccelerationStructureBuildGeometryInfoKHR* decoded = nullptr;
  std::vector<char> blob = RoundTrip(src, decoded);

  UNSCOPED_INFO("ppGeometries: Encode does not write through the application's geometry table");
  CHECK((tableBefore[0] == table[0] && tableBefore[1] == table[1]));
  UNSCOPED_INFO("ppGeometries: geometryCount round-trips");
  CHECK(decoded->geometryCount == 2);
  UNSCOPED_INFO("ppGeometries: the unused flat array stays null");
  CHECK(decoded->pGeometries == nullptr);
  UNSCOPED_INFO("ppGeometries: table points into the blob");
  REQUIRE((decoded->ppGeometries != nullptr && decoded->ppGeometries != table));
  UNSCOPED_INFO("ppGeometries: scratchData round-trips");
  CHECK(decoded->scratchData.deviceAddress == 0xDDDD0000);
  REQUIRE(decoded->ppGeometries[0] != nullptr);
  REQUIRE(decoded->ppGeometries[1] != nullptr);
  {
    const auto& d0 = *decoded->ppGeometries[0];
    UNSCOPED_INFO("ppGeometries[0] geometryType");
    CHECK(d0.geometryType == VK_GEOMETRY_TYPE_TRIANGLES_KHR);
    UNSCOPED_INFO("ppGeometries[0] vertexData address");
    CHECK(d0.geometry.triangles.vertexData.deviceAddress == 0xAAAA0000);
    UNSCOPED_INFO("ppGeometries[0] indexData address");
    CHECK(d0.geometry.triangles.indexData.deviceAddress == 0xBBBB0000);
    UNSCOPED_INFO("ppGeometries[0] maxVertex");
    CHECK(d0.geometry.triangles.maxVertex == 99);
    const auto& d1 = *decoded->ppGeometries[1];
    UNSCOPED_INFO("ppGeometries[1] geometryType");
    CHECK(d1.geometryType == VK_GEOMETRY_TYPE_AABBS_KHR);
    UNSCOPED_INFO("ppGeometries[1] aabbs address");
    CHECK(d1.geometry.aabbs.data.deviceAddress == 0xCCCC0000);
    UNSCOPED_INFO("ppGeometries[1] aabbs stride");
    CHECK(d1.geometry.aabbs.stride == 24);
  }

  // A null entry in the table must survive as null, not as an offset into unrelated bytes.
  const VkAccelerationStructureGeometryKHR* sparse[2] = {&g0, nullptr};
  VkAccelerationStructureBuildGeometryInfoKHR sparseSrc = src;
  sparseSrc.ppGeometries = sparse;

  VkAccelerationStructureBuildGeometryInfoKHR* sparseDecoded = nullptr;
  std::vector<char> sparseBlob = RoundTrip(sparseSrc, sparseDecoded);
  UNSCOPED_INFO("ppGeometries: populated entry survives alongside a null one");
  CHECK((sparseDecoded->ppGeometries && sparseDecoded->ppGeometries[0] != nullptr));
  UNSCOPED_INFO("ppGeometries: null entry stays null");
  CHECK((sparseDecoded->ppGeometries && sparseDecoded->ppGeometries[1] == nullptr));
}

// An opacity micromap geometry chained onto a triangles geometry, itself reached through
// ppGeometries: both pointer-to-pointer branches nested, which is the shape a real
// VK_EXT_opacity_micromap build has.
TEST_CASE("Opacity micromaps survive a nested geometry pNext chain", "[Vulkan][coders]") {
  const VkMicromapUsageEXT u0 = MakeUsage(64, 3, 0);
  const VkMicromapUsageEXT* usageTable[1] = {&u0};

  VkAccelerationStructureTrianglesOpacityMicromapEXT omm{};
  omm.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT;
  omm.indexType = VK_INDEX_TYPE_UINT16;
  omm.indexBuffer.deviceAddress = 0x5150;
  omm.indexStride = 2;
  omm.usageCountsCount = 1;
  omm.ppUsageCounts = usageTable;

  VkAccelerationStructureGeometryKHR g0{};
  g0.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
  g0.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
  g0.geometry.triangles.sType =
      VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
  g0.geometry.triangles.pNext = &omm;
  g0.geometry.triangles.vertexData.deviceAddress = 0x7000;
  g0.geometry.triangles.vertexStride = 12;
  g0.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;

  const VkAccelerationStructureGeometryKHR* table[1] = {&g0};

  VkAccelerationStructureBuildGeometryInfoKHR src{};
  src.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
  src.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
  src.geometryCount = 1;
  src.ppGeometries = table;

  VkAccelerationStructureBuildGeometryInfoKHR* decoded = nullptr;
  std::vector<char> blob = RoundTrip(src, decoded);

  const VkAccelerationStructureTrianglesOpacityMicromapEXT* decodedOmm = nullptr;
  if (decoded->ppGeometries && decoded->ppGeometries[0]) {
    for (const auto* node = reinterpret_cast<const VkBaseInStructure*>(
             decoded->ppGeometries[0]->geometry.triangles.pNext);
         node; node = node->pNext) {
      if (node->sType == VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT) {
        decodedOmm =
            reinterpret_cast<const VkAccelerationStructureTrianglesOpacityMicromapEXT*>(node);
        break;
      }
    }
  }
  UNSCOPED_INFO("nested: the OMM node survives inside ppGeometries[0]'s pNext");
  REQUIRE(decodedOmm != nullptr);
  UNSCOPED_INFO("nested: OMM indexBuffer address");
  CHECK(decodedOmm->indexBuffer.deviceAddress == 0x5150);
  UNSCOPED_INFO("nested: OMM indexStride");
  CHECK(decodedOmm->indexStride == 2);
  UNSCOPED_INFO("nested: OMM usageCountsCount");
  CHECK(decodedOmm->usageCountsCount == 1);
  UNSCOPED_INFO("nested: OMM ppUsageCounts table points into the blob");
  REQUIRE((decodedOmm->ppUsageCounts != nullptr && decodedOmm->ppUsageCounts != usageTable));
  REQUIRE(decodedOmm->ppUsageCounts[0] != nullptr);
  UNSCOPED_INFO("nested: OMM ppUsageCounts[0]");
  CHECK(SameUsage(*decodedOmm->ppUsageCounts[0], u0));
}

// The recorder copies a pNext chain by the sizes of its structures, so a wrong size truncates a
// copied structure or reads past the application's.
TEST_CASE("pNext structure sizes match the structures copied by the recorder", "[Vulkan][coders]") {
  using gits::vulkan::GetPNextStructureSize;
  UNSCOPED_INFO("pNext size: VkBufferUsageFlags2CreateInfo");
  CHECK(GetPNextStructureSize(VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO) ==
        sizeof(VkBufferUsageFlags2CreateInfo));
  UNSCOPED_INFO("pNext size: VkExternalMemoryBufferCreateInfo");
  CHECK(GetPNextStructureSize(VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO) ==
        sizeof(VkExternalMemoryBufferCreateInfo));
  UNSCOPED_INFO("pNext size: VkBufferOpaqueCaptureAddressCreateInfo");
  CHECK(GetPNextStructureSize(VK_STRUCTURE_TYPE_BUFFER_OPAQUE_CAPTURE_ADDRESS_CREATE_INFO) ==
        sizeof(VkBufferOpaqueCaptureAddressCreateInfo));
  UNSCOPED_INFO("pNext size: unknown structure");
  CHECK(GetPNextStructureSize(VK_STRUCTURE_TYPE_MAX_ENUM) == 0);
}

// The player gives the import that follows the command of the same thread the export it names.
TEST_CASE("Imported handle commands preserve their keys and thread", "[Vulkan][coders]") {
  gits::vulkan::ImportedHandleMetaCommand src(7);
  src.m_Key = 41;
  src.m_ExportKey.Value = 40;
  std::vector<char> blob(gits::vulkan::GetSize(src), '\0');
  gits::vulkan::Encode(src, blob.data());
  gits::vulkan::ImportedHandleMetaCommand decoded;
  gits::vulkan::Decode(blob.data(), decoded);
  UNSCOPED_INFO("imported handle: command id");
  CHECK(decoded.GetId() == gits::vulkan::CommandId::ID_META_IMPORTED_HANDLE);
  UNSCOPED_INFO("imported handle: key, thread and export key");
  CHECK((decoded.m_Key == 41 && decoded.m_ThreadId == 7 && decoded.m_ExportKey.Value == 40));
}

} // namespace

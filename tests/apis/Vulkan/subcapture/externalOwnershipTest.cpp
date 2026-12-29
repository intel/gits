// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Host-only tests for the queue family ownership of resources released to an external queue
// family: which ones the content restore reads back, and the barriers it reads and restores them
// with. A wrong family or layout in these barriers is undefined behavior that drivers often
// tolerate, so it would surface only as corrupted contents on some of them.

#include "externalOwnership.h"
#include "objectState.h"

#include <catch2/catch_test_macros.hpp>

namespace {

using namespace gits::vulkan;

constexpr uint32_t kGraphicsFamily = 0;
constexpr uint32_t kTransferFamily = 2;
constexpr VkImageLayout kReleasedLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

// An EXCLUSIVE image whose whole range the application released to VK_QUEUE_FAMILY_EXTERNAL, as
// the image layout service leaves it once the release is submitted.
ImageState ExclusiveReleasedImage() {
  ImageState image;
  image.SharingMode = VK_SHARING_MODE_EXCLUSIVE;
  image.ExclusiveOwnerFamily = UINT32_MAX;
  image.ExclusiveOwnershipPending = true;
  image.ExternalOwnerFamily = VK_QUEUE_FAMILY_EXTERNAL;
  image.CurrentLayout = kReleasedLayout;
  return image;
}

ImageState ConcurrentReleasedImage() {
  ImageState image;
  image.SharingMode = VK_SHARING_MODE_CONCURRENT;
  image.ConcurrentFamilies = {kGraphicsFamily, kTransferFamily};
  image.ExternalOwnerFamily = VK_QUEUE_FAMILY_EXTERNAL;
  image.CurrentLayout = kReleasedLayout;
  return image;
}

TEST_CASE("Exclusive images released to an external family are read back",
          "[Vulkan][subcapture][externalOwnership]") {
  ImageState image = ExclusiveReleasedImage();
  UNSCOPED_INFO("exclusive: a whole release to EXTERNAL is read back");
  CHECK(IsReleasedToExternal(image));

  image.ExternalOwnerFamily = VK_QUEUE_FAMILY_FOREIGN_EXT;
  UNSCOPED_INFO("exclusive: a whole release to FOREIGN_EXT is read back");
  CHECK(IsReleasedToExternal(image));
}

TEST_CASE("Other exclusive image transfers do not trigger external readback",
          "[Vulkan][subcapture][externalOwnership]") {
  ImageState vulkanTransfer = ExclusiveReleasedImage();
  vulkanTransfer.ExternalOwnerFamily = VK_QUEUE_FAMILY_IGNORED;
  UNSCOPED_INFO(
      "exclusive: a pending transfer between Vulkan families is not one to an external family");
  CHECK(!IsReleasedToExternal(vulkanTransfer));

  ImageState mixed = ExclusiveReleasedImage();
  mixed.ExclusiveOwnershipMixed = true;
  UNSCOPED_INFO("exclusive: a split image is not wholly released");
  CHECK(!IsReleasedToExternal(mixed));

  ImageState partialVulkan = ExclusiveReleasedImage();
  partialVulkan.PartialOwnerStates = {PartialOwnerState::Released, PartialOwnerState::Untouched};
  UNSCOPED_INFO("exclusive: an image in a partial transfer is not wholly released");
  CHECK(!IsReleasedToExternal(partialVulkan));

  ImageState partialExternal = ExclusiveReleasedImage();
  partialExternal.ExternalOwnershipPartial = true;
  UNSCOPED_INFO("exclusive: an image partly released to an external family is not wholly released");
  CHECK(!IsReleasedToExternal(partialExternal));

  ImageState acquired = ExclusiveReleasedImage();
  acquired.ExclusiveOwnershipPending = false;
  acquired.ExclusiveOwnerFamily = kGraphicsFamily;
  UNSCOPED_INFO(
      "exclusive: an image acquired back by Vulkan without the external owner being cleared "
      "is owned by Vulkan, not released");
  CHECK(!IsReleasedToExternal(acquired));
}

TEST_CASE("Concurrent image readback requires a complete external release",
          "[Vulkan][subcapture][externalOwnership]") {
  ImageState image = ConcurrentReleasedImage();
  UNSCOPED_INFO("concurrent: a whole release to EXTERNAL is read back");
  CHECK(IsReleasedToExternal(image));

  image.ExternalOwnershipPartial = true;
  UNSCOPED_INFO("concurrent: a partial release is not");
  CHECK(!IsReleasedToExternal(image));

  ImageState owned = ConcurrentReleasedImage();
  owned.ExternalOwnerFamily = VK_QUEUE_FAMILY_IGNORED;
  UNSCOPED_INFO("concurrent: an image Vulkan owns needs no transfer");
  CHECK(!IsReleasedToExternal(owned));
  UNSCOPED_INFO("concurrent: no transfer for an image Vulkan owns");
  CHECK(!GetExternalOwnership(owned, kGraphicsFamily).IsTransfer());
}

TEST_CASE("Buffer readback honors sharing mode and partial releases",
          "[Vulkan][subcapture][externalOwnership]") {
  BufferState buffer;
  buffer.ExternalOwnerFamily = VK_QUEUE_FAMILY_EXTERNAL;
  UNSCOPED_INFO("buffer: a whole release is read back");
  CHECK(IsReleasedToExternal(buffer));
  const ExternalOwnership exclusive = GetExternalOwnership(buffer, kTransferFamily);
  UNSCOPED_INFO("buffer: an EXCLUSIVE buffer transfers onto the readback family");
  CHECK((exclusive.ExternalFamily == VK_QUEUE_FAMILY_EXTERNAL &&
         exclusive.QueueFamily == kTransferFamily));

  buffer.SharingMode = VK_SHARING_MODE_CONCURRENT;
  UNSCOPED_INFO("buffer: a CONCURRENT buffer names only the external family");
  CHECK(GetExternalOwnership(buffer, kTransferFamily).QueueFamily == VK_QUEUE_FAMILY_IGNORED);

  buffer.ExternalOwnershipPartial = true;
  UNSCOPED_INFO("buffer: a partial release is not read back");
  CHECK(!IsReleasedToExternal(buffer));
  UNSCOPED_INFO("buffer: no transfer for a partly released buffer");
  CHECK(!GetExternalOwnership(buffer, kTransferFamily).IsTransfer());
}

// The barriers of an image Vulkan owns must stay exactly as they were before external ownership
// was handled.
TEST_CASE("Readback without a transfer preserves queue families",
          "[Vulkan][subcapture][externalOwnership]") {
  VkImageMemoryBarrier pre{};
  VkImageMemoryBarrier post{};
  GetImageReadbackBarriers(kReleasedLayout, ExternalOwnership{}, pre, post);
  UNSCOPED_INFO("no transfer: pre sType");
  CHECK(pre.sType == VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
  UNSCOPED_INFO("no transfer: pre access");
  CHECK((pre.srcAccessMask == VK_ACCESS_MEMORY_WRITE_BIT &&
         pre.dstAccessMask == VK_ACCESS_TRANSFER_READ_BIT));
  UNSCOPED_INFO("no transfer: pre layouts");
  CHECK(
      (pre.oldLayout == kReleasedLayout && pre.newLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
  UNSCOPED_INFO("no transfer: pre families");
  CHECK((pre.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED &&
         pre.dstQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED));
  UNSCOPED_INFO("no transfer: post access");
  CHECK((post.srcAccessMask == VK_ACCESS_TRANSFER_READ_BIT &&
         post.dstAccessMask == (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT)));
  UNSCOPED_INFO("no transfer: post layouts");
  CHECK((post.oldLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
         post.newLayout == kReleasedLayout));
  UNSCOPED_INFO("no transfer: post families");
  CHECK((post.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED &&
         post.dstQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED));

  VkBufferMemoryBarrier bufferPre{};
  VkBufferMemoryBarrier bufferPost{};
  GetBufferReadbackBarriers(ExternalOwnership{}, bufferPre, bufferPost);
  UNSCOPED_INFO("no transfer: buffer barrier unchanged");
  CHECK((bufferPre.srcAccessMask == VK_ACCESS_MEMORY_WRITE_BIT &&
         bufferPre.dstAccessMask == VK_ACCESS_TRANSFER_READ_BIT &&
         bufferPre.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED &&
         bufferPre.dstQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED && bufferPre.offset == 0 &&
         bufferPre.size == VK_WHOLE_SIZE));
}

TEST_CASE("Exclusive readback acquires and releases external ownership",
          "[Vulkan][subcapture][externalOwnership]") {
  const ImageState image = ExclusiveReleasedImage();
  const ExternalOwnership ownership = GetExternalOwnership(image, kTransferFamily);
  UNSCOPED_INFO("exclusive readback: transfers");
  CHECK(ownership.IsTransfer());

  VkImageMemoryBarrier pre{};
  VkImageMemoryBarrier post{};
  GetImageReadbackBarriers(image.CurrentLayout, ownership, pre, post);
  UNSCOPED_INFO("exclusive readback: acquires from EXTERNAL onto the readback family");
  CHECK((pre.srcQueueFamilyIndex == VK_QUEUE_FAMILY_EXTERNAL &&
         pre.dstQueueFamilyIndex == kTransferFamily));
  UNSCOPED_INFO("exclusive readback: acquires from the layout of the release");
  CHECK(
      (pre.oldLayout == kReleasedLayout && pre.newLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
  UNSCOPED_INFO("exclusive readback: acquire access");
  CHECK((pre.srcAccessMask == 0 && pre.dstAccessMask == VK_ACCESS_TRANSFER_READ_BIT));
  UNSCOPED_INFO("exclusive readback: releases back to EXTERNAL");
  CHECK((post.srcQueueFamilyIndex == kTransferFamily &&
         post.dstQueueFamilyIndex == VK_QUEUE_FAMILY_EXTERNAL));
  UNSCOPED_INFO("exclusive readback: releases in the layout of the release");
  CHECK((post.oldLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
         post.newLayout == kReleasedLayout));
  UNSCOPED_INFO("exclusive readback: release access");
  CHECK((post.srcAccessMask == VK_ACCESS_TRANSFER_READ_BIT && post.dstAccessMask == 0));
}

TEST_CASE("Concurrent readback names only the external family",
          "[Vulkan][subcapture][externalOwnership]") {
  const ImageState image = ConcurrentReleasedImage();
  VkImageMemoryBarrier pre{};
  VkImageMemoryBarrier post{};
  GetImageReadbackBarriers(image.CurrentLayout, GetExternalOwnership(image, kGraphicsFamily), pre,
                           post);
  // VUID-VkImageMemoryBarrier-image-04071
  UNSCOPED_INFO("concurrent readback: acquire names only the external family");
  CHECK((pre.srcQueueFamilyIndex == VK_QUEUE_FAMILY_EXTERNAL &&
         pre.dstQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED));
  UNSCOPED_INFO("concurrent readback: release names only the external family");
  CHECK((post.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED &&
         post.dstQueueFamilyIndex == VK_QUEUE_FAMILY_EXTERNAL));

  BufferState buffer;
  buffer.SharingMode = VK_SHARING_MODE_CONCURRENT;
  buffer.ExternalOwnerFamily = VK_QUEUE_FAMILY_EXTERNAL;
  VkBufferMemoryBarrier bufferPre{};
  VkBufferMemoryBarrier bufferPost{};
  GetBufferReadbackBarriers(GetExternalOwnership(buffer, kGraphicsFamily), bufferPre, bufferPost);
  UNSCOPED_INFO("concurrent buffer readback: acquire");
  CHECK((bufferPre.srcQueueFamilyIndex == VK_QUEUE_FAMILY_EXTERNAL &&
         bufferPre.dstQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED && bufferPre.srcAccessMask == 0));
  UNSCOPED_INFO("concurrent buffer readback: release");
  CHECK((bufferPost.srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED &&
         bufferPost.dstQueueFamilyIndex == VK_QUEUE_FAMILY_EXTERNAL &&
         bufferPost.srcAccessMask == VK_ACCESS_TRANSFER_READ_BIT && bufferPost.dstAccessMask == 0));
}

TEST_CASE("Restore releases images and buffers to the external family",
          "[Vulkan][subcapture][externalOwnership]") {
  const ImageState image = ExclusiveReleasedImage();
  const ExternalOwnership ownership = GetExternalOwnership(image, kGraphicsFamily);

  // Uploaded: the copy left the image in its layout on the family that restored it.
  const VkImageMemoryBarrier uploaded =
      GetExternalReleaseBarrier(image.CurrentLayout, image.CurrentLayout, ownership);
  UNSCOPED_INFO("restore: an uploaded image is released in its layout without a transition");
  CHECK((uploaded.oldLayout == kReleasedLayout && uploaded.newLayout == kReleasedLayout));
  UNSCOPED_INFO("restore: released from the restoring family to EXTERNAL");
  CHECK((uploaded.srcQueueFamilyIndex == kGraphicsFamily &&
         uploaded.dstQueueFamilyIndex == VK_QUEUE_FAMILY_EXTERNAL));

  // Not uploaded: the layout restore transitions it from UNDEFINED as part of the release.
  const VkImageMemoryBarrier notUploaded =
      GetExternalReleaseBarrier(VK_IMAGE_LAYOUT_UNDEFINED, image.CurrentLayout, ownership);
  UNSCOPED_INFO("restore: an image without contents is released into its layout");
  CHECK((notUploaded.oldLayout == VK_IMAGE_LAYOUT_UNDEFINED &&
         notUploaded.newLayout == kReleasedLayout));

  const VkBufferMemoryBarrier buffer = GetExternalReleaseBarrier(ownership);
  UNSCOPED_INFO("restore: a buffer is released whole to EXTERNAL");
  CHECK((buffer.srcQueueFamilyIndex == kGraphicsFamily &&
         buffer.dstQueueFamilyIndex == VK_QUEUE_FAMILY_EXTERNAL && buffer.offset == 0 &&
         buffer.size == VK_WHOLE_SIZE));
}

TEST_CASE("GL semaphore layouts map to Vulkan image layouts",
          "[Vulkan][subcapture][externalOwnership]") {
  struct Mapping {
    uint32_t GlLayout;
    VkImageLayout Layout;
  };
  const Mapping mappings[] = {
      {0, VK_IMAGE_LAYOUT_UNDEFINED},
      {0x958D, VK_IMAGE_LAYOUT_GENERAL},
      {0x958E, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
      {0x958F, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL},
      {0x9590, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
      {0x9591, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
      {0x9592, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL},
      {0x9593, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL},
      {0x9530, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL},
      {0x9531, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL},
  };
  for (const Mapping& mapping : mappings) {
    CAPTURE(mapping.GlLayout);
    const auto layout = ImageLayoutFromGlLayout(mapping.GlLayout);
    UNSCOPED_INFO("GL layout: maps to the VkImageLayout GL_EXT_semaphore names");
    CHECK((layout.has_value() && *layout == mapping.Layout));
  }
  UNSCOPED_INFO("GL layout: an unknown one has no layout");
  CHECK(!ImageLayoutFromGlLayout(0x1234).has_value());
}

} // namespace

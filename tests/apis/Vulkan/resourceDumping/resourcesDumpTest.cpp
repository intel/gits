// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Host-only tests of the Vulkan resources dump: the keys of the configuration, the layouts the
// copies transition the subresources from, the copied regions, the queue family ownership, the
// signals moved out of submissions and the conversion of texels to images.

#include "dumpKeys.h"
#include "dumpTarget.h"
#include "imageLayouts.h"
#include "imageDumpWriter.h"
#include "queueFamilyOwnership.h"
#include "submitSignalsDeferral.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <type_traits>

namespace {

using namespace gits::vulkan;

TEST_CASE("Dump keys parse and format object and state restore prefixes",
          "[Vulkan][resourceDumping]") {
  UNSCOPED_INFO("keys: an empty list has no keys");
  CHECK(ParseDumpKeys("").empty());
  UNSCOPED_INFO("keys: blank entries are skipped");
  CHECK(ParseDumpKeys(" , ").empty());

  const auto keys = ParseDumpKeys("12, O34,S5,OS6");
  UNSCOPED_INFO("keys: four keys are parsed");
  CHECK(keys.size() == 4);
  UNSCOPED_INFO("keys: a decimal key");
  CHECK(keys.count(12) == 1);
  UNSCOPED_INFO("keys: an object key with the O prefix");
  CHECK(keys.count(34) == 1);
  UNSCOPED_INFO("keys: a state restore key");
  CHECK(keys.count(5 | STATE_RESTORE_KEY_MASK) == 1);
  UNSCOPED_INFO("keys: a state restore object key");
  CHECK(keys.count(6 | STATE_RESTORE_KEY_MASK) == 1);

  UNSCOPED_INFO("keys: trailing characters are rejected");
  CHECK_THROWS_AS(ParseDumpKeys("12a"), std::invalid_argument);
  UNSCOPED_INFO("keys: a prefix without digits is rejected");
  CHECK_THROWS_AS(ParseDumpKeys("S"), std::invalid_argument);
  UNSCOPED_INFO("keys: a negative key is rejected");
  CHECK_THROWS_AS(ParseDumpKeys("-3"), std::invalid_argument);
  UNSCOPED_INFO("keys: a key out of range is rejected");
  CHECK_THROWS_AS(ParseDumpKeys("99999999999999999999999"), std::invalid_argument);
  UNSCOPED_INFO("keys: a key with the state restore bit is rejected");
  CHECK_THROWS_AS(ParseDumpKeys("9223372036854775808"), std::invalid_argument);

  UNSCOPED_INFO("keys: a key prints as decimal");
  CHECK(DumpKeyToString(42) == "42");
  UNSCOPED_INFO("keys: a state restore key prints with the S prefix");
  CHECK(DumpKeyToString(7 | STATE_RESTORE_KEY_MASK) == "S7");
}

TEST_CASE("Image layouts track aspects and rendered layers independently",
          "[Vulkan][resourceDumping]") {
  ImageLayouts color(VK_FORMAT_R8G8B8A8_UNORM, false, 3, 2, VK_IMAGE_LAYOUT_UNDEFINED);
  UNSCOPED_INFO("layouts: a color format has one aspect slot");
  CHECK(color.AspectSlots() == 1);
  color.Set({VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_REMAINING_MIP_LEVELS, 1, 1}, VK_IMAGE_LAYOUT_GENERAL);
  UNSCOPED_INFO("layouts: mip 0 is outside the range");
  CHECK(color.Get(0, 0, 1) == VK_IMAGE_LAYOUT_UNDEFINED);
  UNSCOPED_INFO("layouts: mip 1 of layer 1 is set");
  CHECK(color.Get(0, 1, 1) == VK_IMAGE_LAYOUT_GENERAL);
  UNSCOPED_INFO("layouts: remaining mips are set");
  CHECK(color.Get(0, 2, 1) == VK_IMAGE_LAYOUT_GENERAL);
  UNSCOPED_INFO("layouts: layer 0 is outside the range");
  CHECK(color.Get(0, 2, 0) == VK_IMAGE_LAYOUT_UNDEFINED);

  color.Set({VK_IMAGE_ASPECT_COLOR_BIT, 0, 10, 0, VK_REMAINING_ARRAY_LAYERS},
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  UNSCOPED_INFO("layouts: a level count past the image is clamped");
  CHECK(color.Get(0, 2, 0) == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

  ImageLayouts depthStencil(VK_FORMAT_D24_UNORM_S8_UINT, false, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED);
  UNSCOPED_INFO("layouts: depth and stencil have separate slots");
  CHECK(depthStencil.AspectSlots() == 2);
  depthStencil.Set({VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1},
                   VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
  UNSCOPED_INFO("layouts: a depth barrier sets the depth slot");
  CHECK(depthStencil.Get(0, 0, 0) == VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
  UNSCOPED_INFO("layouts: a depth barrier leaves the stencil slot");
  CHECK(depthStencil.Get(1, 0, 0) == VK_IMAGE_LAYOUT_UNDEFINED);
  UNSCOPED_INFO("layouts: stencil copies use the stencil slot");
  CHECK(depthStencil.SlotOf(VK_IMAGE_ASPECT_STENCIL_BIT) == 1);

  ImageLayouts depth(VK_FORMAT_D32_SFLOAT, false, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED);
  UNSCOPED_INFO("layouts: a depth only format has one slot");
  CHECK(depth.AspectSlots() == 1);
  UNSCOPED_INFO("layouts: barriers name the depth aspect of a depth only format");
  CHECK(depth.SlotAspect(0) == VK_IMAGE_ASPECT_DEPTH_BIT);

  ImageLayouts planar(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, false, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED);
  UNSCOPED_INFO("layouts: the planes of a non-disjoint image share a slot");
  CHECK(planar.AspectSlots() == 1);
  UNSCOPED_INFO("layouts: barriers name the color aspect of a non-disjoint multi-planar image");
  CHECK(planar.SlotAspect(0) == VK_IMAGE_ASPECT_COLOR_BIT);

  ImageLayouts disjoint(VK_FORMAT_G8_B8_R8_3PLANE_420_UNORM, true, 2, 1, VK_IMAGE_LAYOUT_UNDEFINED);
  UNSCOPED_INFO("layouts: each plane of a disjoint image has a slot");
  CHECK(disjoint.AspectSlots() == 3);
  UNSCOPED_INFO("layouts: barriers name the plane of a disjoint image slot");
  CHECK(disjoint.SlotAspect(1) == VK_IMAGE_ASPECT_PLANE_1_BIT);
  UNSCOPED_INFO("layouts: plane copies use the slot of their plane");
  CHECK(disjoint.SlotOf(VK_IMAGE_ASPECT_PLANE_2_BIT) == 2);
  disjoint.Set({VK_IMAGE_ASPECT_PLANE_1_BIT, 0, 1, 0, 1}, VK_IMAGE_LAYOUT_GENERAL);
  UNSCOPED_INFO("layouts: a plane barrier sets its slot");
  CHECK(disjoint.Get(1, 0, 0) == VK_IMAGE_LAYOUT_GENERAL);
  UNSCOPED_INFO("layouts: a plane barrier leaves the other planes");
  CHECK((disjoint.Get(0, 0, 0) == VK_IMAGE_LAYOUT_UNDEFINED &&
         disjoint.Get(2, 0, 0) == VK_IMAGE_LAYOUT_UNDEFINED));
  disjoint.Set({VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, 0, 1}, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  UNSCOPED_INFO("layouts: a color barrier on a disjoint image sets every plane");
  CHECK((disjoint.Get(0, 1, 0) == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
         disjoint.Get(1, 1, 0) == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
         disjoint.Get(2, 1, 0) == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL));

  const VkImageSubresourceRange twoLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 2, 2};
  auto rendered = RenderedLayers(twoLayers, 4, 1, 0);
  UNSCOPED_INFO("rendered layers: the framebuffer layers start at the base layer of the view");
  CHECK((rendered.size() == 1 && rendered[0].baseArrayLayer == 2 && rendered[0].layerCount == 1));
  rendered = RenderedLayers(twoLayers, 4, 5, 0);
  UNSCOPED_INFO("rendered layers: no more layers than the view has");
  CHECK((rendered.size() == 1 && rendered[0].layerCount == 2));
  rendered = RenderedLayers(twoLayers, 4, 1, 0b10);
  UNSCOPED_INFO("rendered layers: a view mask selects the layers of its views");
  CHECK((rendered.size() == 1 && rendered[0].baseArrayLayer == 3 && rendered[0].layerCount == 1));
  rendered = RenderedLayers({VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS}, 6, 1,
                            0b11011);
  UNSCOPED_INFO("rendered layers: the views of a mask are grouped into contiguous ranges");
  CHECK((rendered.size() == 2 && rendered[0].baseArrayLayer == 0 && rendered[0].layerCount == 2 &&
         rendered[1].baseArrayLayer == 3 && rendered[1].layerCount == 2));
  UNSCOPED_INFO("rendered layers: views beyond the view layers are ignored");
  CHECK(RenderedLayers(twoLayers, 4, 1, 0b100).empty());
}

// Non-dispatchable handles are 64-bit integers instead of pointers on 32-bit platforms.
template <typename T>
T FakeHandle(uint64_t value) {
  if constexpr (std::is_pointer_v<T>) {
    return reinterpret_cast<T>(static_cast<uintptr_t>(value));
  } else {
    return static_cast<T>(value);
  }
}

DumpTarget ImageDumpTarget(VkFormat format, VkExtent3D extent, ImageLayouts layouts) {
  DumpTarget target;
  target.Image = FakeHandle<VkImage>(1);
  target.Format = format;
  target.Extent = extent;
  target.Layouts = std::move(layouts);
  return target;
}

TEST_CASE("Transfer barriers cover the selected image subresources", "[Vulkan][resourceDumping]") {
  // The render pass stores only the depth of a depth/stencil attachment.
  DumpTarget target =
      ImageDumpTarget(VK_FORMAT_D24_UNORM_S8_UINT, {4, 4, 1},
                      ImageLayouts(VK_FORMAT_D24_UNORM_S8_UINT, false, 1, 1,
                                   VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL));
  target.Selection.push_back({VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1});

  target.Layouts.Set({VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1}, VK_IMAGE_LAYOUT_UNDEFINED);
  std::vector<VkImageMemoryBarrier> barriers = TransferSrcBarriers(target, false);
  UNSCOPED_INFO("barriers: without separate layouts both aspects are transitioned");
  CHECK((barriers.size() == 1 &&
         barriers[0].subresourceRange.aspectMask ==
             (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT) &&
         barriers[0].oldLayout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL));

  barriers = TransferSrcBarriers(target, true);
  UNSCOPED_INFO("barriers: with separate layouts only the copied aspect is transitioned");
  CHECK((barriers.size() == 1 &&
         barriers[0].subresourceRange.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT &&
         barriers[0].oldLayout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL));

  target.Layouts.Set({VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1},
                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
  barriers = TransferSrcBarriers(target, true);
  UNSCOPED_INFO("barriers: an aspect that is not copied is not transitioned, whatever its layout");
  CHECK((barriers.size() == 1 &&
         barriers[0].subresourceRange.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT));
  target.Layouts.Set({VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1}, VK_IMAGE_LAYOUT_UNDEFINED);

  std::vector<VkBufferImageCopy> regions;
  CopyRegions(target, regions);
  UNSCOPED_INFO("regions: only the selected aspect is copied");
  CHECK(
      (regions.size() == 1 && regions[0].imageSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT));

  // The stencil has no transfer source usage.
  target.Selection.clear();
  target.Layouts.Set({VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1},
                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
  target.ExcludedAspects = VK_IMAGE_ASPECT_STENCIL_BIT;
  barriers = TransferSrcBarriers(target, true);
  regions.clear();
  CopyRegions(target, regions);
  UNSCOPED_INFO("barriers: an excluded aspect is neither transitioned nor copied");
  CHECK((barriers.size() == 1 &&
         barriers[0].subresourceRange.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT &&
         regions.size() == 1 &&
         regions[0].imageSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT));

  DumpTarget color = ImageDumpTarget(VK_FORMAT_R8G8B8A8_UNORM, {4, 4, 1},
                                     ImageLayouts(VK_FORMAT_R8G8B8A8_UNORM, false, 1, 3,
                                                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
  barriers = TransferSrcBarriers(color, false);
  UNSCOPED_INFO("barriers: consecutive layers share a barrier");
  CHECK((barriers.size() == 1 && barriers[0].subresourceRange.layerCount == 3));
  color.Layouts.Set({VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1, 1}, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  ImageLayouts actual = color.Layouts;
  UNSCOPED_INFO("mismatch: the layouts the copies expect");
  CHECK(!FindLayoutMismatch(color, actual));
  actual.Set({VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 2, 1}, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  const std::optional<LayoutMismatch> mismatch = FindLayoutMismatch(color, actual);
  UNSCOPED_INFO("mismatch: a copied layer in another layout");
  CHECK((mismatch && mismatch->Expected == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
         mismatch->Actual == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL));
  actual.Set({VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 2, 1}, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  color.Selection.push_back({VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
  actual.Set({VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1, 2}, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  UNSCOPED_INFO("mismatch: layers that are not copied are ignored");
  CHECK(!FindLayoutMismatch(color, actual));

  // 2D views of different slices of a 3D image both select its only layer.
  DumpTarget slices = ImageDumpTarget(VK_FORMAT_R8G8B8A8_UNORM, {4, 4, 4},
                                      ImageLayouts(VK_FORMAT_R8G8B8A8_UNORM, false, 1, 1,
                                                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL));
  slices.SliceCount = 1;
  DumpTarget otherSlices = slices;
  otherSlices.BaseSlice = 2;
  barriers = TransferSrcBarriers(std::vector<const DumpTarget*>{&slices, &otherSlices}, false);
  UNSCOPED_INFO("barriers: a layer that several targets copy is transitioned once");
  CHECK((barriers.size() == 1 && barriers[0].subresourceRange.layerCount == 1));
  DumpTarget firstLayers = ImageDumpTarget(VK_FORMAT_R8G8B8A8_UNORM, {4, 4, 1},
                                           ImageLayouts(VK_FORMAT_R8G8B8A8_UNORM, false, 1, 3,
                                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
  DumpTarget lastLayers = firstLayers;
  firstLayers.Selection = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2}};
  lastLayers.Selection = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1, 2}};
  barriers = TransferSrcBarriers(std::vector<const DumpTarget*>{&firstLayers, &lastLayers}, false);
  UNSCOPED_INFO("barriers: overlapping selections transition each layer once");
  CHECK((barriers.size() == 1 && barriers[0].subresourceRange.baseArrayLayer == 0 &&
         barriers[0].subresourceRange.layerCount == 3));

  DumpTarget inPlace = ImageDumpTarget(
      VK_FORMAT_B8G8R8A8_UNORM, {4, 4, 1},
      ImageLayouts(VK_FORMAT_B8G8R8A8_UNORM, false, 1, 3, VK_IMAGE_LAYOUT_SHARED_PRESENT_KHR));
  inPlace.Layouts.Set({VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1, 1}, VK_IMAGE_LAYOUT_GENERAL);
  inPlace.Layouts.Set({VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 2, 1},
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  barriers = TransferSrcBarriers(inPlace, false);
  regions.clear();
  CopyRegions(inPlace, regions);
  constexpr VkImageLayout copiedIn[] = {VK_IMAGE_LAYOUT_SHARED_PRESENT_KHR, VK_IMAGE_LAYOUT_GENERAL,
                                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
  bool copiedInTheirLayouts = regions.size() == 3;
  for (const VkBufferImageCopy& region : regions) {
    copiedInTheirLayouts =
        copiedInTheirLayouts && CopySourceLayout(inPlace, region.imageSubresource) ==
                                    copiedIn[region.imageSubresource.baseArrayLayer];
  }
  UNSCOPED_INFO(
      "barriers: general and shared presentable layers are copied in their layouts without a "
      "transition");
  CHECK((barriers.size() == 1 && barriers[0].subresourceRange.baseArrayLayer == 2 &&
         barriers[0].subresourceRange.layerCount == 1 &&
         barriers[0].oldLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
         copiedInTheirLayouts));
}

TEST_CASE("Copy regions account for slices and skip undefined layers",
          "[Vulkan][resourceDumping]") {
  // A 2D view of slices 2 to 4 of mip 1 of a 3D image.
  DumpTarget target =
      ImageDumpTarget(VK_FORMAT_R8G8B8A8_UNORM, {8, 8, 16},
                      ImageLayouts(VK_FORMAT_R8G8B8A8_UNORM, false, 2, 1, VK_IMAGE_LAYOUT_GENERAL));
  target.Selection.push_back({VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, 0, 1});
  target.BaseSlice = 2;
  target.SliceCount = 3;
  std::vector<VkBufferImageCopy> regions;
  const VkDeviceSize size = CopyRegions(target, regions);
  UNSCOPED_INFO("regions: one mip of the 3D image is copied");
  CHECK(regions.size() == 1);
  UNSCOPED_INFO("regions: the slices of the view are copied");
  CHECK((regions.size() == 1 && regions[0].imageSubresource.mipLevel == 1 &&
         regions[0].imageOffset.z == 2 && regions[0].imageExtent.depth == 3 &&
         regions[0].bufferOffset == 0));
  UNSCOPED_INFO("regions: the staging holds the copied slices");
  CHECK(size == 4 * 4 * 3 * 4);

  target.BaseSlice = 6;
  target.SliceCount = VK_REMAINING_ARRAY_LAYERS;
  regions.clear();
  CopyRegions(target, regions);
  UNSCOPED_INFO("regions: the remaining slices of the mip are copied");
  CHECK(
      (regions.size() == 1 && regions[0].imageOffset.z == 6 && regions[0].imageExtent.depth == 2));

  DumpTarget layers = ImageDumpTarget(
      VK_FORMAT_R8G8B8A8_UNORM, {4, 4, 1},
      ImageLayouts(VK_FORMAT_R8G8B8A8_UNORM, false, 1, 2, VK_IMAGE_LAYOUT_UNDEFINED));
  layers.Layouts.Set({VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1, 1}, VK_IMAGE_LAYOUT_GENERAL);
  regions.clear();
  UNSCOPED_INFO("regions: undefined layers are not copied and take no staging");
  CHECK((CopyRegions(layers, regions) == 4 * 4 * 4 && regions.size() == 1 &&
         regions[0].imageSubresource.baseArrayLayer == 1 && regions[0].bufferOffset == 0));
}

TEST_CASE("Queue family ownership tracks partial transfers", "[Vulkan][resourceDumping]") {
  const auto use = [](uint32_t family, bool whole) {
    return OwnershipChange{OwnershipChange::Kind::Use, family, whole};
  };
  Ownership ownership;
  ApplyOwnershipChange(ownership, use(0, false));
  UNSCOPED_INFO("ownership: a use establishes the owner");
  CHECK((ownership.Is == Ownership::State::Owned && ownership.QueueFamilyIndex == 0));

  ApplyOwnershipChange(ownership, {OwnershipChange::Kind::Release, 1, true});
  UNSCOPED_INFO("ownership: a release leaves the resource without an owner");
  CHECK((ownership.Is == Ownership::State::Released && ownership.QueueFamilyIndex == 1));
  ApplyOwnershipChange(ownership, {OwnershipChange::Kind::Acquire, 1, true});
  UNSCOPED_INFO("ownership: the acquire gives the resource to the destination");
  CHECK((ownership.Is == Ownership::State::Owned && ownership.QueueFamilyIndex == 1));

  ApplyOwnershipChange(ownership, {OwnershipChange::Kind::Release, 0, false});
  UNSCOPED_INFO("ownership: a partial release mixes ownership");
  CHECK(ownership.Is == Ownership::State::Mixed);
  ApplyOwnershipChange(ownership, {OwnershipChange::Kind::Acquire, 0, false});
  UNSCOPED_INFO("ownership: a partial acquire keeps it mixed");
  CHECK(ownership.Is == Ownership::State::Mixed);
  ApplyOwnershipChange(ownership, use(2, true));
  UNSCOPED_INFO("ownership: a use of the whole resource takes it");
  CHECK((ownership.Is == Ownership::State::Owned && ownership.QueueFamilyIndex == 2));
  ApplyOwnershipChange(ownership, use(0, false));
  UNSCOPED_INFO("ownership: a partial use on another queue family mixes ownership");
  CHECK(ownership.Is == Ownership::State::Mixed);
}

TEST_CASE("Submit signals are deferred only when the copies can proceed",
          "[Vulkan][resourceDumping]") {
  const VkSemaphore binary = FakeHandle<VkSemaphore>(10);
  const VkSemaphore timeline = FakeHandle<VkSemaphore>(11);
  const VkFence fence = FakeHandle<VkFence>(12);
  const VkSemaphore semaphores[] = {binary, timeline};
  const uint64_t values[] = {0, 7};
  // The timeline semaphore has reached the value 2, and the other semaphores are binary.
  const MayWaitForLaterSignals laterSignals = [timeline](VkSemaphore semaphore, uint64_t value) {
    return semaphore == timeline && value > 2;
  };

  VkTimelineSemaphoreSubmitInfo timelineInfo{};
  timelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
  timelineInfo.signalSemaphoreValueCount = 2;
  timelineInfo.pSignalSemaphoreValues = values;
  VkSubmitInfo submit{};
  submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submit.pNext = &timelineInfo;
  submit.signalSemaphoreCount = 2;
  submit.pSignalSemaphores = semaphores;
  VkFence submitFence = fence;

  SubmitSignalsDeferral deferral;
  UNSCOPED_INFO("signals: they are deferred");
  CHECK(deferral.Defer(1, &submit, submitFence, laterSignals, false) == nullptr);
  UNSCOPED_INFO("signals: the submission signals nothing");
  CHECK((submit.signalSemaphoreCount == 0 && timelineInfo.signalSemaphoreValueCount == 0 &&
         submitFence == VK_NULL_HANDLE));
  std::optional<SubmitSignals> signals = deferral.Restore();
  UNSCOPED_INFO("signals: the deferred signals keep their semaphores, values and fence");
  CHECK((signals && signals->Fence == fence && signals->TimelineValues &&
         signals->Batches.size() == 1 && signals->Batches[0].size() == 2 &&
         signals->Batches[0][1].semaphore == timeline && signals->Batches[0][1].value == 7));
  UNSCOPED_INFO("signals: the submission is restored");
  CHECK((submit.signalSemaphoreCount == 2 && timelineInfo.signalSemaphoreValueCount == 2 &&
         submitFence == fence));
  UNSCOPED_INFO("signals: they are restored once");
  CHECK(!deferral.Restore());

  // Two batches share their VkTimelineSemaphoreSubmitInfo.
  VkSubmitInfo sharing[2] = {submit, submit};
  sharing[1].signalSemaphoreCount = 1;
  sharing[1].pSignalSemaphores = &timeline;
  const uint64_t sharedValues[] = {7};
  VkTimelineSemaphoreSubmitInfo sharedInfo{};
  sharedInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
  sharedInfo.signalSemaphoreValueCount = 1;
  sharedInfo.pSignalSemaphoreValues = sharedValues;
  sharing[0].pNext = &sharedInfo;
  sharing[0].signalSemaphoreCount = 1;
  sharing[0].pSignalSemaphores = &timeline;
  sharing[1].pNext = &sharedInfo;
  UNSCOPED_INFO("signals: batches sharing their timeline values are deferred");
  CHECK(deferral.Defer(2, sharing, submitFence, laterSignals, false) == nullptr);
  signals = deferral.Restore();
  {
    INFO("signals: batches sharing their timeline values keep them");
    REQUIRE(signals.has_value());
    REQUIRE(signals->Batches.size() == 2);
    REQUIRE_FALSE(signals->Batches[0].empty());
    REQUIRE_FALSE(signals->Batches[1].empty());
    CHECK(signals->Batches[0][0].value == 7);
    CHECK(signals->Batches[1][0].value == 7);
  }
  UNSCOPED_INFO("signals: shared timeline values are restored");
  CHECK((sharedInfo.signalSemaphoreValueCount == 1 && sharing[1].signalSemaphoreCount == 1));

  VkProtectedSubmitInfo protectedInfo{};
  protectedInfo.sType = VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO;
  protectedInfo.protectedSubmit = VK_TRUE;
  submit.pNext = &protectedInfo;
  UNSCOPED_INFO("signals: a protected submission is left as it is");
  CHECK((deferral.Defer(1, &submit, submitFence, laterSignals, false) != nullptr &&
         submit.signalSemaphoreCount == 2 && submitFence == fence));
  UNSCOPED_INFO("signals: nothing is restored when they are not deferred");
  CHECK(!deferral.Restore());

  VkSubmitInfo2 submit2{};
  submit2.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
  submit2.flags = VK_SUBMIT_PROTECTED_BIT;
  UNSCOPED_INFO("signals: a protected submission with synchronization2 is left as it is");
  CHECK(deferral.Defer(1, &submit2, submitFence, SubmitSignals::Function::QueueSubmit2,
                       laterSignals, false) != nullptr);

  // Two batches signal the same timeline semaphore, and the second one waits for the first.
  VkSemaphoreSubmitInfo first{};
  first.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
  first.semaphore = timeline;
  first.value = 1;
  first.stageMask = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT;
  VkSemaphoreSubmitInfo second = first;
  second.value = 2;
  VkSubmitInfo2 batches[2]{};
  for (VkSubmitInfo2& batch : batches) {
    batch.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    batch.signalSemaphoreInfoCount = 1;
  }
  batches[0].pSignalSemaphoreInfos = &first;
  batches[1].pSignalSemaphoreInfos = &second;
  batches[1].waitSemaphoreInfoCount = 1;
  batches[1].pWaitSemaphoreInfos = &first;
  UNSCOPED_INFO("signals: a batch waiting for an earlier batch keeps the submission as it is");
  CHECK((deferral.Defer(2, batches, submitFence, SubmitSignals::Function::QueueSubmit2,
                        laterSignals, false) != nullptr &&
         batches[0].signalSemaphoreInfoCount == 1 && batches[1].signalSemaphoreInfoCount == 1));

  // Another queue may wait for the first signal before it signals what the second batch waits for.
  VkSemaphoreSubmitInfo other = first;
  other.semaphore = FakeHandle<VkSemaphore>(12);
  batches[1].pWaitSemaphoreInfos = &other;
  UNSCOPED_INFO(
      "signals: a batch waiting for anything after an earlier signal keeps the submission");
  CHECK((deferral.Defer(2, batches, submitFence, SubmitSignals::Function::QueueSubmit2,
                        laterSignals, false) != nullptr &&
         batches[0].signalSemaphoreInfoCount == 1));

  batches[1].waitSemaphoreInfoCount = 0;
  UNSCOPED_INFO("signals: batches that do not wait after a signal are deferred");
  CHECK(deferral.Defer(2, batches, submitFence, SubmitSignals::Function::QueueSubmit2, laterSignals,
                       false) == nullptr);
  signals = deferral.Restore();
  {
    INFO("signals: a semaphore signaled by two batches stays in two batches");
    REQUIRE(signals.has_value());
    REQUIRE(signals->Batches.size() == 2);
    REQUIRE_FALSE(signals->Batches[0].empty());
    REQUIRE_FALSE(signals->Batches[1].empty());
    CHECK(signals->Batches[0][0].value == 1);
    CHECK(signals->Batches[1][0].value == 2);
  }
  UNSCOPED_INFO("signals: deferred signals wait for all commands, the copies included");
  CHECK(signals->Batches[0][0].stageMask == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);

  // A batch without command buffers waits at the transfer stage for a binary semaphore, whose
  // signal operation is submitted before the wait.
  VkSemaphoreSubmitInfo signal = first;
  signal.stageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
  VkSemaphoreSubmitInfo wait = other;
  wait.stageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  VkSubmitInfo2 staged{};
  staged.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
  staged.waitSemaphoreInfoCount = 1;
  staged.pWaitSemaphoreInfos = &wait;
  staged.signalSemaphoreInfoCount = 1;
  staged.pSignalSemaphoreInfos = &signal;
  UNSCOPED_INFO("signals: signals at specific stages are not deferred");
  CHECK((deferral.Defer(1, &staged, submitFence, SubmitSignals::Function::QueueSubmit2,
                        laterSignals, false) != nullptr &&
         staged.signalSemaphoreInfoCount == 1));
  signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  UNSCOPED_INFO("signals: a binary semaphore wait of a batch without command buffers is deferred");
  CHECK(deferral.Defer(1, &staged, submitFence, SubmitSignals::Function::QueueSubmit2, laterSignals,
                       false) == nullptr);
  deferral.Restore();

  // Another queue may wait for the signal before it signals the timeline value, and having command
  // buffers does not make the signal wait for the timeline value.
  wait.semaphore = timeline;
  wait.value = 3;
  UNSCOPED_INFO(
      "signals: a wait for a timeline value not reached yet keeps the submission as it is");
  CHECK((deferral.Defer(1, &staged, submitFence, SubmitSignals::Function::QueueSubmit2,
                        laterSignals, false) != nullptr &&
         staged.signalSemaphoreInfoCount == 1));
  VkCommandBufferSubmitInfo commandBufferInfo{};
  commandBufferInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
  staged.commandBufferInfoCount = 1;
  staged.pCommandBufferInfos = &commandBufferInfo;
  wait.stageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
  UNSCOPED_INFO(
      "signals: a wait for a timeline value not reached yet keeps the submission as it is, "
      "whatever its stages and command buffers");
  CHECK(deferral.Defer(1, &staged, submitFence, SubmitSignals::Function::QueueSubmit2, laterSignals,
                       false) != nullptr);
  wait.value = 2;
  UNSCOPED_INFO("signals: a wait for a timeline value reached already is deferred");
  CHECK(deferral.Defer(1, &staged, submitFence, SubmitSignals::Function::QueueSubmit2, laterSignals,
                       false) == nullptr);
  deferral.Restore();
  wait.value = 3;
  staged.signalSemaphoreInfoCount = 0;
  UNSCOPED_INFO("signals: a submission signaling only a fence is deferred whatever its waits");
  CHECK(deferral.Defer(1, &staged, submitFence, SubmitSignals::Function::QueueSubmit2, laterSignals,
                       false) == nullptr);
  deferral.Restore();

  // The copies wait for the semaphore waits of the earlier submissions to the queue, which neither
  // the fence nor the semaphore signals of the submission wait for.
  staged.waitSemaphoreInfoCount = 0;
  UNSCOPED_INFO("signals: a fence is not deferred after earlier work waiting for later signals");
  CHECK((deferral.Defer(1, &staged, submitFence, SubmitSignals::Function::QueueSubmit2,
                        laterSignals, true) != nullptr &&
         submitFence == fence));
  staged.signalSemaphoreInfoCount = 1;
  UNSCOPED_INFO("signals: semaphore signals are not deferred after earlier work waiting for later "
                "signals");
  CHECK((deferral.Defer(1, &staged, submitFence, SubmitSignals::Function::QueueSubmit2,
                        laterSignals, true) != nullptr &&
         staged.signalSemaphoreInfoCount == 1));
  VkFence noFence = VK_NULL_HANDLE;
  staged.signalSemaphoreInfoCount = 0;
  UNSCOPED_INFO("signals: a submission signaling nothing is deferred after any earlier work");
  CHECK(deferral.Defer(1, &staged, noFence, SubmitSignals::Function::QueueSubmit2, laterSignals,
                       true) == nullptr);
  deferral.Restore();
  staged.waitSemaphoreInfoCount = 1;

  const VkPipelineStageFlags transferStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
  VkSubmitInfo waiting{};
  waiting.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  waiting.waitSemaphoreCount = 1;
  waiting.pWaitSemaphores = &other.semaphore;
  waiting.pWaitDstStageMask = &transferStage;
  waiting.signalSemaphoreCount = 1;
  waiting.pSignalSemaphores = &binary;
  UNSCOPED_INFO(
      "signals: a binary semaphore wait of a vkQueueSubmit without command buffers is deferred");
  CHECK(deferral.Defer(1, &waiting, submitFence, laterSignals, false) == nullptr);
  deferral.Restore();
  uint64_t waitValue = 3;
  VkTimelineSemaphoreSubmitInfo waitValues{};
  waitValues.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
  waitValues.waitSemaphoreValueCount = 1;
  waitValues.pWaitSemaphoreValues = &waitValue;
  waiting.pNext = &waitValues;
  waiting.pWaitSemaphores = &timeline;
  const VkCommandBuffer commandBuffer = FakeHandle<VkCommandBuffer>(13);
  waiting.commandBufferCount = 1;
  waiting.pCommandBuffers = &commandBuffer;
  UNSCOPED_INFO(
      "signals: a vkQueueSubmit waiting for a timeline value not reached yet is kept as it is");
  CHECK((deferral.Defer(1, &waiting, submitFence, laterSignals, false) != nullptr &&
         waiting.signalSemaphoreCount == 1));
  waitValue = 2;
  UNSCOPED_INFO(
      "signals: a vkQueueSubmit waiting for a timeline value reached already is deferred");
  CHECK(deferral.Defer(1, &waiting, submitFence, laterSignals, false) == nullptr);
  deferral.Restore();
}

TEST_CASE("Texel conversion produces RGB for supported formats and aspects",
          "[Vulkan][resourceDumping]") {
  std::vector<uint8_t> rgb;

  const uint8_t bgra[] = {10, 20, 30, 40};
  UNSCOPED_INFO("convert: B8G8R8A8 is converted");
  CHECK(ConvertToRgb8(VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, bgra, 1, 1, rgb));
  UNSCOPED_INFO("convert: B8G8R8A8 swaps red and blue and drops alpha");
  CHECK(rgb == std::vector<uint8_t>{30, 20, 10});

  const uint8_t red[] = {200};
  UNSCOPED_INFO("convert: R8 is converted");
  CHECK(ConvertToRgb8(VK_FORMAT_R8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, red, 1, 1, rgb));
  UNSCOPED_INFO("convert: one channel is red");
  CHECK(rgb == std::vector<uint8_t>{200, 0, 0});

  float floats[4] = {0.0f, 0.5f, 2.0f, -1.0f};
  uint8_t floatTexel[sizeof(floats)];
  std::memcpy(floatTexel, floats, sizeof(floats));
  UNSCOPED_INFO("convert: R32G32B32A32_SFLOAT is converted");
  CHECK(ConvertToRgb8(VK_FORMAT_R32G32B32A32_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT, floatTexel, 1, 1,
                      rgb));
  UNSCOPED_INFO("convert: floats are clamped to 0-1");
  CHECK(rgb == std::vector<uint8_t>{0, 128, 255});

  const uint16_t halfOne = 0x3c00;
  uint8_t halfTexel[2];
  std::memcpy(halfTexel, &halfOne, sizeof(halfOne));
  UNSCOPED_INFO("convert: R16_SFLOAT is converted");
  CHECK(ConvertToRgb8(VK_FORMAT_R16_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT, halfTexel, 1, 1, rgb));
  REQUIRE_FALSE(rgb.empty());
  UNSCOPED_INFO("convert: half 1.0 is white");
  CHECK(rgb[0] == 255);

  const int8_t snorm[] = {-127, 0, 127, 127};
  uint8_t snormTexel[4];
  std::memcpy(snormTexel, snorm, sizeof(snorm));
  UNSCOPED_INFO("convert: R8G8B8A8_SNORM is converted");
  CHECK(ConvertToRgb8(VK_FORMAT_R8G8B8A8_SNORM, VK_IMAGE_ASPECT_COLOR_BIT, snormTexel, 1, 1, rgb));
  UNSCOPED_INFO("convert: signed normalized values map from -1 to 1");
  CHECK(rgb == std::vector<uint8_t>{0, 128, 255});

  const uint32_t packed = (3u << 30) | (1023u << 20) | (0u << 10) | 512u;
  uint8_t packedTexel[4];
  std::memcpy(packedTexel, &packed, sizeof(packed));
  UNSCOPED_INFO("convert: A2B10G10R10 is converted");
  CHECK(ConvertToRgb8(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_IMAGE_ASPECT_COLOR_BIT, packedTexel, 1,
                      1, rgb));
  UNSCOPED_INFO("convert: A2B10G10R10 channels");
  CHECK(rgb == std::vector<uint8_t>{128, 0, 255});

  const uint32_t depth24 = 0xff000000u | 0xffffffu;
  uint8_t depthTexel[4];
  std::memcpy(depthTexel, &depth24, sizeof(depth24));
  UNSCOPED_INFO("convert: the depth of D24_UNORM_S8_UINT is converted");
  CHECK(
      ConvertToRgb8(VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_ASPECT_DEPTH_BIT, depthTexel, 1, 1, rgb));
  UNSCOPED_INFO("convert: the depth ignores the upper byte and is red");
  CHECK(rgb == std::vector<uint8_t>{255, 0, 0});

  const float depths[] = {0.5f, 0.75f, NAN, 1.0f};
  uint8_t depthTexels[sizeof(depths)];
  std::memcpy(depthTexels, depths, sizeof(depths));
  UNSCOPED_INFO("convert: D32_SFLOAT is converted");
  CHECK(ConvertToRgb8(VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT, depthTexels, 4, 1, rgb));
  UNSCOPED_INFO("convert: depth is stretched from the lowest to the highest value");
  CHECK(rgb == std::vector<uint8_t>{0, 0, 0, 128, 0, 0, 0, 0, 0, 255, 0, 0});

  const float extremeDepths[] = {-3e38f, 0.0f, 3e38f};
  uint8_t extremeTexels[sizeof(extremeDepths)];
  std::memcpy(extremeTexels, extremeDepths, sizeof(extremeDepths));
  UNSCOPED_INFO("convert: D32_SFLOAT with extreme values is converted");
  CHECK(ConvertToRgb8(VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT, extremeTexels, 3, 1, rgb));
  UNSCOPED_INFO("convert: depth is stretched when its range exceeds the largest float");
  CHECK(rgb == std::vector<uint8_t>{0, 0, 0, 128, 0, 0, 255, 0, 0});

  const uint8_t stencil[] = {7};
  UNSCOPED_INFO("convert: stencil is converted");
  CHECK(
      ConvertToRgb8(VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_ASPECT_STENCIL_BIT, stencil, 1, 1, rgb));
  UNSCOPED_INFO("convert: a stencil of one value is written as it is");
  CHECK(rgb == std::vector<uint8_t>{7, 0, 0});

  const uint8_t stencils[] = {2, 3, 4};
  UNSCOPED_INFO("convert: stencils are converted");
  CHECK(
      ConvertToRgb8(VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_ASPECT_STENCIL_BIT, stencils, 3, 1, rgb));
  UNSCOPED_INFO("convert: stencil is stretched from the lowest to the highest value");
  CHECK(rgb == std::vector<uint8_t>{0, 0, 0, 128, 0, 0, 255, 0, 0});

  const uint8_t integer[] = {1, 2, 3, 4};
  rgb.clear();
  UNSCOPED_INFO("convert: integer formats have no conversion");
  CHECK(!ConvertToRgb8(VK_FORMAT_R8G8B8A8_UINT, VK_IMAGE_ASPECT_COLOR_BIT, integer, 1, 1, rgb));
  UNSCOPED_INFO("convert: planes have no conversion");
  CHECK(!ConvertToRgb8(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, VK_IMAGE_ASPECT_PLANE_0_BIT, integer, 1,
                       1, rgb));
  UNSCOPED_INFO("convert: formats without a conversion allocate nothing");
  CHECK(rgb.empty());
}

} // namespace

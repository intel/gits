// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Host-only tests for the bytes of an exported object that an import uses and the exporting API
// does not restore. Missing one would leave the import with storage whose contents nothing
// restores.

#include "restoredContents.h"

#include <catch2/catch_test_macros.hpp>
#include <vector>

namespace {

using gits::stream::ContentRange;
using gits::stream::IsBound;
using gits::stream::Overlaps;
using gits::stream::RestoredContents;
using gits::stream::TextureRange;
using gits::stream::UnrestoredRanges;

constexpr uint64_t kSize = 0x10000;

bool Equal(const std::vector<ContentRange>& ranges, const std::vector<ContentRange>& expected) {
  if (ranges.size() != expected.size()) {
    return false;
  }
  for (size_t i = 0; i < ranges.size(); ++i) {
    if (ranges[i].Offset != expected[i].Offset || ranges[i].Size != expected[i].Size) {
      return false;
    }
  }
  return true;
}

TEST_CASE("A resource covering the object restores every range", "[common][restoredContents]") {
  const RestoredContents contents{kSize, {{0, kSize}}, {{0, kSize}}, {}};
  UNSCOPED_INFO("a resource over the whole object restores all of it");
  CHECK(UnrestoredRanges(contents, {0, kSize}).empty());
  UNSCOPED_INFO("and any range in it");
  CHECK(UnrestoredRanges(contents, {0x4000, 0x100}).empty());
}

TEST_CASE("Only bytes past the restored resource are missing", "[common][restoredContents]") {
  // A resource over the first half.
  const RestoredContents contents{kSize, {{0, kSize / 2}}, {{0, kSize / 2}}, {}};
  UNSCOPED_INFO("an import of the half no resource covers is not restored");
  CHECK(Equal(UnrestoredRanges(contents, {kSize / 2, kSize / 2}), {{kSize / 2, kSize / 2}}));
  UNSCOPED_INFO("an import past the end of the resource is not restored from that end");
  CHECK(Equal(UnrestoredRanges(contents, {0x1000, kSize / 2}), {{kSize / 2, 0x1000}}));
  UNSCOPED_INFO("an import of the covered half is restored");
  CHECK(UnrestoredRanges(contents, {0, kSize / 2}).empty());
}

TEST_CASE("Unrestored ranges include gaps between unordered resources",
          "[common][restoredContents]") {
  const RestoredContents contents{kSize, {{0xC000, 0x2000}, {0, 0x4000}, {0x8000, 0x2000}}, {}, {}};
  UNSCOPED_INFO(
      "each gap between resources and after the last is not restored, in whatever order the "
      "resources are reported");
  CHECK(Equal(UnrestoredRanges(contents, {0, kSize}),
              {{0x4000, 0x4000}, {0xA000, 0x2000}, {0xE000, 0x2000}}));
  UNSCOPED_INFO("a range ending in a gap is not restored to its end");
  CHECK(Equal(UnrestoredRanges(contents, {0x2000, 0x3000}), {{0x4000, 0x1000}}));
  UNSCOPED_INFO("a range in a resource is");
  CHECK(UnrestoredRanges(contents, {0x8000, 0x1000}).empty());
}

TEST_CASE("Adjacent and overlapping resources cover a continuous range",
          "[common][restoredContents]") {
  const RestoredContents adjacent{kSize, {{0x4000, 0xC000}, {0, 0x4000}}, {}, {}};
  UNSCOPED_INFO("adjacent resources restore the range they span");
  CHECK(UnrestoredRanges(adjacent, {0, kSize}).empty());
  const RestoredContents overlapping{
      kSize, {{0, 0x6000}, {0x2000, 0x2000}, {0x5000, 0xB000}}, {}, {}};
  UNSCOPED_INFO("a resource within another does not end the restored range");
  CHECK(UnrestoredRanges(overlapping, {0, kSize}).empty());
}

TEST_CASE("An import without a restored resource is missing in full",
          "[common][restoredContents]") {
  const RestoredContents contents{kSize, {}, {}, {}};
  UNSCOPED_INFO("with no restored resource, all of an import is not restored");
  CHECK(Equal(UnrestoredRanges(contents, {0x100, 0x10}), {{0x100, 0x10}}));
  UNSCOPED_INFO("an empty range needs nothing restored");
  CHECK(UnrestoredRanges(contents, {0x100, 0}).empty());
}

TEST_CASE("Only nonempty ranges overlapping a resource are bound", "[common][restoredContents]") {
  // An image bound at 0x4000 whose contents are not restored.
  const RestoredContents contents{
      kSize, {{0, 0x4000}}, {{0, 0x4000}, {0x4000, 0x2000}}, {{0x4000, 0x2000}}};
  UNSCOPED_INFO("a range over part of a resource is bound");
  CHECK(IsBound(contents, {0x5000, 0x4000}));
  UNSCOPED_INFO("a range just past the last resource is not");
  CHECK(!IsBound(contents, {0x6000, 0x1000}));
  UNSCOPED_INFO("an empty range is not");
  CHECK(!IsBound(contents, {0x8000, 0}));
  UNSCOPED_INFO("an empty range inside a resource is not");
  CHECK(!IsBound(contents, {0x1000, 0}));

  const RestoredContents empty{kSize, {}, {{0x2000, 0}}, {}};
  UNSCOPED_INFO("a range over an empty resource is not");
  CHECK(!IsBound(empty, {0x1000, 0x2000}));
}

TEST_CASE("Resources overlapping an imported range are required", "[common][restoredContents]") {
  // An import relies on the contents of 0x4000 to 0x6000.
  RestoredContents contents{kSize, {{0, kSize}}, {{0, kSize}}, {}};
  contents.Required.push_back({0x4000, 0x2000});
  UNSCOPED_INFO("a resource over part of a required range is required");
  CHECK(Overlaps(contents.Required, {0x5000, 0x4000}));
  UNSCOPED_INFO("a resource just past the required range is not");
  CHECK(!Overlaps(contents.Required, {0x6000, 0x1000}));
  UNSCOPED_INFO("a resource just before the required range is not");
  CHECK(!Overlaps(contents.Required, {0x2000, 0x2000}));
  UNSCOPED_INFO("an empty resource is not");
  CHECK(!Overlaps(contents.Required, {0x5000, 0}));
  UNSCOPED_INFO("nothing is required without an import");
  CHECK(!Overlaps({}, {0, kSize}));
}

TEST_CASE("A texture uses its image range or the rest of the object",
          "[common][restoredContents]") {
  const RestoredContents contents{kSize, {}, {{0x2000, 0x3000}}, {{0x2000, 0x3000}}};
  const ContentRange image = TextureRange(contents, 0x2000);
  UNSCOPED_INFO("a texture takes the range of the image bound at its offset");
  CHECK((image.Offset == 0x2000 && image.Size == 0x3000));
  const ContentRange rest = TextureRange(contents, 0x1000);
  UNSCOPED_INFO("a texture where no image is bound takes the rest of the object");
  CHECK((rest.Offset == 0x1000 && rest.Size == kSize - 0x1000));
}

} // namespace

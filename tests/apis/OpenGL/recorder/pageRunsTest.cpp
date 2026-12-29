// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Host-only tests for the runs of written pages that a coherent map publishes. A run spanning
// clean pages would copy and record them too, which for sparse writes to a large map inflates the
// capture overhead and the stream by up to the size of the map. Also for the changed spans of a
// run that a GPU-written map publishes, so that its unchanged bytes do not overwrite GPU results,
// and for the bytes a map publishes around the ones the recorder read back after a GPU copy.

#include "watchedShadow.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <span>
#include <vector>

namespace {

using gits::opengl::ChangedSpans;
using gits::opengl::KnownBytes;
using gits::opengl::PageRuns;
using gits::opengl::WatchedShadow;

constexpr size_t kPage = 4096;
constexpr uintptr_t kBase = 0x100000;

bool Equal(const std::vector<WatchedShadow::ByteRange>& runs,
           const std::vector<WatchedShadow::ByteRange>& expected) {
  if (runs.size() != expected.size()) {
    return false;
  }
  for (size_t i = 0; i < runs.size(); ++i) {
    if (runs[i].Offset != expected[i].Offset || runs[i].Length != expected[i].Length) {
      return false;
    }
  }
  return true;
}

TEST_CASE("No written pages produce no runs", "[OpenGL][pageRuns]") {
  UNSCOPED_INFO("no written page gives no run");
  CHECK(PageRuns({}, kPage, kBase, 4 * kPage).empty());
}

TEST_CASE("Separate written pages produce separate runs", "[OpenGL][pageRuns]") {
  // A page near each end of a large map.
  const size_t size = 1024 * kPage;
  const std::vector<uintptr_t> pages{kBase, kBase + 1023 * kPage};
  UNSCOPED_INFO("pages at both ends give two runs without the clean pages between them");
  CHECK(Equal(PageRuns(pages, kPage, kBase, size), {{0, kPage}, {1023 * kPage, kPage}}));
}

TEST_CASE("Consecutive written pages form a single run", "[OpenGL][pageRuns]") {
  const std::vector<uintptr_t> pages{kBase + kPage, kBase + 2 * kPage, kBase + 3 * kPage,
                                     kBase + 5 * kPage};
  UNSCOPED_INFO("consecutive pages give one run, and the next written page another");
  CHECK(Equal(PageRuns(pages, kPage, kBase, 8 * kPage), {{kPage, 3 * kPage}, {5 * kPage, kPage}}));
}

TEST_CASE("Page runs are clipped to the mapping", "[OpenGL][pageRuns]") {
  // A map that starts and ends within pages.
  const uintptr_t begin = kBase + 100;
  const size_t size = 2 * kPage;
  const std::vector<uintptr_t> pages{kBase, kBase + kPage, kBase + 2 * kPage};
  UNSCOPED_INFO("a run starts at the map and ends with it");
  CHECK(Equal(PageRuns(pages, kPage, begin, size), {{0, size}}));
}

TEST_CASE("Pages outside the mapping are skipped", "[OpenGL][pageRuns]") {
  const std::vector<uintptr_t> pages{kBase - kPage, kBase + kPage, kBase + 4 * kPage};
  UNSCOPED_INFO("pages before and after the map are skipped");
  CHECK(Equal(PageRuns(pages, kPage, kBase, 2 * kPage), {{kPage, kPage}}));
}

TEST_CASE("Unchanged bytes produce no spans", "[OpenGL][pageRuns]") {
  const std::vector<uint8_t> bytes(16, 7);
  UNSCOPED_INFO("unchanged bytes give no span");
  CHECK(ChangedSpans(bytes, bytes).empty());
}

TEST_CASE("Each isolated changed byte produces a span", "[OpenGL][pageRuns]") {
  // 32-bit integers from 0 to 1 change one byte each.
  const std::vector<uint8_t> baseline(16, 0);
  std::vector<uint8_t> bytes(16, 0);
  for (size_t offset = 0; offset < bytes.size(); offset += 4) {
    bytes[offset] = 1;
  }
  UNSCOPED_INFO("each changed byte between unchanged ones is a span");
  CHECK(Equal(ChangedSpans(bytes, baseline), {{0, 1}, {4, 1}, {8, 1}, {12, 1}}));
}

TEST_CASE("Adjacent changed bytes form one span", "[OpenGL][pageRuns]") {
  const std::vector<uint8_t> baseline(8, 0);
  const std::vector<uint8_t> bytes{0, 1, 2, 3, 0, 0, 5, 6};
  UNSCOPED_INFO("adjacent changed bytes give one span, up to the end");
  CHECK(Equal(ChangedSpans(bytes, baseline), {{1, 3}, {6, 2}}));
}

TEST_CASE("All unknown bytes are published", "[OpenGL][pageRuns]") {
  const KnownBytes known;
  const std::vector<uint8_t> bytes(16, 0);
  UNSCOPED_INFO("without known bytes, every byte is published");
  CHECK(Equal(known.UnknownOrChangedSpans(0, bytes), {{0, 16}}));
}

TEST_CASE("Known bytes are skipped unless changed", "[OpenGL][pageRuns]") {
  // Bytes 4 to 12 were read back, and the application then wrote byte 8.
  KnownBytes known;
  known.Set(4, std::vector<uint8_t>(8, 9));
  std::vector<uint8_t> bytes(16, 0);
  std::fill(bytes.begin() + 4, bytes.begin() + 12, 9);
  bytes[8] = 1;
  UNSCOPED_INFO("known bytes the application did not change are skipped, and the others published");
  CHECK(Equal(known.UnknownOrChangedSpans(0, bytes), {{0, 4}, {8, 1}, {12, 4}}));
  UNSCOPED_INFO("spans of a run starting within known bytes are relative to the run");
  CHECK(Equal(known.UnknownOrChangedSpans(6, std::span(bytes).subspan(6, 4)), {{2, 1}}));
}

TEST_CASE("Known byte ranges can be replaced and forgotten", "[OpenGL][pageRuns]") {
  KnownBytes known;
  known.Set(0, std::vector<uint8_t>(16, 1));
  known.Set(4, std::vector<uint8_t>(4, 2));
  std::vector<uint8_t> bytes(16, 1);
  std::fill(bytes.begin() + 4, bytes.begin() + 8, 2);
  UNSCOPED_INFO("a later read-back replaces known bytes");
  CHECK(known.UnknownOrChangedSpans(0, bytes).empty());
  known.Forget(2, 4);
  known.Forget(10, 2);
  UNSCOPED_INFO("forgotten bytes are published again, within and across earlier read-backs");
  CHECK(Equal(known.UnknownOrChangedSpans(0, bytes), {{2, 4}, {10, 2}}));
  known.Forget(0, 16);
  UNSCOPED_INFO("forgetting every known byte leaves none");
  CHECK(known.Empty());
}

} // namespace

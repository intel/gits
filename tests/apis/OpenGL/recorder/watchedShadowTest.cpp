// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Host-only tests for watched shadows of persistent maps: publication must report every
// page written since the last one, and a refresh from the driver mapping must never replace bytes
// the application wrote, including from other threads while the shadow is published or refreshed.

#include "watchedShadow.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <atomic>
#include <cstring>
#include <span>
#include <thread>
#include <vector>

namespace {

using gits::opengl::WatchedShadow;

constexpr size_t kPage = 4096;
constexpr size_t kPages = 8;
constexpr size_t kSize = kPages * kPage;
constexpr auto kOnAccess = WatchedShadow::Refresh::OnAccess;

volatile uint8_t* Bytes(WatchedShadow& shadow) {
  return static_cast<volatile uint8_t*>(shadow.Data());
}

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

TEST_CASE("Taking written shadow pages resets their dirty state", "[OpenGL][watchedShadow]") {
  WatchedShadow shadow(kSize, WatchedShadow::Tracking::PageProtection);
  shadow.ResetWriteWatch();
  UNSCOPED_INFO("a reset shadow has no writes");
  CHECK(shadow.TakeDirtyRanges(shadow.Data(), kSize).empty());
  Bytes(shadow)[kPage + 1] = 1;
  Bytes(shadow)[2 * kPage + 5] = 2;
  Bytes(shadow)[6 * kPage] = 3;
  UNSCOPED_INFO("written pages are taken as runs");
  CHECK(Equal(shadow.TakeDirtyRanges(shadow.Data(), kSize),
              {{kPage, 2 * kPage}, {6 * kPage, kPage}}));
  UNSCOPED_INFO("taken pages are not taken again");
  CHECK(shadow.TakeDirtyRanges(shadow.Data(), kSize).empty());
  Bytes(shadow)[kPage + 2] = 4;
  UNSCOPED_INFO("a taken page written again is taken again");
  CHECK(Equal(shadow.TakeDirtyRanges(shadow.Data(), kSize), {{kPage, kPage}}));
  UNSCOPED_INFO("writes reach the shadow");
  CHECK((Bytes(shadow)[kPage + 1] == 1 && Bytes(shadow)[kPage + 2] == 4));
  Bytes(shadow)[3 * kPage] = 5;
  UNSCOPED_INFO("an enclosing dirty range does not forget the written pages");
  CHECK((shadow.DirtyRange(shadow.Data(), kSize).has_value() &&
         !shadow.TakeDirtyRanges(shadow.Data(), kSize).empty()));
}

TEST_CASE("Each written shadow page is counted once", "[OpenGL][watchedShadow]") {
  const uint64_t pending = WatchedShadow::PendingWrittenPages();
  {
    WatchedShadow shadow(kSize, WatchedShadow::Tracking::PageProtection);
    UNSCOPED_INFO("a new shadow counts as written");
    CHECK(shadow.MayHaveWrittenPages());
    shadow.ResetWriteWatch();
    UNSCOPED_INFO("a reset shadow has no written pages");
    CHECK((!shadow.MayHaveWrittenPages() && WatchedShadow::PendingWrittenPages() == pending));
    Bytes(shadow)[0] = 1;
    Bytes(shadow)[1] = 2;
    Bytes(shadow)[kPage] = 3;
    UNSCOPED_INFO("each written page counts once");
    CHECK((shadow.MayHaveWrittenPages() && WatchedShadow::PendingWrittenPages() == pending + 2));
    shadow.TakeDirtyRanges(shadow.Data(), kSize);
    UNSCOPED_INFO("taken pages no longer count");
    CHECK((!shadow.MayHaveWrittenPages() && WatchedShadow::PendingWrittenPages() == pending));
    Bytes(shadow)[2 * kPage] = 4;
  }
  UNSCOPED_INFO("a destroyed shadow's written pages no longer count");
  CHECK(WatchedShadow::PendingWrittenPages() == pending);
}

TEST_CASE("Write watch reports written pages without counting them", "[OpenGL][watchedShadow]") {
  const uint64_t pending = WatchedShadow::PendingWrittenPages();
  WatchedShadow shadow(kSize, WatchedShadow::Tracking::WriteWatch);
  shadow.ResetWriteWatch();
  UNSCOPED_INFO("a write-watch shadow may always have written pages, and adds none to the count");
  CHECK((shadow.MayHaveWrittenPages() && WatchedShadow::PendingWrittenPages() == pending));
  UNSCOPED_INFO("a reset write-watch shadow has no writes");
  CHECK(shadow.TakeDirtyRanges(shadow.Data(), kSize).empty());
  Bytes(shadow)[kPage + 1] = 1;
  Bytes(shadow)[2 * kPage + 5] = 2;
  Bytes(shadow)[6 * kPage] = 3;
  UNSCOPED_INFO("pages written under write watch are taken as runs");
  CHECK(Equal(shadow.TakeDirtyRanges(shadow.Data(), kSize),
              {{kPage, 2 * kPage}, {6 * kPage, kPage}}));
  UNSCOPED_INFO("pages taken under write watch are not taken again");
  CHECK(shadow.TakeDirtyRanges(shadow.Data(), kSize).empty());
}

TEST_CASE("Stale shadow pages refresh on first access", "[OpenGL][watchedShadow]") {
  WatchedShadow shadow(kSize, WatchedShadow::Tracking::PageProtection);
  std::vector<uint8_t> source(kSize, 0xAB);
  std::vector<uint8_t> baseline(kSize, 0);
  shadow.ResetWriteWatch();
  Bytes(shadow)[3 * kPage] = 7;
  shadow.SetRefreshSource(shadow.Data(), kSize, source.data(), baseline, kOnAccess);
  shadow.MarkUnwrittenStale();
  UNSCOPED_INFO("a stale page reads the driver contents");
  CHECK((Bytes(shadow)[10] == 0xAB));
  UNSCOPED_INFO("only the refreshed page updates the baseline");
  CHECK((baseline[10] == 0xAB && baseline[kPage] == 0));
  UNSCOPED_INFO("reading a stale page does not make it written");
  CHECK(shadow.TakeDirtyRanges(shadow.Data(), kSize).size() == 1);
  Bytes(shadow)[kPage + 3] = 9;
  UNSCOPED_INFO("writing a stale page refreshes it first, then keeps the write");
  CHECK((Bytes(shadow)[kPage + 3] == 9 && Bytes(shadow)[kPage + 4] == 0xAB));
  UNSCOPED_INFO("writing a stale page makes it written");
  CHECK(Equal(shadow.TakeDirtyRanges(shadow.Data(), kSize), {{kPage, kPage}}));
  std::memset(source.data(), 0xEF, kSize);
  UNSCOPED_INFO("each stale page refreshes once");
  CHECK((Bytes(shadow)[11] == 0xAB && Bytes(shadow)[kPage + 5] == 0xAB && baseline[11] == 0xAB));
}

TEST_CASE("Read refresh preserves a stale page written before its first read",
          "[OpenGL][watchedShadow]") {
  WatchedShadow shadow(kSize, WatchedShadow::Tracking::PageProtection);
  std::vector<uint8_t> source(kSize, 0xAB);
  std::vector<uint8_t> baseline(kSize, 0);
  shadow.ResetWriteWatch();
  shadow.SetRefreshSource(shadow.Data(), kSize, source.data(), baseline,
                          WatchedShadow::Refresh::OnRead);
  shadow.MarkUnwrittenStale();
  Bytes(shadow)[kPage + 3] = 9;
  UNSCOPED_INFO("writing a stale page keeps its earlier bytes and the baseline");
  CHECK((Bytes(shadow)[kPage + 3] == 9 && Bytes(shadow)[kPage + 4] == 0 && baseline[kPage] == 0));
  UNSCOPED_INFO("writing a stale page makes it written");
  CHECK(Equal(shadow.TakeDirtyRanges(shadow.Data(), kSize), {{kPage, kPage}}));
  UNSCOPED_INFO("reading a stale page refreshes it");
  CHECK((Bytes(shadow)[10] == 0xAB && baseline[10] == 0xAB));
}

TEST_CASE("Written shadow pages do not become stale", "[OpenGL][watchedShadow]") {
  WatchedShadow shadow(kSize, WatchedShadow::Tracking::PageProtection);
  std::vector<uint8_t> source(kSize, 0xCD);
  shadow.ResetWriteWatch();
  shadow.SetRefreshSource(shadow.Data(), kSize, source.data(), {}, kOnAccess);
  Bytes(shadow)[2 * kPage] = 1;
  shadow.MarkUnwrittenStale();
  UNSCOPED_INFO("a page written before it is taken keeps its bytes");
  CHECK((Bytes(shadow)[2 * kPage] == 1 && Bytes(shadow)[2 * kPage + 1] == 0));
  UNSCOPED_INFO("an unwritten page refreshes");
  CHECK((Bytes(shadow)[0] == 0xCD));
}

TEST_CASE("Refresh merges driver data with writes to a shadow page", "[OpenGL][watchedShadow]") {
  WatchedShadow shadow(kSize, WatchedShadow::Tracking::PageProtection);
  std::vector<uint8_t> source(kSize, 0x5A);
  std::vector<uint8_t> baseline(kSize, 0);
  shadow.ResetWriteWatch();
  shadow.SetRefreshSource(shadow.Data(), kSize, source.data(), baseline, kOnAccess);
  Bytes(shadow)[2 * kPage + 1] = 1;
  shadow.MarkUnwrittenStale();
  UNSCOPED_INFO("only the unwritten bytes of a written page update the baseline");
  CHECK((baseline[2 * kPage] == 0x5A && baseline[2 * kPage + 1] == 0));
  UNSCOPED_INFO("a written page keeps its written bytes and gets the others");
  CHECK((Bytes(shadow)[2 * kPage + 1] == 1 && Bytes(shadow)[2 * kPage] == 0x5A &&
         Bytes(shadow)[3 * kPage - 1] == 0x5A));
  UNSCOPED_INFO("a refreshed written page stays written");
  CHECK(Equal(shadow.TakeDirtyRanges(shadow.Data(), kSize), {{2 * kPage, kPage}}));
}

TEST_CASE("Concurrent writes survive shadow refreshes", "[OpenGL][watchedShadow]") {
  const bool withBaseline = GENERATE(false, true);
  CAPTURE(withBaseline);
  constexpr size_t writers = 4;
  constexpr uint32_t writes = 20000;
  WatchedShadow shadow(kSize, WatchedShadow::Tracking::PageProtection);
  std::vector<uint8_t> source(kSize, 0);
  std::vector<uint8_t> baseline(kSize, 0);
  shadow.ResetWriteWatch();
  shadow.SetRefreshSource(shadow.Data(), kSize, source.data(),
                          withBaseline ? std::span<uint8_t>(baseline) : std::span<uint8_t>(),
                          kOnAccess);
  std::atomic<size_t> running{writers};
  std::vector<std::thread> threads;
  for (size_t writer = 0; writer < writers; ++writer) {
    threads.emplace_back([&shadow, &running, writer] {
      auto* value = reinterpret_cast<volatile uint32_t*>(Bytes(shadow) + (writer * 2 + 1) * kPage);
      for (uint32_t index = 1; index <= writes; ++index) {
        *value = index;
      }
      running.fetch_sub(1);
    });
  }
  // Publishes the taken pages to the driver mapping, as MapTrackingService does before a refresh.
  std::vector<bool> taken(kPages, false);
  const auto publish = [&] {
    for (const auto& run : shadow.TakeDirtyRanges(shadow.Data(), kSize)) {
      std::vector<uint8_t> snapshot(run.Length);
      std::memcpy(snapshot.data(), static_cast<const uint8_t*>(shadow.Data()) + run.Offset,
                  run.Length);
      std::memcpy(source.data() + run.Offset, snapshot.data(), run.Length);
      if (withBaseline) {
        std::memcpy(baseline.data() + run.Offset, snapshot.data(), run.Length);
      }
      for (size_t page = run.Offset / kPage; page < (run.Offset + run.Length) / kPage; ++page) {
        taken[page] = true;
      }
    }
  };
  while (running.load() != 0) {
    publish();
    shadow.MarkUnwrittenStale();
  }
  for (auto& thread : threads) {
    thread.join();
  }
  publish();
  for (size_t writer = 0; writer < writers; ++writer) {
    CAPTURE(writer);
    const size_t offset = (writer * 2 + 1) * kPage;
    uint32_t published = 0;
    std::memcpy(&published, source.data() + offset, sizeof(published));
    UNSCOPED_INFO("the last write of each thread is published");
    CHECK(published == writes);
    UNSCOPED_INFO("the last write of each thread survives concurrent refreshes");
    CHECK((*reinterpret_cast<const volatile uint32_t*>(Bytes(shadow) + offset) == writes));
    UNSCOPED_INFO("every page written concurrently is taken");
    CHECK(taken[writer * 2 + 1]);
  }
}

} // namespace

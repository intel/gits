// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Host-only tests for RaytracingOptimizationService: no GPU, no driver, no stream. The chain
// reduction decides what the state restore replays, and getting it wrong is silent - a dropped
// op leaves its destination holding uninitialized memory, which surfaces as a device loss
// frames later. Both graphs are covered, since they share one implementation.

#include "raytracingOptimizationService.h"

#include <catch2/catch_test_macros.hpp>

#include <vector>

namespace {

// Arbitrary but distinct keys. Command keys and object keys share one space in GITS, so the
// test keeps them far apart for legibility only.
constexpr uint64_t kCb = 0x100;
constexpr uint64_t kCb2 = 0x101;
constexpr uint64_t kMicromapA = 0x1000;
constexpr uint64_t kMicromapB = 0x1001;
constexpr uint64_t kMicromapC = 0x1002;
constexpr uint64_t kMicromapD = 0x1003;
constexpr uint64_t kBlasA = 0x2000;
constexpr uint64_t kBlasB = 0x2001;

using gits::vulkan::RaytracingOptimizationService;

// Build then compact, the shape this reduction exists for: an application builds into a
// scratch micromap, queries the compacted size, copies into a right-sized one and destroys the
// intermediate. Both ops must survive, in that order, linked source to destination.
TEST_CASE("Micromap compaction retains the build and copy in order",
          "[Vulkan][subcapture][chainReduction]") {
  RaytracingOptimizationService svc;
  svc.RecordMicromapBuild(kCb, /*commandKey=*/1, kMicromapA);
  svc.RecordMicromapCopy(kCb, /*commandKey=*/2, kMicromapB, kMicromapA,
                         VK_COPY_MICROMAP_MODE_COMPACT_EXT);
  svc.OnQueueSubmit(kCb);

  svc.Optimize({});
  svc.OptimizeMicromaps({kMicromapB}, {});

  const auto& chain = svc.GetOptimizedMicromapCommands();
  UNSCOPED_INFO("compaction: both ops retained");
  REQUIRE(chain.size() == 2);
  UNSCOPED_INFO("compaction: the root build replays first");
  CHECK((chain[0].CommandKey == 1 && !chain[0].IsCopy && chain[0].DstMicromapKey == kMicromapA));
  UNSCOPED_INFO("compaction: the root build has no source");
  CHECK(chain[0].SourceCommandKey == 0);
  UNSCOPED_INFO("compaction: the copy replays second");
  CHECK((chain[1].CommandKey == 2 && chain[1].IsCopy && chain[1].DstMicromapKey == kMicromapB));
  UNSCOPED_INFO("compaction: the copy is linked to the build that produced its source");
  CHECK((chain[1].SrcMicromapKey == kMicromapA && chain[1].SourceCommandKey == 1));
  UNSCOPED_INFO("compaction: the copy mode round-trips through the untyped graph");
  CHECK(chain[1].CopyMode == VK_COPY_MICROMAP_MODE_COMPACT_EXT);
  UNSCOPED_INFO("compaction: no overwrite conflict");
  CHECK(svc.GetMicromapOverwriteConflicts().empty());
}

// A chain no consumer references costs restore time and can fail on its own, so it must be
// pruned even though its ops are perfectly well formed.
TEST_CASE("Unused micromap chains are pruned", "[Vulkan][subcapture][chainReduction]") {
  RaytracingOptimizationService svc;
  svc.RecordMicromapBuild(kCb, 1, kMicromapA);
  svc.RecordMicromapCopy(kCb, 2, kMicromapB, kMicromapA, VK_COPY_MICROMAP_MODE_COMPACT_EXT);
  svc.RecordMicromapBuild(kCb, 3, kMicromapC);
  svc.RecordMicromapCopy(kCb, 4, kMicromapD, kMicromapC, VK_COPY_MICROMAP_MODE_COMPACT_EXT);
  svc.OnQueueSubmit(kCb);

  svc.Optimize({});
  svc.OptimizeMicromaps({kMicromapB}, {});

  const auto& chain = svc.GetOptimizedMicromapCommands();
  UNSCOPED_INFO("pruning: only the used chain survives");
  CHECK(chain.size() == 2);
  for (const auto& op : chain) {
    UNSCOPED_INFO("pruning: no op of the unreferenced chain is retained");
    CHECK((op.DstMicromapKey != kMicromapC && op.DstMicromapKey != kMicromapD));
  }
}

// A rebuild of the same micromap supersedes the earlier one, which is what makes "the last op
// wins" the whole description of a micromap nothing copies.
TEST_CASE("Rebuilding a micromap supersedes its previous build",
          "[Vulkan][subcapture][chainReduction]") {
  RaytracingOptimizationService svc;
  svc.RecordMicromapBuild(kCb, 1, kMicromapA);
  svc.RecordMicromapBuild(kCb, 2, kMicromapA);
  svc.OnQueueSubmit(kCb);

  svc.Optimize({});
  svc.OptimizeMicromaps({kMicromapA}, {});

  const auto& chain = svc.GetOptimizedMicromapCommands();
  UNSCOPED_INFO("supersede: only the last build is retained");
  REQUIRE(chain.size() == 1);
  UNSCOPED_INFO("supersede: the retained build is the later one");
  CHECK(chain[0].CommandKey == 2);
}

// The gap this detection exists for: a retained acceleration structure build read one content
// of a micromap and a later op overwrote it. The restore can only reproduce the final content,
// so replaying that build would rebuild the structure over the wrong opacity data.
TEST_CASE("Overwriting a micromap after a retained build reports a conflict",
          "[Vulkan][subcapture][chainReduction]") {
  RaytracingOptimizationService svc;
  svc.RecordMicromapBuild(kCb, /*commandKey=*/1, kMicromapA);
  svc.RecordAsBuildMicromapReads(kCb, /*commandKey=*/10, {kMicromapA});
  svc.RecordMicromapBuild(kCb, /*commandKey=*/2, kMicromapA);
  svc.OnQueueSubmit(kCb);

  svc.Optimize({});
  svc.OptimizeMicromaps({kMicromapA}, {10});

  const auto& conflicts = svc.GetMicromapOverwriteConflicts();
  UNSCOPED_INFO("overwrite: the conflict is reported exactly once");
  REQUIRE(conflicts.size() == 1);
  UNSCOPED_INFO("overwrite: names the micromap");
  CHECK(conflicts[0].MicromapKey == kMicromapA);
  UNSCOPED_INFO("overwrite: names the content the build read");
  CHECK(conflicts[0].ConsumedCommandKey == 1);
  UNSCOPED_INFO("overwrite: names the consuming build");
  CHECK(conflicts[0].AsBuildCommandKey == 10);
  UNSCOPED_INFO("overwrite: names the op that overwrote it");
  CHECK(conflicts[0].OverwritingCommandKey == 2);
}

// The same sequence without the overwrite, and with the overwrite but an unretained consumer:
// neither is a conflict, and reporting them would refuse streams that restore correctly.
TEST_CASE("Micromap reads without a conflicting overwrite are accepted",
          "[Vulkan][subcapture][chainReduction]") {
  {
    RaytracingOptimizationService svc;
    svc.RecordMicromapBuild(kCb, 1, kMicromapA);
    svc.RecordAsBuildMicromapReads(kCb, 10, {kMicromapA});
    svc.OnQueueSubmit(kCb);
    svc.Optimize({});
    svc.OptimizeMicromaps({kMicromapA}, {10});
    UNSCOPED_INFO("overwrite: reading the final content is not a conflict");
    CHECK(svc.GetMicromapOverwriteConflicts().empty());
  }
  {
    RaytracingOptimizationService svc;
    svc.RecordMicromapBuild(kCb, 1, kMicromapA);
    svc.RecordAsBuildMicromapReads(kCb, 10, {kMicromapA});
    svc.RecordMicromapBuild(kCb, 2, kMicromapA);
    svc.OnQueueSubmit(kCb);
    svc.Optimize({});
    // Command 10 is not in the retained set, so that build is never replayed.
    svc.OptimizeMicromaps({kMicromapA}, {});
    UNSCOPED_INFO("overwrite: an unretained consuming build is not a conflict");
    CHECK(svc.GetMicromapOverwriteConflicts().empty());
  }
  {
    // A compaction reads the micromap without overwriting it, so the source's own content is
    // still the one the restore reproduces.
    RaytracingOptimizationService svc;
    svc.RecordMicromapBuild(kCb, 1, kMicromapA);
    svc.RecordAsBuildMicromapReads(kCb, 10, {kMicromapA});
    svc.RecordMicromapCopy(kCb, 2, kMicromapB, kMicromapA, VK_COPY_MICROMAP_MODE_COMPACT_EXT);
    svc.OnQueueSubmit(kCb);
    svc.Optimize({});
    svc.OptimizeMicromaps({kMicromapA, kMicromapB}, {10});
    UNSCOPED_INFO("overwrite: compacting out of a micromap does not overwrite it");
    CHECK(svc.GetMicromapOverwriteConflicts().empty());
  }
}

// Ops are staged per command buffer and only enter the graph at submit, so execution order
// follows the submits - not the order the command buffers were recorded in.
TEST_CASE("Submit order determines the micromap chain", "[Vulkan][subcapture][chainReduction]") {
  RaytracingOptimizationService svc;
  // Recorded second-command-buffer-first, submitted the other way round.
  svc.RecordMicromapCopy(kCb2, 2, kMicromapB, kMicromapA, VK_COPY_MICROMAP_MODE_COMPACT_EXT);
  svc.RecordMicromapBuild(kCb, 1, kMicromapA);
  svc.OnQueueSubmit(kCb);
  svc.OnQueueSubmit(kCb2);

  svc.Optimize({});
  svc.OptimizeMicromaps({kMicromapB}, {});

  const auto& chain = svc.GetOptimizedMicromapCommands();
  UNSCOPED_INFO("submit order: both ops retained");
  REQUIRE(chain.size() == 2);
  UNSCOPED_INFO("submit order: the build submitted first replays first");
  CHECK((chain[0].CommandKey == 1 && chain[1].CommandKey == 2));
  UNSCOPED_INFO("submit order: the copy resolves the source the earlier submit produced");
  CHECK(chain[1].SourceCommandKey == 1);
}

// Regression guard for the shared graph: the acceleration structure reduction must behave
// exactly as it did when it owned the implementation. Updates collapse to
// {root build, last update}, copies never collapse.
TEST_CASE("Acceleration structure updates collapse to the root and last update",
          "[Vulkan][subcapture][chainReduction]") {
  RaytracingOptimizationService svc;
  svc.RecordBuild(kCb, /*commandKey=*/1, kBlasA, /*srcAsKey=*/0, /*isUpdate=*/false);
  svc.RecordBuild(kCb, 2, kBlasA, kBlasA, /*isUpdate=*/true);
  svc.RecordBuild(kCb, 3, kBlasA, kBlasA, /*isUpdate=*/true);
  svc.RecordBuild(kCb, 4, kBlasA, kBlasA, /*isUpdate=*/true);
  svc.OnQueueSubmit(kCb);

  svc.Optimize({kBlasA});

  const auto& chain = svc.GetOptimizedCommands();
  UNSCOPED_INFO("AS updates: a run collapses to root build plus last update");
  REQUIRE(chain.size() == 2);
  UNSCOPED_INFO("AS updates: the root build survives");
  CHECK(chain[0].CommandKey == 1);
  UNSCOPED_INFO("AS updates: the last update survives");
  CHECK(chain[1].CommandKey == 4);
  UNSCOPED_INFO("AS updates: the last update is repointed at the root build");
  CHECK(chain[1].SourceCommandKey == 1);
}

TEST_CASE("Acceleration structure compaction retains the build and copy",
          "[Vulkan][subcapture][chainReduction]") {
  RaytracingOptimizationService svc;
  svc.RecordBuild(kCb, 1, kBlasA, 0, false);
  svc.RecordCopy(kCb, 2, kBlasB, kBlasA, VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR);
  svc.OnQueueSubmit(kCb);

  svc.Optimize({kBlasB});

  const auto& chain = svc.GetOptimizedCommands();
  UNSCOPED_INFO("AS compaction: both ops retained");
  REQUIRE(chain.size() == 2);
  UNSCOPED_INFO("AS compaction: the copy is linked to its source's build");
  CHECK((chain[1].IsCopy && chain[1].SrcAsKey == kBlasA && chain[1].SourceCommandKey == 1));
  UNSCOPED_INFO("AS compaction: the copy mode round-trips through the untyped graph");
  CHECK(chain[1].CopyMode == VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR);
}

// A secondary command buffer's ops belong to the primary that executes it, so they must flush
// when the primary is submitted - the secondary is never submitted itself.
TEST_CASE("Secondary commands enter the chain with the primary submission",
          "[Vulkan][subcapture][chainReduction]") {
  RaytracingOptimizationService svc;
  svc.RecordMicromapBuild(kCb2, 1, kMicromapA);
  svc.MergeSecondary(kCb, kCb2);
  svc.OnQueueSubmit(kCb);

  svc.Optimize({});
  svc.OptimizeMicromaps({kMicromapA}, {});

  UNSCOPED_INFO("secondary: a merged op flushes with the primary");
  CHECK(svc.GetOptimizedMicromapCommands().size() == 1);
}

// The two graphs must not see each other's ops even though object keys share one space.
TEST_CASE("Micromap and acceleration structure graphs stay independent",
          "[Vulkan][subcapture][chainReduction]") {
  RaytracingOptimizationService svc;
  svc.RecordBuild(kCb, 1, kBlasA, 0, false);
  svc.RecordMicromapBuild(kCb, 2, kMicromapA);
  svc.OnQueueSubmit(kCb);

  svc.Optimize({kBlasA});
  svc.OptimizeMicromaps({kMicromapA}, {});

  UNSCOPED_INFO("independence: the AS graph holds only its op");
  REQUIRE(svc.GetOptimizedCommands().size() == 1);
  UNSCOPED_INFO("independence: the micromap graph holds only its op");
  REQUIRE(svc.GetOptimizedMicromapCommands().size() == 1);
  UNSCOPED_INFO("independence: AS op identity");
  CHECK(svc.GetOptimizedCommands()[0].CommandKey == 1);
  UNSCOPED_INFO("independence: micromap op identity");
  CHECK(svc.GetOptimizedMicromapCommands()[0].CommandKey == 2);
}

} // namespace

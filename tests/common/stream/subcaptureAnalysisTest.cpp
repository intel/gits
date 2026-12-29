// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Host-only tests for the analysis files a recording pass can use. The APIs of a stream decide
// on them together, so an API accepting a file another API rejects records a subcapture without
// the other API.

#include "subcaptureSession.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

using gits::stream::SubcaptureSession;

std::string WriteFile(const std::filesystem::path& dir,
                      const char* name,
                      const std::string& contents) {
  const std::filesystem::path path = dir / name;
  std::ofstream(path) << contents;
  return path.string();
}

} // namespace

TEST_CASE("Only complete and compatible analysis files can be reused",
          "[common][subcaptureAnalysis]") {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "gits_subcapture_analysis_test";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);

  const std::string missing = (dir / "missing.yml").string();
  UNSCOPED_INFO("missing file, unoptimized");
  CHECK(!SubcaptureSession::IsAnalysisUsable(missing, false));
  UNSCOPED_INFO("missing file, optimized");
  CHECK(!SubcaptureSession::IsAnalysisUsable(missing, true));

  const std::string incomplete = WriteFile(dir, "incomplete.yml", "Objects: [1, 2]\n");
  UNSCOPED_INFO("incomplete file");
  CHECK(!SubcaptureSession::IsAnalysisUsable(incomplete, false));

  const std::string interrupted =
      WriteFile(dir, "interrupted.yml", "Objects: [1, 2]\nComplete: false\n");
  UNSCOPED_INFO("interrupted analysis");
  CHECK(!SubcaptureSession::IsAnalysisUsable(interrupted, false));

  const std::string corrupt = WriteFile(dir, "corrupt.yml", "Complete: [\n");
  UNSCOPED_INFO("corrupt file");
  CHECK(!SubcaptureSession::IsAnalysisUsable(corrupt, false));

  const std::string full = WriteFile(dir, "full.yml", "Objects: [1, 2]\nComplete: true\n");
  UNSCOPED_INFO("full analysis, unoptimized");
  CHECK(SubcaptureSession::IsAnalysisUsable(full, false));
  UNSCOPED_INFO("full analysis, optimized");
  CHECK(SubcaptureSession::IsAnalysisUsable(full, true));

  const std::string optimized = WriteFile(dir, "optimized.yml", "Optimize: true\nComplete: true\n");
  UNSCOPED_INFO("optimized analysis, unoptimized");
  CHECK(SubcaptureSession::IsAnalysisUsable(optimized, false));
  UNSCOPED_INFO("optimized analysis, optimized");
  CHECK(SubcaptureSession::IsAnalysisUsable(optimized, true));

  const std::string unoptimized =
      WriteFile(dir, "unoptimized.yml", "Optimize: false\nComplete: true\n");
  UNSCOPED_INFO("unoptimized analysis, unoptimized");
  CHECK(SubcaptureSession::IsAnalysisUsable(unoptimized, false));
  UNSCOPED_INFO("unoptimized analysis, optimized");
  CHECK(!SubcaptureSession::IsAnalysisUsable(unoptimized, true));

  UNSCOPED_INFO("a range from the first launch");
  CHECK(SubcaptureSession::FramesOfLaunches("1") == "1");
  UNSCOPED_INFO("a range from launch 01");
  CHECK(SubcaptureSession::FramesOfLaunches("01-3") == "1");
  UNSCOPED_INFO("a range from launch 10");
  CHECK(SubcaptureSession::FramesOfLaunches("10") == "2");
  UNSCOPED_INFO("a range from launch 2");
  CHECK(SubcaptureSession::FramesOfLaunches("2-5") == "2");

  std::filesystem::remove_all(dir);
}

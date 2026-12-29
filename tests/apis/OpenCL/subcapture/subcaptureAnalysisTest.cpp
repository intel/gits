// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "subcaptureAnalysis.h"
#include "subcaptureSession.h"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace gits::opencl {

namespace {

void TestFileName() {
  UNSCOPED_INFO("the analysis file is named after the stream directory and the launches");
  CHECK(SubcaptureAnalysis::FileName("C:/streams/app", "3-5") == "app_launches-3-5_analysis.yml");
}

void TestWriteAndRead(const std::filesystem::path& dir) {
  const std::string fileName = (dir / "written_analysis.yml").string();
  SubcaptureAnalysis analysis;
  analysis.Used = {7, 3, 12};
  analysis.Imported = {stream::MakeObjectId(stream::OpenGLObjectKind::Texture, 9),
                       stream::MakeObjectId(stream::OpenGLObjectKind::Buffer, 42)};
  analysis.Write(fileName, "launches-2-4");
  UNSCOPED_INFO("a written analysis suits an optimized recording pass");
  CHECK(stream::SubcaptureSession::IsAnalysisUsable(fileName, true));
  const SubcaptureAnalysis read = SubcaptureAnalysis::Read(fileName, "launches-2-4");
  UNSCOPED_INFO("a written analysis has the objects it was given");
  CHECK(read.Used == analysis.Used);
  UNSCOPED_INFO("a written analysis has the objects of other APIs the range imports");
  CHECK(read.Imported == analysis.Imported);
  UNSCOPED_INFO("an analysis of other launches is not used");
  CHECK_THROWS_AS(SubcaptureAnalysis::Read(fileName, "launches-2-5"), std::runtime_error);
  UNSCOPED_INFO("an analysis of launches is not one of frames");
  CHECK_THROWS_AS(SubcaptureAnalysis::Read(fileName, "frames-2-4"), std::runtime_error);

  SubcaptureAnalysis none;
  none.Write(fileName, "frames-3");
  const SubcaptureAnalysis readNone = SubcaptureAnalysis::Read(fileName, "frames-3");
  UNSCOPED_INFO("an analysis without objects is read without any");
  CHECK((readNone.Used.empty() && readNone.Imported.empty()));
}

void TestWithoutImported(const std::filesystem::path& dir) {
  const std::string fileName = (dir / "without_imported_analysis.yml").string();
  {
    std::ofstream out(fileName);
    out << "Optimize: true\nRange: frames-2-4\nUsed: [3, 7]\nComplete: true\n";
  }
  UNSCOPED_INFO("an analysis without the objects of other APIs is not read");
  CHECK_THROWS_AS(SubcaptureAnalysis::Read(fileName, "frames-2-4"), std::runtime_error);

  {
    std::ofstream out(fileName);
    out << "Optimize: true\nRange: frames-2-4\nUsed: []\nImported: [{Api: 7, Kind: 3}]\n"
           "Complete: true\n";
  }
  UNSCOPED_INFO("an imported object without a key is not read");
  CHECK_THROWS_AS(SubcaptureAnalysis::Read(fileName, "frames-2-4"), std::runtime_error);
}

void TestIncomplete(const std::filesystem::path& dir) {
  const std::string fileName = (dir / "incomplete_analysis.yml").string();
  {
    std::ofstream out(fileName);
    out << "Optimize: true\nRange: launches-2-4\nUsed: [3, 7]\n";
  }
  UNSCOPED_INFO("an analysis without Complete is not usable");
  CHECK(!stream::SubcaptureSession::IsAnalysisUsable(fileName, true));
  UNSCOPED_INFO("an analysis without Complete is not read");
  CHECK_THROWS_AS(SubcaptureAnalysis::Read(fileName, "launches-2-4"), std::runtime_error);
}

TEST_CASE("OpenCL subcapture analysis: analysis files", "[OpenCL][subcaptureAnalysis]") {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "gits_opencl_subcapture_analysis_test";
  std::filesystem::create_directories(dir);
  SECTION("file name") {
    TestFileName();
  }
  SECTION("write and read") {
    TestWriteAndRead(dir);
  }
  SECTION("incomplete") {
    TestIncomplete(dir);
  }
  SECTION("without imported") {
    TestWithoutImported(dir);
  }
  std::filesystem::remove_all(dir);
}

} // namespace

} // namespace gits::opencl

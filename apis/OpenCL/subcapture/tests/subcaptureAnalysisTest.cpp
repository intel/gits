// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "subcaptureAnalysis.h"
#include "subcaptureSession.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace gits::opencl {

namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

bool Throws(const std::string& fileName, const std::string& launches) {
  try {
    SubcaptureAnalysis::Read(fileName, launches);
  } catch (const std::runtime_error&) {
    return true;
  }
  return false;
}

void TestFileName() {
  Check("the analysis file is named after the stream directory and the launches",
        SubcaptureAnalysis::FileName("C:/streams/app", "3-5") == "app_launches-3-5_analysis.yml");
}

void TestWriteAndRead(const std::filesystem::path& dir) {
  const std::string fileName = (dir / "written_analysis.yml").string();
  SubcaptureAnalysis analysis;
  analysis.Used = {7, 3, 12};
  analysis.Imported = {stream::MakeObjectId(stream::OpenGLObjectKind::Texture, 9),
                       stream::MakeObjectId(stream::OpenGLObjectKind::Buffer, 42)};
  analysis.Write(fileName, "launches-2-4");
  Check("a written analysis suits an optimized recording pass",
        stream::SubcaptureSession::IsAnalysisUsable(fileName, true));
  const SubcaptureAnalysis read = SubcaptureAnalysis::Read(fileName, "launches-2-4");
  Check("a written analysis has the objects it was given", read.Used == analysis.Used);
  Check("a written analysis has the objects of other APIs the range imports",
        read.Imported == analysis.Imported);
  Check("an analysis of other launches is not used", Throws(fileName, "launches-2-5"));
  Check("an analysis of launches is not one of frames", Throws(fileName, "frames-2-4"));

  SubcaptureAnalysis none;
  none.Write(fileName, "frames-3");
  const SubcaptureAnalysis readNone = SubcaptureAnalysis::Read(fileName, "frames-3");
  Check("an analysis without objects is read without any",
        readNone.Used.empty() && readNone.Imported.empty());
}

void TestWithoutImported(const std::filesystem::path& dir) {
  const std::string fileName = (dir / "without_imported_analysis.yml").string();
  {
    std::ofstream out(fileName);
    out << "Optimize: true\nRange: frames-2-4\nUsed: [3, 7]\nComplete: true\n";
  }
  Check("an analysis without the objects of other APIs is not read",
        Throws(fileName, "frames-2-4"));

  {
    std::ofstream out(fileName);
    out << "Optimize: true\nRange: frames-2-4\nUsed: []\nImported: [{Api: 7, Kind: 3}]\n"
           "Complete: true\n";
  }
  Check("an imported object without a key is not read", Throws(fileName, "frames-2-4"));
}

void TestIncomplete(const std::filesystem::path& dir) {
  const std::string fileName = (dir / "incomplete_analysis.yml").string();
  {
    std::ofstream out(fileName);
    out << "Optimize: true\nRange: launches-2-4\nUsed: [3, 7]\n";
  }
  Check("an analysis without Complete is not usable",
        !stream::SubcaptureSession::IsAnalysisUsable(fileName, true));
  Check("an analysis without Complete is not read", Throws(fileName, "launches-2-4"));
}

} // namespace

} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "gits_opencl_subcapture_analysis_test";
  std::filesystem::create_directories(dir);
  TestFileName();
  TestWriteAndRead(dir);
  TestIncomplete(dir);
  TestWithoutImported(dir);
  std::filesystem::remove_all(dir);
  if (g_Failures != 0) {
    std::cout << g_Failures << " subcapture analysis test(s) failed" << std::endl;
    return 1;
  }
  std::cout << "All subcapture analysis tests passed" << std::endl;
  return 0;
}

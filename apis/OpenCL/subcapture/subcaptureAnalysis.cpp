// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "subcaptureAnalysis.h"

#include "yaml-cpp/yaml.h"

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace gits::opencl {

std::string SubcaptureAnalysis::FileName(const std::filesystem::path& streamDir,
                                         const std::string& launches) {
  return streamDir.filename().string() + "_launches-" + launches + "_analysis.yml";
}

void SubcaptureAnalysis::Write(const std::string& fileName, const std::string& launches) const {
  std::vector<GITSKey> used(Used.begin(), Used.end());
  std::sort(used.begin(), used.end());
  // Complete comes last, so that a file the analysis pass did not finish is not used.
  YAML::Emitter emitter;
  emitter << YAML::BeginMap;
  emitter << YAML::Key << "Optimize" << YAML::Value << true;
  emitter << YAML::Key << "Launches" << YAML::Value << launches;
  emitter << YAML::Key << "Used" << YAML::Value << YAML::Flow << used;
  emitter << YAML::Key << "Complete" << YAML::Value << true;
  emitter << YAML::EndMap;
  std::ofstream out(fileName);
  out << emitter.c_str() << "\n";
  if (!out) {
    throw std::runtime_error("Subcapture: the analysis file '" + fileName + "' cannot be written.");
  }
}

SubcaptureAnalysis SubcaptureAnalysis::Read(const std::string& fileName,
                                            const std::string& launches) {
  SubcaptureAnalysis analysis;
  try {
    const YAML::Node root = YAML::LoadFile(fileName);
    if (!root["Complete"] || !root["Complete"].as<bool>() || !root["Launches"] ||
        root["Launches"].as<std::string>() != launches || !root["Used"] ||
        !root["Used"].IsSequence()) {
      throw std::runtime_error("not a complete analysis of the launches " + launches);
    }
    for (const YAML::Node& key : root["Used"]) {
      analysis.Used.insert(key.as<GITSKey>());
    }
  } catch (const std::exception& error) {
    throw std::runtime_error("Subcapture: the analysis file '" + fileName + "' cannot be used: " +
                             error.what() + ". Remove it to run the analysis pass again.");
  }
  return analysis;
}

} // namespace gits::opencl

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

void SubcaptureAnalysis::Write(const std::string& fileName, const std::string& range) const {
  std::vector<GITSKey> used(Used.begin(), Used.end());
  std::sort(used.begin(), used.end());
  // Complete comes last, so that a file the analysis pass did not finish is not used.
  YAML::Emitter emitter;
  emitter << YAML::BeginMap;
  emitter << YAML::Key << "Optimize" << YAML::Value << true;
  emitter << YAML::Key << "Range" << YAML::Value << range;
  emitter << YAML::Key << "Used" << YAML::Value << YAML::Flow << used;
  emitter << YAML::Key << "Imported" << YAML::Value << YAML::Flow << YAML::BeginSeq;
  for (const stream::ObjectId& object : Imported) {
    emitter << YAML::BeginMap;
    emitter << YAML::Key << "Api" << YAML::Value << static_cast<uint32_t>(object.Api);
    emitter << YAML::Key << "Kind" << YAML::Value << object.Kind;
    emitter << YAML::Key << "Key" << YAML::Value << object.Key;
    emitter << YAML::EndMap;
  }
  emitter << YAML::EndSeq;
  emitter << YAML::Key << "Complete" << YAML::Value << true;
  emitter << YAML::EndMap;
  std::ofstream out(fileName);
  out << emitter.c_str() << "\n";
  if (!out) {
    throw std::runtime_error("Subcapture: the analysis file '" + fileName + "' cannot be written.");
  }
}

SubcaptureAnalysis SubcaptureAnalysis::Read(const std::string& fileName, const std::string& range) {
  SubcaptureAnalysis analysis;
  try {
    const YAML::Node root = YAML::LoadFile(fileName);
    if (!root["Complete"] || !root["Complete"].as<bool>() || !root["Range"] ||
        root["Range"].as<std::string>() != range || !root["Used"] || !root["Used"].IsSequence() ||
        !root["Imported"] || !root["Imported"].IsSequence()) {
      throw std::runtime_error("not a complete analysis of " + range);
    }
    for (const YAML::Node& key : root["Used"]) {
      analysis.Used.insert(key.as<GITSKey>());
    }
    for (const YAML::Node& object : root["Imported"]) {
      if (!object["Api"] || !object["Kind"] || !object["Key"] ||
          object["Key"].as<uint64_t>() == 0) {
        throw std::runtime_error("an imported object without its API, kind or key");
      }
      analysis.Imported.insert(
          {static_cast<stream::StreamHeader::Api>(object["Api"].as<uint32_t>()),
           object["Kind"].as<uint32_t>(), object["Key"].as<uint64_t>()});
    }
  } catch (const std::exception& error) {
    throw std::runtime_error("Subcapture: the analysis file '" + fileName + "' cannot be used: " +
                             error.what() + ". Remove it to run the analysis pass again.");
  }
  return analysis;
}

} // namespace gits::opencl

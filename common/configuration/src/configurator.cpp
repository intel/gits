// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "configurator.h"

#include <filesystem>
#include <yaml-cpp/yaml.h>
#include <iostream>
#include <fstream>
#include <regex>
#include <tuple>

#include "configurationAuto.h"
#include "configurationYAMLAuto.h"
#include "configUtils.h"
#include "gits.h"
#include "tools.h"
#include "exception.h"
#include "diagnostic.h"
#include "log.h"

namespace {
bool g_configurationValid = false;
}

namespace gits {
Configurator::Configurator() : configuration(g_configurationValid) {}

bool Configurator::ConfigurationValid() {
  return g_configurationValid;
}

void Configurator::PrepareSubcapturePath() {
  auto& cfg = GetMutable();
  std::string preparedPath = cfg.common.player.subcapturePath.string();

  //handle special names in subcapture path:
  //  %f% - original filename
  //  %r% - frames range, or the OpenCL launch range of a stream without frames
  const std::string filenamePlaceholder = "%f%";
  std::string::size_type filenamePos = preparedPath.find(filenamePlaceholder);
  if (filenamePos != std::string::npos) {
    std::stringstream str;
    str << cfg.common.player.streamDir.filename().string();
    std::string left = preparedPath.substr(0, filenamePos);
    std::string right = preparedPath.substr(filenamePos + filenamePlaceholder.size());
    preparedPath = left + str.str() + right;
  }

  const std::string rangePlaceholder = "%r%";
  std::string::size_type rangePos = preparedPath.find(rangePlaceholder);
  if (rangePos != std::string::npos) {
    // All APIs now share Common.Player.Subcapture, so resolve %r% from the
    // common frames range.
    std::stringstream str;
    const auto& subcapture = cfg.common.player.subcapture;
    if (subcapture.frames.empty() && !subcapture.opencl.launches.empty()) {
      str << "launches-" << subcapture.opencl.launches;
    } else if (subcapture.frames.empty() && !subcapture.levelZero.launches.empty()) {
      str << "launches-" << subcapture.levelZero.launches;
    } else {
      str << "frames-" << subcapture.frames;
    }
    std::string left = preparedPath.substr(0, rangePos);
    std::string right = preparedPath.substr(rangePos + rangePlaceholder.size());
    preparedPath = left + str.str() + right;
  }

  cfg.common.player.subcapturePath = preparedPath;
}

Configurator& Configurator::Instance() {
  static Configurator instance;
  return instance;
}

void Configurator::Lock() {
  m_configurationLocked = true;
}

const Configuration& Configurator::Get() {
  return Instance().configuration;
}

Configuration& Configurator::GetMutable() {
  Configurator& inst = Instance();
  GITS_ASSERT(!inst.m_configurationLocked, "Configurator::GetMutable() called after Lock()");
  return inst.configuration;
}

void Configurator::UpdateFromEnvironment() {
  Configurator& inst = Instance();
  GITS_ASSERT(!inst.m_configurationLocked,
              "Configurator::UpdateFromEnvironment() called after Lock()");
  inst.configuration.updateFromEnvironment();
  inst.configuration.CheckLegacyEnvironmentPaths();
}

void Configurator::DeriveData() {
  GITS_ASSERT(!m_configurationLocked, "Configurator::DeriveData() called after Lock()");
  configuration.DeriveData(configuration);
}

bool Configurator::LoadInto(const YAML::Node& node, Configuration* configObj) {
  try {
    if (YAML::convert<Configuration>::decode(node, *configObj)) {
      CheckLegacyPaths(node, *configObj);
      return true;
    } else {
      LOG_ERROR << "Failed to decode YAML to Configuration" << std::endl;
      return false;
    }
  } catch (const YAML::ParserException& e) {
    LOG_ERROR << "YAML Parser Exception: " << e.what() << std::endl;
    LOG_ERROR << "Structural inconsistency: please check the syntax and indentation at the "
                 "specified location."
              << std::endl;
    return false;
  } catch (const YAML::BadConversion& e) {
    LOG_ERROR << "YAML Bad Conversion Exception: " << e.what() << std::endl;
    LOG_ERROR << "Ensure the data types in the YAML file match the expected types in the "
                 "Configuration class."
              << std::endl;
    return false;
  } catch (const YAML::Exception& e) {
    LOG_ERROR << "YAML Exception: " << e.what() << std::endl;
    return false;
  }
}

bool Configurator::LoadInto(const std::string& config, Configuration* configObj) {
  try {
    const YAML::Node node = YAML::Load(config);
    return LoadInto(node, configObj);
  } catch (const YAML::ParserException& e) {
    LOG_ERROR << "YAML Parser Exception: " << e.what() << std::endl;
    LOG_ERROR << "Structural inconsistency: please check the syntax and indentation at the "
                 "specified location."
              << std::endl;
    return false;
  } catch (const YAML::BadConversion& e) {
    LOG_ERROR << "YAML Bad Conversion Exception: " << e.what() << std::endl;
    LOG_ERROR << "Ensure the data types in the YAML file match the expected types in the "
                 "Configuration class."
              << std::endl;
    return false;
  } catch (const YAML::Exception& e) {
    LOG_ERROR << "YAML Exception: " << e.what() << std::endl;
    return false;
  }
}

bool Configurator::LoadInto(const std::filesystem::path& filepath, Configuration* configObj) {
  std::ifstream fin(filepath);
  if (!fin) {
    LOG_ERROR << "Failed to open file: " << filepath << std::endl;
    return false;
  }

  try {
    configObj->configFilePath = filepath.string();
    YAML::Node node = YAML::Load(fin);
    return LoadInto(node, configObj);
  } catch (const YAML::ParserException& e) {
    LOG_ERROR << "YAML Parser Exception: " << e.what() << std::endl;
    LOG_ERROR << "Structural inconsistency: please check the syntax and indentation at the "
                 "specified location."
              << std::endl;
    return false;
  } catch (const YAML::BadConversion& e) {
    LOG_ERROR << "YAML Bad Conversion Exception: " << e.what() << std::endl;
    LOG_ERROR << "Ensure the data types in the YAML file match the expected types in the "
                 "Configuration class."
              << std::endl;
    return false;
  } catch (const YAML::Exception& e) {
    LOG_ERROR << "YAML Exception: " << e.what() << std::endl;
    return false;
  }
}

bool Configurator::Load(const std::filesystem::path& filepath) {
  GITS_ASSERT(!m_configurationLocked, "Configurator::Load() called after Lock()");
  return LoadInto(filepath, &configuration);
}

bool Configurator::Load(const std::string& config) {
  GITS_ASSERT(!m_configurationLocked, "Configurator::Load() called after Lock()");
  return LoadInto(config, &configuration);
}

std::optional<std::string> Configurator::Validate(const std::string& config) {
  GITS_ASSERT(!m_configurationLocked, "Configurator::Validate() called after Lock()");
  bool result = false;
  try {
    const YAML::Node node = YAML::Load(config);
    if (YAML::convert<Configuration>::decode(node, configuration)) {
      CheckLegacyPaths(node, configuration);
      result = true;
    }
  } catch (const YAML::ParserException& e) {
    return "YAML Parser Exception: " + std::string(e.what());
  } catch (const YAML::BadConversion& e) {
    return "YAML Bad Conversion Exception: " + std::string(e.what());
  } catch (const YAML::Exception& e) {
    return "YAML Exception: " + std::string(e.what());
  } catch (...) {
  }
  if (!result) {
    return "Failed to decode YAML to Configuration";
  }
  return std::nullopt; // No errors, configuration is valid
}

bool Configurator::Save(const std::filesystem::path& filepath, const Configuration& config) {
  try {
    YAML::Node node = YAML::convert<Configuration>::encode(config);
    std::ofstream fout(filepath);
    if (!fout) {
      LOG_ERROR << "Failed to open file for writing: " << filepath << std::endl;
      return false;
    }
    fout << node;
    fout.close();
    return true;
  } catch (const std::exception& e) {
    LOG_ERROR << "Exception during save: " << e.what() << std::endl;
    return false;
  }
}

bool Configurator::Emit(YAML::Emitter& out,
                        const Configuration& config,
                        bool annotate,
                        std::optional<YAML::Node> overrides) {
  try {
    YAML::convert<Configuration>::emit(out, config, annotate, std::move(overrides));
    if (!out.good()) {
      LOG_ERROR << "Error when emitting configuration: " << out.GetLastError();
      return false;
    }
    return true;
  } catch (const std::exception& e) {
    LOG_ERROR << "Exception when emitting configuration: " << e.what();
    return false;
  }
}

std::optional<bool> Configurator::ApplyOverrides(const std::filesystem::path& filepath,
                                                 const std::string& processName) {
  GITS_ASSERT(!m_configurationLocked, "Configurator::ApplyOverrides() called after Lock()");
  std::ifstream fin(filepath);
  if (!fin) {
    LOG_ERROR << "Failed to open file: " << filepath << std::endl;
    return false;
  }

  try {
    YAML::Node node = YAML::Load(fin);
    if (!node["Overrides"]) {
      return std::nullopt;
    }

    if (node["Overrides"].IsSequence()) {
      // New Overrides format
      for (const auto& ovr : node["Overrides"]) {
        if (ovr["Executable"] && ovr["Executable"].as<std::string>() == processName) {
          if (ovr["Config"]) {
            if (YAML::convert<Configuration>::decode(ovr["Config"], configuration)) {
              return true;
            } else {
              LOG_ERROR << "Failed to decode YAML to Configuration" << std::endl;
              return false;
            }
          } else {
            LOG_ERROR << "The Config field is missing in overrides for process: " << processName;
            return false;
          }
        }
      }
    } else {
      // Old Overrides format
      if (node["Overrides"][processName]) {
        if (YAML::convert<Configuration>::decode(node["Overrides"][processName], configuration)) {
          return true;
        } else {
          LOG_ERROR << "Failed to decode YAML to Configuration" << std::endl;
          return false;
        }
      }
    }
  } catch (const YAML::Exception& e) {
    LOG_ERROR << "YAML Exception reading overrides: " << e.what() << std::endl;
    return false;
  } catch (const std::exception& e) {
    LOG_ERROR << "Exception reading overrides: " << e.what() << std::endl;
    return false;
  }
  return std::nullopt;
}

void Configurator::ClearChangedFieldsVector() {
  // delete all entries in changedFields map
  // create an empty map with vectors
  changedFields.clear();
  for (auto source : ConfigEntry::SOURCES) {
    changedFields[source] = std::vector<ConfigEntry>();
  }
}

void Configurator::AddChangedField(const std::string& path,
                                   const std::string& value,
                                   const std::string& defaultValue,
                                   const ConfigEntry::Source source,
                                   const std::string& legacyPath) {
  changedFields[source].emplace_back(ConfigEntry{path, value, defaultValue, source, legacyPath});
}

void Configurator::LogChangedFields() {
  auto isAnyEmpty =
      std::any_of(ConfigEntry::SOURCES, std::end(ConfigEntry::SOURCES),
                  [this](const auto& source) { return !changedFields[source].empty(); });
  if (!isAnyEmpty) {
    return;
  }
  LOG_INFO << "The following config values are changed from default:";
  for (const auto& source : ConfigEntry::SOURCES) {
    if (changedFields[source].empty()) {
      continue;
    }
    LOG_INFO << "-- Set via " << ConfigEntry::toString(source) << ":";
    for (const auto& entry : changedFields[source]) {
      if (!entry.LegacyPath.empty()) {
        LOG_INFO << "--" << entry.Path << "=\"" << entry.Value << "\""
                 << " (set using deprecated path: " << entry.LegacyPath << ")";
      } else {
        LOG_INFO << "--" << entry.Path << "=\"" << entry.Value << "\"";
      }
    }
  }
}

void Configurator::LogUnspportedConfigUsage(const ApiBool& api) {
  auto isAnyEmpty =
      std::any_of(ConfigEntry::SOURCES, std::end(ConfigEntry::SOURCES),
                  [this](const auto& source) { return !changedFields[source].empty(); });
  if (!isAnyEmpty) {
    return;
  }
  std::vector<std::tuple<std::string, std::string, ConfigEntry::Source>> unsupportedEntries;
  for (const auto& source : ConfigEntry::SOURCES) {
    if (changedFields[source].empty()) {
      continue;
    }
    for (const auto& entry : changedFields[source]) {
      if (!IsConfigOptionSupportedByAPI(api, entry.Path)) {
        unsupportedEntries.emplace_back(entry.Path, entry.Value, source);
      }
    }
  }
  if (!unsupportedEntries.empty()) {
    LOG_WARNING
        << "The following config values are not supported by the current API and will be ignored:";
    for (const auto& tuple : unsupportedEntries) {
      const auto& [path, value, source] = tuple;
      LOG_WARNING << "--" << path << "=\"" << value << "\""
                  << " (set via " << ConfigEntry::toString(source) << ")";
    }
  }
}

} // namespace gits

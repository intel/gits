// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "rtsr/ui/rtsrRunContext.h"
#include "baseContext.h"
#include "metaDataActions.h"

#include <array>

namespace gits::gui {

namespace {

using Json = nlohmann::ordered_json;

// One value taken over from the recorder's diagnostics. Anything not listed
// here stays out of the run context.
struct EnvironmentField {
  // Null for a value that is not part of a group.
  const char* Group;
  const char* Name;
  // Keys from the root of the diagnostics, null-terminated.
  std::array<const char*, 4> Keys;
};

constexpr EnvironmentField ENVIRONMENT_FIELDS[] = {
    {"gpu", "name", {"os_specific", "Win32_VideoController", "Name"}},
    {"gpu", "videoProcessor", {"os_specific", "Win32_VideoController", "VideoProcessor"}},
    {"gpu", "driverVersion", {"os_specific", "Win32_VideoController", "DriverVersion"}},
    {"gpu", "driverDate", {"os_specific", "Win32_VideoController", "DriverDate"}},
    {"gpu", "adapterRam", {"os_specific", "Win32_VideoController", "AdapterRAM"}},
    {"cpu", "name", {"os_specific", "Win32_Processor", "Name"}},
    {"cpu", "cores", {"os_specific", "Win32_Processor", "NumberOfCores"}},
    {"cpu", "logicalProcessors", {"os_specific", "Win32_Processor", "NumberOfLogicalProcessors"}},
    {"os", "caption", {"os_specific", "Win32_OperatingSystem", "Caption"}},
    {"os", "version", {"os_specific", "Win32_OperatingSystem", "Version"}},
    {"os", "build", {"os_specific", "Win32_OperatingSystem", "BuildNumber"}},
    {"os", "architecture", {"os_specific", "Win32_OperatingSystem", "OSArchitecture"}},
    {nullptr, "screenResolution", {"screen", "resolution"}},
    {nullptr, "application", {"original_app", "name"}},
    {nullptr, "recorderGitsVersion", {"gits", "version"}},
    {nullptr, "recorderArchitecture", {"gits", "arch"}},
};

// Null when the diagnostics hold none of the listed values, which is the case
// for a stream recorded without extended diagnostics.
Json CuratedEnvironment(const Json& diagnostics) {
  Json environment;
  for (const EnvironmentField& field : ENVIRONMENT_FIELDS) {
    const Json* node = &diagnostics;
    for (const char* key : field.Keys) {
      if (key == nullptr || node == nullptr) {
        break;
      }
      const auto child = node->is_object() ? node->find(key) : node->end();
      node = child != node->end() ? &*child : nullptr;
    }
    if (node == nullptr || !(node->is_number() || node->is_string()) ||
        (node->is_string() && node->get_ref<const std::string&>().empty())) {
      continue;
    }
    (field.Group != nullptr ? environment[field.Group] : environment)[field.Name] = *node;
  }
  return environment;
}

const char* StreamApiText(Api api) {
  switch (api) {
  case Api::DIRECTX:
    return "DirectX";
  case Api::VULKAN:
    return "Vulkan";
  case Api::OPENGL:
    return "OpenGL";
  default:
    return "Unknown";
  }
}

} // namespace

RtsrRunContext CaptureRunContext() {
  auto& context = BaseContext::GetBaseInstance();

  RtsrRunContext run;
  run.Action = context.SelectedAction;
  if (run.Action != GitsAction::PLAYBACK) {
    run.Source = context.GetPathSafe(Path::CAPTURE_TARGET, GitsAction::CAPTURE);
    return run;
  }
  run.Source = context.GetPathSafe(Path::INPUT_STREAM, GitsAction::PLAYBACK);

  // Read in place, field by field: a copy of the whole structure would share
  // its YAML node, and with it memory on Studio's heap.
  const STREAM_META_DATA& metaData = context.ConfigurationForAction(GitsAction::PLAYBACK).MetaData;
  if (!metaData.IsValid) {
    return run;
  }
  run.RecorderVersion = metaData.Version.ToString();
  run.StreamApi = StreamApiText(metaData.StreamApi);
  run.Compression = stringFrom<CompressionType>(metaData.Compression);
  run.Environment = CuratedEnvironment(metaData.RecorderDiags);
  return run;
}

} // namespace gits::gui

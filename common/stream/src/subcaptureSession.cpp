// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "subcaptureSession.h"

#include "commandId.h"
#include "configurator.h"
#include "log.h"

#include "yaml-cpp/yaml.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace gits {
namespace stream {

namespace {

class MarkerSerializer : public CommandSerializer {
public:
  explicit MarkerSerializer(CommonCommandId id) : m_Id(id) {}
  uint32_t Id() const override {
    return static_cast<uint32_t>(m_Id);
  }

private:
  CommonCommandId m_Id;
};

const char* ApiName(StreamHeader::Api api) {
  switch (api) {
  case StreamHeader::Api::API_OPENGL:
    return "opengl";
  case StreamHeader::Api::API_VULKAN:
    return "vulkan";
  case StreamHeader::Api::API_DIRECTX:
    return "directx";
  case StreamHeader::Api::API_OPENCL:
    return "opencl";
  case StreamHeader::Api::API_LEVELZERO:
    return "levelzero";
  default:
    return "unknown";
  }
}

} // namespace

SubcaptureSession& SubcaptureSession::Get() {
  static SubcaptureSession* session = new SubcaptureSession();
  return *session;
}

bool SubcaptureSession::IsShared() {
  return StreamHeader::Get().HasMultipleApis();
}

bool SubcaptureSession::IsLaunchRange() {
  return IsShared() && !Configurator::Get().common.player.subcapture.opencl.launches.empty();
}

std::string SubcaptureSession::Frames() {
  const auto& subcapture = Configurator::Get().common.player.subcapture;
  return IsLaunchRange() ? FramesOfLaunches(subcapture.opencl.launches) : subcapture.frames;
}

std::string SubcaptureSession::FramesOfLaunches(const std::string& launches) {
  // OpenCL refuses a text that is not a range of launches.
  const std::string first = launches.substr(0, launches.find('-'));
  const size_t digits = first.find_first_not_of('0');
  return digits != std::string::npos && first.substr(digits) == "1" ? "1" : "2";
}

std::string SubcaptureSession::AnalysisFileName(const std::filesystem::path& streamDir,
                                                const std::string& frames,
                                                StreamHeader::Api api) {
  std::string name = streamDir.filename().string();
  if (IsLaunchRange()) {
    name += "_launches-" + Configurator::Get().common.player.subcapture.opencl.launches;
  } else {
    name += "_frames-" + frames;
  }
  if (IsShared()) {
    name += std::string("_") + ApiName(api);
  }
  return name + "_analysis.yml";
}

std::vector<std::string> SubcaptureSession::AnalysisFileNames(
    const std::filesystem::path& streamDir, const std::string& frames) {
  std::vector<std::string> names;
  for (StreamHeader::Api api : StreamHeader::Get().GetApis()) {
    names.push_back(AnalysisFileName(streamDir, frames, api));
  }
  return names;
}

bool SubcaptureSession::IsAnalysisUsable(const std::string& fileName, bool optimize) {
  if (!std::filesystem::exists(fileName)) {
    return false;
  }
  try {
    const YAML::Node root = YAML::LoadFile(fileName);
    if (!root["Complete"] || !root["Complete"].as<bool>()) {
      return false;
    }
    // An unoptimized analysis leaves the restore-reducing sections empty, so an optimized run
    // must not use it. Files without the key were written by a full analysis.
    const bool optimized = !root["Optimize"] || root["Optimize"].as<bool>();
    return optimized || !optimize;
  } catch (...) {
    return false;
  }
}

bool SubcaptureSession::IsAnalysisDone(const std::filesystem::path& streamDir,
                                       const std::string& frames,
                                       bool optimize) {
  const std::vector<std::string> fileNames = AnalysisFileNames(streamDir, frames);
  return std::all_of(fileNames.begin(), fileNames.end(), [optimize](const std::string& fileName) {
    return IsAnalysisUsable(fileName, optimize);
  });
}

void SubcaptureSession::Open(const std::filesystem::path& path, CompressionType compressionType) {
  if (m_Writer || m_Closed) {
    return;
  }
  m_Path = path;
  m_Writer = std::make_unique<StreamWriter>(path, compressionType);
}

void SubcaptureSession::Record(const CommandSerializer& serializer) {
  if (m_Writer) {
    m_Writer->Record(serializer);
  }
}

bool SubcaptureSession::Close() {
  if (!m_Writer) {
    return false;
  }
  m_Writer->Close();
  m_Writer.reset();
  m_Closed = true;
  return true;
}

uint32_t SubcaptureSession::AddParticipant(Participant* participant,
                                           unsigned restoreOrder,
                                           uint32_t startFrame) {
  m_StartFrame = startFrame;
  const auto position = std::upper_bound(
      m_Participants.begin(), m_Participants.end(), restoreOrder,
      [](unsigned order, const Entry& entry) { return order < entry.RestoreOrder; });
  m_Participants.insert(position, {participant, restoreOrder});
  return m_CurrentFrame;
}

void SubcaptureSession::RemoveParticipant(Participant* participant) {
  std::erase_if(m_Participants,
                [participant](const Entry& entry) { return entry.Value == participant; });
}

void SubcaptureSession::EndFrame(StreamHeader::Api api) {
  if (IsLaunchRange() && api != StreamHeader::Api::API_OPENCL) {
    return;
  }
  if (m_FrameApi == StreamHeader::Api::API_NOT_SET) {
    m_FrameApi = api;
  } else if (api != m_FrameApi) {
    throw std::runtime_error("Subcapture of a stream in which more than one API ends frames is "
                             "not supported: the frames of the subcapture would not match the "
                             "stream.");
  }
  // A range starting at frame 1 needs no state restore.
  if (m_Writer && m_StartFrame > 1 && m_CurrentFrame + 1 == m_StartFrame) {
    for (const Entry& entry : m_Participants) {
      entry.Value->PrepareRestoreState();
    }
    LOG_INFO << "Subcapture: restoring the state of all APIs";
    Record(MarkerSerializer(CommonCommandId::ID_INIT_START));
    for (const Entry& entry : m_Participants) {
      entry.Value->RestoreState();
    }
    Record(MarkerSerializer(CommonCommandId::ID_INIT_END));
  }
  for (const Entry& entry : m_Participants) {
    entry.Value->EndFrame();
  }
  ++m_CurrentFrame;
}

void SubcaptureSession::AddExport(uint64_t exportKey, const ObjectId& owner) {
  m_Exports[exportKey] = owner;
}

void SubcaptureSession::RemoveExports(const ObjectId& owner) {
  std::erase_if(m_Exports, [&owner](const auto& entry) { return entry.second == owner; });
  std::erase_if(m_HandBackLayouts,
                [&owner](const auto& entry) { return entry.first.first == owner; });
}

bool SubcaptureSession::IsExportRestored(uint64_t exportKey) const {
  return m_Exports.contains(exportKey);
}

void SubcaptureSession::SetContentsNotRestored(const ObjectId& owner, std::string reason) {
  m_ContentsNotRestored[owner] = std::move(reason);
}

const std::string* SubcaptureSession::ContentsNotRestored(uint64_t exportKey) const {
  const auto owner = m_Exports.find(exportKey);
  if (owner == m_Exports.end()) {
    return nullptr;
  }
  const auto reason = m_ContentsNotRestored.find(owner->second);
  return reason != m_ContentsNotRestored.end() ? &reason->second : nullptr;
}

void SubcaptureSession::SetRestoredContents(const ObjectId& owner, RestoredContents contents) {
  m_RestoredContents[owner] = std::move(contents);
}

const RestoredContents* SubcaptureSession::GetRestoredContents(uint64_t exportKey) const {
  const auto owner = m_Exports.find(exportKey);
  if (owner == m_Exports.end()) {
    return nullptr;
  }
  const auto contents = m_RestoredContents.find(owner->second);
  return contents != m_RestoredContents.end() ? &contents->second : nullptr;
}

void SubcaptureSession::RequireContents(uint64_t exportKey, ContentRange range) {
  const auto owner = m_Exports.find(exportKey);
  if (owner == m_Exports.end()) {
    return;
  }
  if (const auto contents = m_RestoredContents.find(owner->second);
      contents != m_RestoredContents.end()) {
    contents->second.Required.push_back(range);
  }
}

bool SubcaptureSession::IsContentRequired(const ObjectId& owner, ContentRange range) const {
  const auto contents = m_RestoredContents.find(owner);
  return contents != m_RestoredContents.end() && Overlaps(contents->second.Required, range);
}

void SubcaptureSession::RequireObject(const ObjectId& object) {
  m_RequiredObjects.insert(object);
}

bool SubcaptureSession::IsObjectRequired(const ObjectId& object) const {
  return m_RequiredObjects.contains(object);
}

void SubcaptureSession::SetObjectNotRestored(const ObjectId& object, std::string reason) {
  m_ObjectsNotRestored[object] = std::move(reason);
}

const std::string* SubcaptureSession::ObjectNotRestored(const ObjectId& object) const {
  const auto reason = m_ObjectsNotRestored.find(object);
  return reason != m_ObjectsNotRestored.end() ? &reason->second : nullptr;
}

void SubcaptureSession::SetHandBackLayout(uint64_t exportKey, uint64_t offset, uint32_t layout) {
  const auto owner = m_Exports.find(exportKey);
  if (owner != m_Exports.end()) {
    m_HandBackLayouts[{owner->second, offset}] = layout;
  }
}

void SubcaptureSession::ClearHandBackLayout(const ObjectId& owner, uint64_t offset) {
  m_HandBackLayouts.erase({owner, offset});
}

std::optional<uint32_t> SubcaptureSession::GetHandBackLayout(const ObjectId& owner,
                                                             uint64_t offset) const {
  const auto layout = m_HandBackLayouts.find({owner, offset});
  if (layout == m_HandBackLayouts.end()) {
    return std::nullopt;
  }
  return layout->second;
}

void SubcaptureSession::AddSemaphoreExport(uint64_t exportKey,
                                           const ObjectId& semaphore,
                                           bool signaled) {
  m_SemaphoreExports[exportKey] = semaphore;
  m_SharedSemaphores.try_emplace(semaphore, SharedSemaphore{signaled, false});
}

void SubcaptureSession::ImportSemaphore(uint64_t exportKey) {
  auto it = m_SemaphoreExports.find(exportKey);
  if (it != m_SemaphoreExports.end()) {
    m_SharedSemaphores[it->second].Imported = true;
  }
}

void SubcaptureSession::SetSemaphoreSignaled(const ObjectId& semaphore, bool signaled) {
  auto it = m_SharedSemaphores.find(semaphore);
  if (it != m_SharedSemaphores.end()) {
    it->second.Signaled = signaled;
  }
}

void SubcaptureSession::SetImportedSemaphoreSignaled(uint64_t exportKey, bool signaled) {
  auto it = m_SemaphoreExports.find(exportKey);
  if (it != m_SemaphoreExports.end()) {
    SetSemaphoreSignaled(it->second, signaled);
  }
}

std::optional<bool> SubcaptureSession::GetImportedSemaphoreSignaled(
    const ObjectId& semaphore) const {
  auto it = m_SharedSemaphores.find(semaphore);
  if (it == m_SharedSemaphores.end() || !it->second.Imported) {
    return std::nullopt;
  }
  return it->second.Signaled;
}

} // namespace stream
} // namespace gits

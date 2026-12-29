// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "traceLayerGroup.h"

#include "configurator.h"
#include "streamHeader.h"
#include "traceFiles.h"
#include "traceLayerAuto.h"

#include <filesystem>
#include <mutex>
#include <vector>

#include <windows.h>

namespace gits::levelzero {

namespace {

std::filesystem::path ProcessExecutableName() {
  // GetModuleFileNameW cuts a path that does not fit the buffer off without an error, and a
  // path may be longer than MAX_PATH. The buffer grows until the path fits.
  constexpr size_t MAX_LENGTH = 32768;
  std::vector<wchar_t> path(MAX_PATH + 1);
  while (true) {
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0) {
      break;
    }
    if (length < path.size()) {
      return std::filesystem::path(path.data()).filename();
    }
    if (path.size() >= MAX_LENGTH) {
      break;
    }
    path.resize(path.size() * 2);
  }
  return std::filesystem::path("levelzero_application");
}

} // namespace

TraceLayerGroup::TraceLayerGroup() {
  const auto& config = Configurator::Get().common;
  if (!config.shared.trace.enabled) {
    return;
  }

  std::filesystem::path directory = config.player.outputTracePath;
  if (directory.empty()) {
    directory = std::filesystem::current_path();
  }
  std::filesystem::create_directories(directory);

  // The player names the files after the stream, the recorder after the application.
  std::filesystem::path name;
  if (Configurator::IsPlayer()) {
    name = config.player.streamDir.filename();
  } else {
    name = stream::StreamHeader::Get().GetApplicationName();
    if (name.empty()) {
      // The header has the name only when a stream is recorded.
      name = ProcessExecutableName();
    }
    name.replace_extension();
  }

  m_Files = TraceFiles::Acquire(directory / name);
  m_Flush = config.shared.trace.flushMethod != "off";
}

TraceLayerGroup::~TraceLayerGroup() = default;

bool TraceLayerGroup::TracesPreCalls() const {
  return m_Files && m_Files->Pre().IsOpen();
}

bool TraceLayerGroup::TracesPostCalls() const {
  return m_Files && m_Files->Post().IsOpen();
}

std::unique_ptr<TraceLayer> TraceLayerGroup::CreateLayer() {
  return std::make_unique<TraceLayer>(m_Files->Pre(), m_Files->Post(), m_Files->Mutex(), m_Flush);
}

void TraceLayerGroup::Flush() {
  if (!m_Files) {
    return;
  }
  std::lock_guard<std::mutex> lock(m_Files->Mutex());
  if (m_Files->Pre().IsOpen()) {
    m_Files->Pre().Flush();
  }
  if (m_Files->Post().IsOpen()) {
    m_Files->Post().Flush();
  }
}

} // namespace gits::levelzero

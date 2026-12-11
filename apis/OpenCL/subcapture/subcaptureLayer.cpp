// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "subcaptureLayer.h"

#include "commandSerializersAuto.h"
#include "commandsCustom.h"
#include "configurator.h"
#include "handleTypeIndexAuto.h"
#include "log.h"
#include "streamFile.h"
#include "subcaptureSession.h"

#include <cstring>
#include <stdexcept>
#include <string>
#include <system_error>

namespace gits::opencl {

namespace {

// A command as the stream holds it.
class StreamBytesSerializer : public stream::CommandSerializer {
public:
  StreamBytesSerializer(CommandId id, const char* data, uint64_t size) : m_Id(id) {
    m_DataSize = size;
    m_Data.reset(new char[static_cast<size_t>(size)]);
    std::memcpy(m_Data.get(), data, static_cast<size_t>(size));
  }

  unsigned Id() const override {
    return static_cast<unsigned>(m_Id);
  }

private:
  CommandId m_Id;
};

// The key of the command whose bytes are `data`: the bytes of a command start with it.
GITSKey KeyOf(const char* data, uint64_t size) {
  GITSKey key = 0;
  if (size >= sizeof(key)) {
    std::memcpy(&key, data, sizeof(key));
  }
  return key;
}

} // namespace

SubcaptureLayer::SubcaptureLayer(LaunchRange range, PendingCalls pendingCalls)
    : Layer("Subcapture"), m_Range(range), m_PendingCalls(std::move(pendingCalls)) {
  if (m_Range.First > 1) {
    throw std::invalid_argument(
        "Common.Player.Subcapture.OpenCL.Launches is '" +
        Configurator::Get().common.player.subcapture.opencl.launches +
        "'; a range of launches has to start at the first launch of the stream yet.");
  }
}

SubcaptureLayer::~SubcaptureLayer() = default;

void SubcaptureLayer::StreamCommand(CommandId id, const char* data, uint64_t size) {
  if (m_Stage == Stage::Done) {
    return;
  }
  if (size == 0) {
    throw std::runtime_error(
        "Subcapture: the stream reader does not give the size of each command, which OpenCL "
        "subcapture needs. The frame loop (Common.Player.Loop) and the reader of streams in the "
        "legacy format do not; subcapture with Common.Player.Loop.Enabled off.");
  }
  m_Data = data;
  m_DataSize = size;
  m_DataKey = KeyOf(data, size);
  const uint64_t launch = m_Launches.Count(id);
  if (m_Stage == Stage::Before) {
    Start();
  }
  if (launch == m_Range.Last) {
    m_LastLaunchKey = m_DataKey;
  }
  stream::SubcaptureSession::Get().Record(StreamBytesSerializer(id, data, size));
}

void SubcaptureLayer::Start() {
  const auto& cfg = Configurator::Get();
  auto& session = stream::SubcaptureSession::Get();
  session.Open(cfg.common.player.subcapturePath, cfg.common.player.subcapture.compressionType);
  m_Stage = Stage::Recording;
  LOG_INFO << "OpenCL subcapture: writing launches " << m_Range.First << " to " << m_Range.Last
           << " to " << session.GetPath().string();
}

void SubcaptureLayer::Pre(Command& command) {
  if (m_Stage == Stage::Done) {
    return;
  }
  // A deferred call runs after StreamCommand was given the next command; its bytes are not
  // needed, as no deferred call gives an object its state.
  const bool current = command.m_Key == m_DataKey;
  m_Tracker.Track(command, current ? m_Data : nullptr, current ? m_DataSize : 0);
}

void SubcaptureLayer::Post(Command& command) {
  if (m_Stage == Stage::Recording && IsLaunch(command.GetId()) && m_LastLaunchKey != 0 &&
      command.m_Key == m_LastLaunchKey) {
    End(command);
  }
}

void SubcaptureLayer::End(const Command& launch) {
  auto& session = stream::SubcaptureSession::Get();
  // The calls of the range that return after it, then the work of the range on every queue,
  // complete before the subcapture ends.
  for (const auto& [threadId, key] : m_PendingCalls()) {
    BlockingCallReturnedCommand returned(threadId, key);
    returned.m_Key = session.CreateStateRestoreKey();
    session.Record(BlockingCallReturnedCommandSerializer(returned));
  }
  for (const GITSKey queue : m_Tracker.Live(HandleTypeIndex<cl_command_queue>())) {
    clFinishCommand finish;
    finish.m_Key = session.CreateStateRestoreKey();
    finish.m_ThreadId = launch.m_ThreadId;
    finish.m_command_queue.Key = queue;
    session.Record(clFinishCommandSerializer(finish));
    BlockingCallReturnedCommand returned(launch.m_ThreadId, finish.m_Key);
    returned.m_Key = session.CreateStateRestoreKey();
    session.Record(BlockingCallReturnedCommandSerializer(returned));
  }
  Close();
  LOG_INFO << "OpenCL subcapture: recording finished";
}

void SubcaptureLayer::Close() {
  stream::SubcaptureSession::Get().Close();
  m_Stage = Stage::Done;
  m_Data = nullptr;
}

void SubcaptureLayer::Finish() {
  if (m_Stage == Stage::Done) {
    return;
  }
  const bool opened = m_Stage == Stage::Recording;
  const std::filesystem::path path = stream::SubcaptureSession::Get().GetPath();
  Close();
  if (opened) {
    std::error_code error;
    std::filesystem::remove(path / STREAM_FILE_NAME, error);
  }
  LOG_ERROR << "OpenCL subcapture: the stream has " << m_Launches.Launches()
            << " kernel launches, but Common.Player.Subcapture.OpenCL.Launches ends at launch "
            << m_Range.Last << ". No subcapture was written.";
}

} // namespace gits::opencl

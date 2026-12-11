// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "subcaptureLayer.h"

#include "configurator.h"
#include "log.h"
#include "stateRestorer.h"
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

// The key of the command whose bytes are `data`: the bytes of a command start with it, and
// then the thread that called it.
GITSKey KeyOf(const char* data, uint64_t size) {
  GITSKey key = 0;
  if (size >= sizeof(key)) {
    std::memcpy(&key, data, sizeof(key));
  }
  return key;
}

uint32_t ThreadOf(const char* data, uint64_t size) {
  uint32_t threadId = 0;
  if (size >= sizeof(GITSKey) + sizeof(threadId)) {
    std::memcpy(&threadId, data + sizeof(GITSKey), sizeof(threadId));
  }
  return threadId;
}

} // namespace

SubcaptureLayer::SubcaptureLayer(LaunchRange range,
                                 const std::string& launches,
                                 PendingCalls pendingCalls)
    : Layer("Subcapture"),
      m_Range(range),
      m_Launches(launches),
      m_PendingCalls(std::move(pendingCalls)) {
  const auto& player = Configurator::Get().common.player;
  if (!player.subcapture.optimize || m_Range.First == 1) {
    return;
  }
  m_AnalysisFile = SubcaptureAnalysis::FileName(player.streamDir, m_Launches);
  if (stream::SubcaptureSession::IsAnalysisUsable(m_AnalysisFile, true)) {
    m_Analysis = SubcaptureAnalysis::Read(m_AnalysisFile, m_Launches);
    m_Optimized = true;
    return;
  }
  m_AnalysisPass = true;
  LOG_INFO << "SUBCAPTURE ANALYSIS. RUN AGAIN FOR SUBCAPTURE RECORDING.";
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
  const uint64_t launch = m_LaunchCounter.Count(id);
  if (m_Stage == Stage::Before) {
    // A range from the first launch holds the commands from the start of the stream.
    if (m_Range.First > 1 && launch != m_Range.First) {
      return;
    }
    Start(ThreadOf(data, size));
  }
  if (launch == m_Range.Last) {
    m_LastLaunchKey = m_DataKey;
  }
  if (!m_AnalysisPass) {
    stream::SubcaptureSession::Get().Record(StreamBytesSerializer(id, data, size));
  }
}

void SubcaptureLayer::Start(uint32_t threadId) {
  m_Stage = Stage::InRange;
  if (m_AnalysisPass) {
    LOG_INFO << "OpenCL subcapture: analyzing launches " << m_Range.First << " to " << m_Range.Last;
    DiscardOnThrow([this] { CheckRestorable(m_Tracker); });
    m_Tracker.MarkRangeStart();
    return;
  }
  const auto& cfg = Configurator::Get();
  auto& session = stream::SubcaptureSession::Get();
  session.Open(cfg.common.player.subcapturePath, cfg.common.player.subcapture.compressionType);
  LOG_INFO << "OpenCL subcapture: writing launches " << m_Range.First << " to " << m_Range.Last
           << " to " << session.GetPath().string();
  if (m_Range.First > 1) {
    LOG_INFO << "OpenCL subcapture: restoring the state launch " << m_Range.First << " starts with"
             << (m_Optimized ? ", the contents of the memory objects it uses only" : "");
    DiscardOnThrow([this, threadId] {
      RestoreState(m_Tracker, threadId,
                   [this](GITSKey key) { return !m_Optimized || m_Analysis.Used.contains(key); });
    });
    m_Tracker.MarkRangeStart();
  }
}

void SubcaptureLayer::CheckUses(const Command& command) {
  for (const GITSKey key : m_Tracker.Uses(command)) {
    const StateTracker::Object* object = m_Tracker.Find(key);
    if (object == nullptr || !object->BeforeRange) {
      continue;
    }
    if (object->IsImage() || object->IsPipe()) {
      Discard();
      throw std::runtime_error(
          std::string("Subcapture: ") + command.GetName() + " in the range uses the " +
          (object->IsPipe() ? "pipe " : "image ") + std::to_string(key) +
          ", which was created before the range. The state restore does not restore the "
          "contents of " +
          (object->IsPipe() ? "pipes, which the host cannot read back"
                            : "images yet, so the subcapture would replay differently") +
          ". Subcapture a range that starts before the object was created.");
    }
    if (m_AnalysisPass) {
      m_Analysis.Used.insert(key);
    }
  }
}

void SubcaptureLayer::Discard() {
  auto& session = stream::SubcaptureSession::Get();
  if (!session.IsOpen()) {
    Close();
    return;
  }
  const std::filesystem::path path = session.GetPath();
  Close();
  std::error_code error;
  std::filesystem::remove(path / STREAM_FILE_NAME, error);
}

void SubcaptureLayer::Pre(Command& command) {
  if (m_Stage == Stage::Done) {
    return;
  }
  if (m_Stage == Stage::InRange && m_Range.First > 1) {
    CheckUses(command);
  }
  // A deferred call runs after StreamCommand was given the next command; its bytes are not
  // needed, as no deferred call gives an object its state.
  const bool current = command.m_Key == m_DataKey;
  m_Tracker.Track(command, current ? m_Data : nullptr, current ? m_DataSize : 0);
}

void SubcaptureLayer::Post(Command& command) {
  if (m_Stage == Stage::InRange && IsLaunch(command.GetId()) && m_LastLaunchKey != 0 &&
      command.m_Key == m_LastLaunchKey) {
    End(command);
  }
}

void SubcaptureLayer::End(const Command& launch) {
  if (m_AnalysisPass) {
    m_Analysis.Write(m_AnalysisFile, m_Launches);
    m_Stage = Stage::Done;
    m_Data = nullptr;
    LOG_INFO << "OpenCL subcapture: analysis written to '" << m_AnalysisFile
             << "'. RUN AGAIN FOR SUBCAPTURE RECORDING.";
    return;
  }
  EndRange(m_Tracker, launch.m_ThreadId, m_PendingCalls());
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
  Discard();
  LOG_ERROR << "OpenCL subcapture: the stream has " << m_LaunchCounter.Launches()
            << " kernel launches, but Common.Player.Subcapture.OpenCL.Launches ends at launch "
            << m_Range.Last << (m_AnalysisPass ? ". No analysis" : ". No subcapture")
            << " was written.";
}

} // namespace gits::opencl

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "subcaptureLayer.h"

#include "clDispatchAuto.h"
#include "commandsAuto.h"
#include "configurator.h"
#include "handleMapService.h"
#include "log.h"
#include "stateRestorer.h"
#include "streamFile.h"
#include "subcaptureSession.h"

#include <cstring>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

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

// Whether the program of the kernel `kernel` has variables in the global address space for a
// device, as the driver of the replay built it.
bool HasGlobalVariables(GITSKey kernel) {
  const auto& dispatch = g_DispatchTable;
  const cl_kernel handle = HandleMapService::Get().GetHandle<cl_kernel>(kernel);
  cl_program program = nullptr;
  if (dispatch.clGetKernelInfo.load(std::memory_order_acquire)(
          handle, CL_KERNEL_PROGRAM, sizeof(program), &program, nullptr) != CL_SUCCESS) {
    return false;
  }
  const auto programInfo = dispatch.clGetProgramInfo.load(std::memory_order_acquire);
  size_t size = 0;
  if (programInfo(program, CL_PROGRAM_DEVICES, 0, nullptr, &size) != CL_SUCCESS) {
    return false;
  }
  std::vector<cl_device_id> devices(size / sizeof(cl_device_id));
  if (programInfo(program, CL_PROGRAM_DEVICES, size, devices.data(), nullptr) != CL_SUCCESS) {
    return false;
  }
  const auto buildInfo = dispatch.clGetProgramBuildInfo.load(std::memory_order_acquire);
  for (const cl_device_id device : devices) {
    size_t variables = 0;
    // A device before OpenCL 2.0 has no such variables and refuses the query.
    if (buildInfo(program, device, CL_PROGRAM_BUILD_GLOBAL_VARIABLE_TOTAL_SIZE, sizeof(variables),
                  &variables, nullptr) == CL_SUCCESS &&
        variables != 0) {
      return true;
    }
  }
  return false;
}

} // namespace

SubcaptureLayer::SubcaptureLayer(LaunchRange range,
                                 const std::string& launches,
                                 PendingCalls pendingCalls)
    : Layer("Subcapture"),
      m_Range(range),
      m_Launches(launches),
      m_PendingCalls(std::move(pendingCalls)) {
  if (stream::SubcaptureSession::IsShared()) {
    m_FramesText = stream::SubcaptureSession::FramesOfLaunches(launches);
    m_Frames = FrameRange::Parse(m_FramesText);
    m_SharedLaunches = true;
    JoinSession();
    return;
  }
  const auto& player = Configurator::Get().common.player;
  if (!player.subcapture.optimize || m_Range.First == 1) {
    return;
  }
  UseAnalysis(SubcaptureAnalysis::FileName(player.streamDir, m_Launches));
}

SubcaptureLayer::SubcaptureLayer(FrameRange range,
                                 const std::string& frames,
                                 PendingCalls pendingCalls)
    : Layer("Subcapture"),
      m_Frames(range),
      m_FramesText(frames),
      m_PendingCalls(std::move(pendingCalls)) {
  JoinSession();
}

void SubcaptureLayer::JoinSession() {
  const auto& player = Configurator::Get().common.player;
  m_AnalysisFile = stream::SubcaptureSession::AnalysisFileName(
      player.streamDir, m_FramesText, stream::StreamHeader::Api::API_OPENCL);
  // The other APIs run their analysis pass until the analysis of every API is written.
  if (!stream::SubcaptureSession::IsAnalysisDone(player.streamDir, m_FramesText,
                                                 player.subcapture.optimize)) {
    m_AnalysisPass = true;
    if (m_SharedLaunches) {
      LOG_INFO << "OpenCL subcapture: analyzing launches " << m_Range.First << " to "
               << m_Range.Last;
    } else {
      LOG_INFO << "OpenCL subcapture: analyzing frames " << m_Frames->First << " to "
               << m_Frames->Last;
    }
  } else if (player.subcapture.optimize) {
    UseAnalysis(m_AnalysisFile);
  }
  m_CurrentFrame = stream::SubcaptureSession::Get().AddParticipant(this, 2, m_Frames->First);
  if (!m_AnalysisPass) {
    OpenSession();
  }
  // The stream may reach OpenCL only once the range started.
  if (m_CurrentFrame > m_Frames->Last) {
    m_Stage = Stage::Done;
  } else if (m_CurrentFrame >= m_Frames->First) {
    m_Stage = Stage::InRange;
  }
}

SubcaptureLayer::~SubcaptureLayer() {
  stream::SubcaptureSession::Get().RemoveParticipant(this);
}

std::string SubcaptureLayer::RangeName() const {
  return IsFrameRange() ? "frames-" + m_FramesText : "launches-" + m_Launches;
}

void SubcaptureLayer::UseAnalysis(const std::string& fileName) {
  m_AnalysisFile = fileName;
  if (stream::SubcaptureSession::IsAnalysisUsable(m_AnalysisFile, true)) {
    m_Analysis = SubcaptureAnalysis::Read(m_AnalysisFile, RangeName());
    m_Optimized = true;
    // Before the API that owns them restores its state, which comes before the range.
    for (const stream::ObjectId& object : m_Analysis.Imported) {
      stream::SubcaptureSession::Get().RequireObject(object);
    }
    return;
  }
  m_AnalysisPass = true;
  LOG_INFO << "SUBCAPTURE ANALYSIS. RUN AGAIN FOR SUBCAPTURE RECORDING.";
}

void SubcaptureLayer::OpenSession() {
  const auto& cfg = Configurator::Get();
  auto& session = stream::SubcaptureSession::Get();
  session.Open(cfg.common.player.subcapturePath, cfg.common.player.subcapture.compressionType);
  if (IsFrameRange()) {
    LOG_INFO << "OpenCL subcapture: writing frames " << m_Frames->First << " to " << m_Frames->Last
             << " to " << session.GetPath().string();
  } else {
    LOG_INFO << "OpenCL subcapture: writing launches " << m_Range.First << " to " << m_Range.Last
             << " to " << session.GetPath().string();
  }
}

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
  m_ThreadId = ThreadOf(data, size);
  if (m_Frames) {
    if (m_SharedLaunches) {
      const uint64_t launch = m_LaunchCounter.Count(id);
      if (m_Stage == Stage::Before && launch == m_Range.First) {
        // Restores the state of all APIs, and starts the range (EndFrame).
        stream::SubcaptureSession::Get().EndFrame(stream::StreamHeader::Api::API_OPENCL);
      }
      if (launch == m_Range.Last) {
        m_LastLaunchKey = m_DataKey;
      }
    }
    if (m_Stage == Stage::InRange && !m_AnalysisPass) {
      stream::SubcaptureSession::Get().Record(StreamBytesSerializer(id, data, size));
    }
    return;
  }
  const uint64_t launch = m_LaunchCounter.Count(id);
  if (m_Stage == Stage::Before) {
    // A range from the first launch holds the commands from the start of the stream.
    if (m_Range.First > 1 && launch != m_Range.First) {
      return;
    }
    Start(m_ThreadId);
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
  OpenSession();
  if (m_Range.First > 1) {
    LOG_INFO << "OpenCL subcapture: restoring the state launch " << m_Range.First << " starts with"
             << (m_Optimized ? ", the contents of the memory objects it uses only" : "");
    DiscardOnThrow([this, threadId] {
      CheckRestorable(m_Tracker);
      opencl::PrepareRestoreState(m_Tracker);
      opencl::RestoreState(
          m_Tracker, threadId, [this](GITSKey key) { return RestoresContents(key); }, true);
    });
    m_Tracker.MarkRangeStart();
  }
}

void SubcaptureLayer::PrepareRestoreState() {
  DiscardOnThrow([this] {
    CheckRestorable(m_Tracker);
    CheckSharedRestorable(m_Tracker);
    CheckImportedRestorable(m_Analysis.Imported);
    opencl::PrepareRestoreState(m_Tracker);
  });
}

void SubcaptureLayer::RestoreState() {
  LOG_INFO << "OpenCL subcapture: restoring the state "
           << (m_SharedLaunches ? "launch " + std::to_string(m_Range.First)
                                : "frame " + std::to_string(m_Frames->First))
           << " starts with"
           << (m_Optimized ? ", the contents of the memory objects it uses only" : "");
  DiscardOnThrow([this] {
    opencl::RestoreState(
        m_Tracker, m_ThreadId, [this](GITSKey key) { return RestoresContents(key); }, false);
  });
}

void SubcaptureLayer::EndFrame() {
  ++m_CurrentFrame;
  if (m_Stage == Stage::Before && m_CurrentFrame == m_Frames->First) {
    if (m_AnalysisPass) {
      DiscardOnThrow([this] { CheckRestorable(m_Tracker); });
    }
    m_Tracker.MarkRangeStart();
    m_Stage = Stage::InRange;
  } else if (m_Stage == Stage::InRange && m_CurrentFrame > m_Frames->Last) {
    End(m_ThreadId);
  }
}

void SubcaptureLayer::CheckUses(const Command& command) {
  if (const GITSKey kernel = StateTracker::EnqueuedKernel(command); kernel != 0) {
    const GITSKey programKey = m_Tracker.ProgramOf(kernel);
    const StateTracker::Object* program = m_Tracker.Find(programKey);
    if (program != nullptr && program->LaunchedBeforeRange &&
        !m_ProgramsWithoutVariables.contains(programKey)) {
      if (HasGlobalVariables(kernel)) {
        Discard();
        throw std::runtime_error(
            std::string("Subcapture: ") + command.GetName() + " in the range enqueues the kernel " +
            std::to_string(kernel) + " of the program " + std::to_string(programKey) +
            ", which has variables in the global address space, and a kernel of that program "
            "ran before the range. The state restore builds the program again, so the "
            "variables start from their initial values and the subcapture could replay "
            "differently. Subcapture a range that starts before the first kernel of the "
            "program runs.");
      }
      m_ProgramsWithoutVariables.insert(programKey);
    }
  }
  for (const GITSKey key : m_Tracker.Uses(command)) {
    const StateTracker::Object* object = m_Tracker.Find(key);
    if (object == nullptr || !object->BeforeRange) {
      continue;
    }
    if (object->IsPipe()) {
      Discard();
      throw std::runtime_error(
          std::string("Subcapture: ") + command.GetName() + " in the range uses the pipe " +
          std::to_string(key) +
          ", which was created before the range. The state restore cannot restore the "
          "contents of pipes, which the host cannot read back, so the subcapture would replay "
          "differently. Subcapture a range that starts before the pipe was created.");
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
  if (m_Stage == Stage::InRange && StartsLater()) {
    CheckUses(command);
  }
  // A deferred call runs after StreamCommand was given the next command; its bytes are not
  // needed, as no deferred call gives an object its state.
  const bool current = command.m_Key == m_DataKey;
  m_Tracker.Track(command, current ? m_Data : nullptr, current ? m_DataSize : 0);
  if (m_Frames) {
    TrackShared(command);
  }
}

void SubcaptureLayer::TrackShared(const Command& command) {
  auto& session = stream::SubcaptureSession::Get();
  if (const stream::ObjectId glObject = StateTracker::GlObjectOf(command); glObject.Key != 0) {
    if (m_Stage == Stage::InRange && m_AnalysisPass) {
      m_Analysis.Imported.insert(glObject);
    } else if (m_Stage == Stage::InRange && m_Optimized && !session.IsObjectRequired(glObject)) {
      Discard();
      throw std::runtime_error(
          std::string("Subcapture: ") + command.GetName() +
          " in the range makes an OpenCL object of the OpenGL object " +
          std::to_string(glObject.Key) + ", which the analysis file '" + m_AnalysisFile +
          "' does not list, so the OpenGL state restore did not restore its contents. The "
          "analysis does not match this replay; remove the analysis files of the range and run "
          "again.");
    }
    session.RequireObject(glObject);
    return;
  }
  // The payloads of semaphores imported from another API, which that API restores.
  auto imported = [&](GITSKey key) -> GITSKey {
    const StateTracker::Object* semaphore = m_Tracker.Find(key);
    return semaphore != nullptr && m_Tracker.PayloadOwner(key) == 0 ? semaphore->ImportedExport : 0;
  };
  auto setPayloads = [&](const HandleArrayArgument<cl_semaphore_khr>& semaphores, bool signaled) {
    for (const GITSKey key : semaphores.Key) {
      if (const GITSKey exportKey = imported(key); exportKey != 0) {
        session.SetImportedSemaphoreSignaled(exportKey, signaled);
      }
    }
  };
  switch (command.GetId()) {
  case CommandId::ID_CLCREATESEMAPHOREWITHPROPERTIESKHR:
    if (const GITSKey exportKey = imported(
            static_cast<const clCreateSemaphoreWithPropertiesKHRCommand&>(command).m_Return.Key);
        exportKey != 0) {
      session.ImportSemaphore(exportKey);
    }
    break;
  case CommandId::ID_CLENQUEUESIGNALSEMAPHORESKHR:
    setPayloads(static_cast<const clEnqueueSignalSemaphoresKHRCommand&>(command).m_sema_objects,
                true);
    break;
  case CommandId::ID_CLENQUEUEWAITSEMAPHORESKHR:
    setPayloads(static_cast<const clEnqueueWaitSemaphoresKHRCommand&>(command).m_sema_objects,
                false);
    break;
  default:
    break;
  }
}

void SubcaptureLayer::Post(Command& command) {
  if (m_Stage != Stage::InRange || !IsLaunch(command.GetId()) || m_LastLaunchKey == 0 ||
      command.m_Key != m_LastLaunchKey) {
    return;
  }
  if (m_SharedLaunches) {
    // Ends the range for all APIs (EndFrame).
    m_ThreadId = command.m_ThreadId;
    stream::SubcaptureSession::Get().EndFrame(stream::StreamHeader::Api::API_OPENCL);
    return;
  }
  End(command.m_ThreadId);
}

void SubcaptureLayer::End(uint32_t threadId) {
  if (m_AnalysisPass) {
    m_Analysis.Write(m_AnalysisFile, RangeName());
    m_Stage = Stage::Done;
    m_Data = nullptr;
    LOG_INFO << "OpenCL subcapture: analysis written to '" << m_AnalysisFile
             << "'. RUN AGAIN FOR SUBCAPTURE RECORDING.";
    return;
  }
  EndRange(m_Tracker, threadId, m_PendingCalls());
  if (IsFrameRange()) {
    // The other APIs close the subcapture when the player exits.
    m_Stage = Stage::Done;
    m_Data = nullptr;
    LOG_INFO << "OpenCL subcapture: the range ended";
    return;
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
  Discard();
  if (IsFrameRange()) {
    LOG_ERROR << "OpenCL subcapture: the stream ended in frame " << m_CurrentFrame
              << ", but Common.Player.Subcapture.Frames ends at frame " << m_Frames->Last
              << (m_AnalysisPass ? ". No analysis" : ". No subcapture") << " was written.";
    return;
  }
  LOG_ERROR << "OpenCL subcapture: the stream has " << m_LaunchCounter.Launches()
            << " kernel launches, but Common.Player.Subcapture.OpenCL.Launches ends at launch "
            << m_Range.Last << (m_AnalysisPass ? ". No analysis" : ". No subcapture")
            << " was written.";
}

} // namespace gits::opencl

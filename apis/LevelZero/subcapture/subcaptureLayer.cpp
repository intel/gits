// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "subcaptureLayer.h"

#include "commandId.h"
#include "commandsCustom.h"
#include "log.h"
#include "streamFile.h"
#include "subcaptureSession.h"

#include <cctype>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace gits::levelzero {

namespace {

// How long the start and the end of the range wait for the work of the replay.
constexpr std::chrono::seconds WAIT{60};
constexpr uint64_t SYNCHRONIZE_TIMEOUT = std::chrono::nanoseconds(WAIT).count();

class MarkerSerializer : public stream::CommandSerializer {
public:
  explicit MarkerSerializer(stream::CommonCommandId id) : m_Id(id) {}
  unsigned Id() const override {
    return static_cast<unsigned>(m_Id);
  }

private:
  stream::CommonCommandId m_Id;
};

bool IsLaunch(const Command& command) {
  switch (command.GetId()) {
  case CommandId::ID_ZECOMMANDLISTAPPENDLAUNCHKERNEL:
  case CommandId::ID_ZECOMMANDLISTAPPENDLAUNCHKERNELWITHPARAMETERS:
  case CommandId::ID_ZECOMMANDLISTAPPENDLAUNCHCOOPERATIVEKERNEL:
  case CommandId::ID_ZECOMMANDLISTAPPENDLAUNCHKERNELINDIRECT:
  case CommandId::ID_ZECOMMANDLISTAPPENDLAUNCHMULTIPLEKERNELSINDIRECT:
    return true;
  case CommandId::ID_META_UNSUPPORTED_COMMAND:
    return std::string_view(command.GetName()) == "zeCommandListAppendLaunchKernelWithArguments";
  default:
    return false;
  }
}

// The command list the command appends a launch or other command lists to, or null.
ze_command_list_handle_t AppendedTo(const Command& command) {
  switch (command.GetId()) {
  case CommandId::ID_ZECOMMANDLISTAPPENDLAUNCHKERNEL:
    return static_cast<const zeCommandListAppendLaunchKernelCommand&>(command).m_hCommandList.Value;
  case CommandId::ID_ZECOMMANDLISTAPPENDLAUNCHKERNELWITHPARAMETERS:
    return static_cast<const zeCommandListAppendLaunchKernelWithParametersCommand&>(command)
        .m_hCommandList.Value;
  case CommandId::ID_ZECOMMANDLISTAPPENDLAUNCHCOOPERATIVEKERNEL:
    return static_cast<const zeCommandListAppendLaunchCooperativeKernelCommand&>(command)
        .m_hCommandList.Value;
  case CommandId::ID_ZECOMMANDLISTAPPENDLAUNCHKERNELINDIRECT:
    return static_cast<const zeCommandListAppendLaunchKernelIndirectCommand&>(command)
        .m_hCommandList.Value;
  case CommandId::ID_ZECOMMANDLISTAPPENDLAUNCHMULTIPLEKERNELSINDIRECT:
    return static_cast<const zeCommandListAppendLaunchMultipleKernelsIndirectCommand&>(command)
        .m_hCommandList.Value;
  case CommandId::ID_ZECOMMANDLISTIMMEDIATEAPPENDCOMMANDLISTSEXP:
    return static_cast<const zeCommandListImmediateAppendCommandListsExpCommand&>(command)
        .m_hCommandListImmediate.Value;
  case CommandId::ID_ZECOMMANDLISTIMMEDIATEAPPENDCOMMANDLISTSWITHPARAMETERS:
    return static_cast<const zeCommandListImmediateAppendCommandListsWithParametersCommand&>(
               command)
        .m_hCommandListImmediate.Value;
  default:
    return nullptr;
  }
}

std::optional<uint64_t> LaunchNumber(std::string_view text) {
  if (text.empty() || text.size() > 19) {
    return std::nullopt;
  }
  uint64_t number = 0;
  for (const char digit : text) {
    if (!std::isdigit(static_cast<unsigned char>(digit))) {
      return std::nullopt;
    }
    number = number * 10 + static_cast<uint64_t>(digit - '0');
  }
  return number != 0 ? std::optional(number) : std::nullopt;
}

} // namespace

LaunchRange LaunchRange::Parse(const std::string& text) {
  const std::string_view range = text;
  const size_t dash = range.find('-');
  const std::optional<uint64_t> first = LaunchNumber(range.substr(0, dash));
  const std::optional<uint64_t> last =
      dash == std::string_view::npos ? first : LaunchNumber(range.substr(dash + 1));
  if (!first || !last || *last < *first) {
    throw std::invalid_argument("Common.Player.Subcapture.Launches is '" + text +
                                "'; it takes a launch 'N' or a range of launches 'N-M', "
                                "numbered from 1, with M not below N.");
  }
  return {*first, *last};
}

SubcaptureLayer::SubcaptureLayer(LaunchRange range,
                                 SubcaptureTarget target,
                                 RestoreDriver driver,
                                 ReplayMemory memory,
                                 CommandData commandData,
                                 PendingCalls pendingCalls,
                                 WaitForCalls waitForCalls)
    : Layer("Subcapture"),
      m_Range(range),
      m_Target(std::move(target)),
      m_Driver(driver),
      m_Memory(std::move(memory)),
      m_CommandData(std::move(commandData)),
      m_PendingCalls(std::move(pendingCalls)),
      m_WaitForCalls(std::move(waitForCalls)) {}

SubcaptureLayer::~SubcaptureLayer() {
  // The player failed within the range.
  if (m_Stage == Stage::InRange) {
    try {
      Discard();
    } catch (...) {
      LOG_ERROR << "Subcapture: cannot remove the incomplete stream in " << m_Target.Path.string();
    }
  }
}

void SubcaptureLayer::Pre(Command& command) {
  if (m_Stage == Stage::Done) {
    return;
  }
  if (m_EndPending && !AwaitsExecution()) {
    End(m_EndThreadId);
    return;
  }
  m_Key = command.m_Key;
  m_Data = m_CommandData();
  if (m_Data.second == 0) {
    throw std::runtime_error("Subcapture: the stream reader does not give the bytes of the "
                             "commands.");
  }
  const uint64_t launch = IsLaunch(command) ? ++m_Launches : 0;
  // A call that may block gets no Post before it returns, which may be after the range starts.
  m_Tracker.TrackAdvice(command);
  if (m_Stage == Stage::Before) {
    // A range from the first launch holds the commands from the start of the stream.
    if (m_Range.First > 1 && launch != m_Range.First) {
      return;
    }
    Start(command.m_ThreadId);
  }
  try {
    CheckNotCaptured(command);
    stream::SubcaptureSession::Get().Record(
        RecordedSerializer(command.GetId(), m_Data.first, m_Data.second));
  } catch (...) {
    Discard();
    throw;
  }
  // A launch of the range starts it, so launches from here to the last one are of it.
  m_RangeLaunch = launch != 0 && launch <= m_Range.Last;
  if (launch == m_Range.Last) {
    m_EndPending = true;
    m_EndThreadId = command.m_ThreadId;
  }
  // A call that may block gets no Post here before it returns.
  Executed(command);
}

void SubcaptureLayer::Post(Command& command) {
  if (m_Stage == Stage::Done) {
    return;
  }
  // A call that blocked gets this while the player runs the command of its return, when the
  // bytes of the call are gone. No such call gives an object state, so they are not needed.
  const uint64_t regularLaunches = m_Tracker.RegularLaunches();
  if (command.m_Key == m_Key && m_CommandData() == m_Data) {
    m_Tracker.Track(command, m_Data.first, m_Data.second);
  } else {
    m_Tracker.Track(command, nullptr, 0);
  }
  if (m_RangeLaunch && m_Tracker.RegularLaunches() != regularLaunches) {
    m_Unexecuted.try_emplace(m_Tracker.LastRegularLaunchList(), m_Launches);
  }
}

void SubcaptureLayer::CheckNotCaptured(const Command& command) const {
  const ze_command_list_handle_t list = AppendedTo(command);
  // What a list that captures into a graph gets does not run until the graph does.
  if (list != nullptr && m_Driver.zeCommandListIsGraphCaptureEnabledExt != nullptr &&
      m_Driver.zeCommandListIsGraphCaptureEnabledExt(list) == ZE_RESULT_QUERY_TRUE) {
    throw std::runtime_error(
        "Subcapture: the range appends launches or command lists to a command list that "
        "captures into a graph, which the subcapture does not support.");
  }
}

void SubcaptureLayer::Executed(const Command& command) {
  if (command.GetResult() != ZE_RESULT_SUCCESS) {
    return;
  }
  const auto run = [&](const std::vector<GITSKey>& lists) {
    for (const GITSKey list : lists) {
      if (m_Empty.contains(list)) {
        Discard();
        throw std::runtime_error(
            "Subcapture: the range executes a regular command list filled before it with commands "
            "that use a destroyed object or freed memory, which the subcapture cannot append "
            "again. A range that starts at launch 1 needs no restore.");
      }
      if (const auto found = m_Unexecuted.find(list); found != m_Unexecuted.end()) {
        // The launches ran, so no list that holds them has to run.
        const uint64_t launches = found->second;
        std::erase_if(m_Unexecuted,
                      [launches](const auto& entry) { return entry.second == launches; });
      }
    }
  };
  switch (command.GetId()) {
  case CommandId::ID_ZECOMMANDLISTRESET: {
    const GITSKey list = static_cast<const zeCommandListResetCommand&>(command).m_hCommandList.Key;
    m_Empty.erase(list);
    m_Unexecuted.erase(list);
    return;
  }
  case CommandId::ID_ZECOMMANDLISTCREATECLONEEXP: {
    // A clone holds what its source does.
    const auto& clone = static_cast<const zeCommandListCreateCloneExpCommand&>(command);
    if (clone.m_phClonedCommandList.Key.empty()) {
      return;
    }
    const GITSKey source = clone.m_hCommandList.Key;
    const GITSKey cloned = clone.m_phClonedCommandList.Key[0];
    if (m_Empty.contains(source)) {
      m_Empty.insert(cloned);
    }
    if (const auto found = m_Unexecuted.find(source); found != m_Unexecuted.end()) {
      m_Unexecuted[cloned] = found->second;
    }
    return;
  }
  case CommandId::ID_ZECOMMANDQUEUEEXECUTECOMMANDLISTS:
    run(static_cast<const zeCommandQueueExecuteCommandListsCommand&>(command).m_phCommandLists.Key);
    return;
  case CommandId::ID_ZECOMMANDLISTIMMEDIATEAPPENDCOMMANDLISTSEXP:
    run(static_cast<const zeCommandListImmediateAppendCommandListsExpCommand&>(command)
            .m_phCommandLists.Key);
    return;
  case CommandId::ID_ZECOMMANDLISTIMMEDIATEAPPENDCOMMANDLISTSWITHPARAMETERS:
    run(static_cast<const zeCommandListImmediateAppendCommandListsWithParametersCommand&>(command)
            .m_phCommandLists.Key);
    return;
  default:
    return;
  }
}

bool SubcaptureLayer::AwaitsExecution() {
  // A list that was reset or destroyed does not run what it held.
  std::erase_if(m_Unexecuted, [&](const auto& entry) {
    const auto found = m_Tracker.Objects().find(entry.first);
    return found == m_Tracker.Objects().end() || found->second.Contents.empty();
  });
  return !m_Unexecuted.empty();
}

void SubcaptureLayer::Start(uint32_t threadId) {
  auto& session = stream::SubcaptureSession::Get();
  session.Open(m_Target.Path, m_Target.Compression);
  m_Stage = Stage::InRange;
  LOG_INFO << "Subcapture: writing launches " << m_Range.First << " to " << m_Range.Last << " to "
           << session.GetPath().string();
  if (m_Range.First == 1) {
    return;
  }
  try {
    // A call of another thread may still wait for work that completes; one that waits for a
    // later command of the stream cannot.
    if (!m_WaitForCalls(WAIT)) {
      throw std::runtime_error("Subcapture: a call of the stream waits for a signal of a later "
                               "command where the range starts; choose another range.");
    }
    CheckRestorable(m_Tracker, m_Driver);
    SynchronizeReplay(m_Tracker, m_Driver, SYNCHRONIZE_TIMEOUT);
    LOG_INFO << "Subcapture: restoring the state launch " << m_Range.First << " starts with";
    session.Record(MarkerSerializer(stream::CommonCommandId::ID_INIT_START));
    m_Empty = RestoreState(
        m_Tracker, m_Driver, m_Memory, threadId,
        [&session](const stream::CommandSerializer& command) { session.Record(command); });
    session.Record(MarkerSerializer(stream::CommonCommandId::ID_INIT_END));
  } catch (...) {
    Discard();
    throw;
  }
}

void SubcaptureLayer::End(uint32_t threadId) {
  auto& session = stream::SubcaptureSession::Get();
  try {
    // The new stream does not hold the later commands, so no call of it may wait for one.
    if (!m_WaitForCalls(WAIT)) {
      throw std::runtime_error("Subcapture: a call of the range waits for a signal of a later "
                               "command where the range ends; choose another range.");
    }
    SynchronizeReplay(m_Tracker, m_Driver, SYNCHRONIZE_TIMEOUT);
    for (const auto& [thread, key] : m_PendingCalls()) {
      BlockingCallReturnedCommand returned(thread, key);
      returned.m_Key = session.CreateStateRestoreKey();
      session.Record(BlockingCallReturnedCommandSerializer(returned));
    }
    WriteSynchronizes(m_Tracker, threadId, [&session](const stream::CommandSerializer& command) {
      session.Record(command);
    });
    session.Close();
  } catch (...) {
    Discard();
    throw;
  }
  m_Stage = Stage::Done;
  LOG_INFO << "Subcapture: recording finished";
}

void SubcaptureLayer::Finish() {
  if (m_Stage == Stage::Done) {
    return;
  }
  if (m_EndPending) {
    End(m_EndThreadId);
    return;
  }
  Discard();
  throw std::runtime_error(
      "Subcapture: the stream has " + std::to_string(m_Launches) +
      " kernel launches, but Common.Player.Subcapture.Launches ends at launch " +
      std::to_string(m_Range.Last) + ". No subcapture was written.");
}

void SubcaptureLayer::Discard() {
  auto& session = stream::SubcaptureSession::Get();
  m_Stage = Stage::Done;
  if (!session.IsOpen()) {
    return;
  }
  const std::filesystem::path path = session.GetPath();
  session.Close();
  std::error_code error;
  std::filesystem::remove(path / STREAM_FILE_NAME, error);
}

} // namespace gits::levelzero

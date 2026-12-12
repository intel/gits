// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "rtsr/shared/server/rtsrServer.h"
#include "rtsr/shared/server/rtsrSessionStore.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gits::gui {

class RtsrReplacementService {
public:
  using OperationId = uint64_t;

  enum class OperationKind {
    Apply,
    Replace,
    ResetPipeline
  };

  enum class OperationState {
    Pending,
    Succeeded,
    Failed
  };

  struct OperationResult {
    OperationId Id{};
    OperationKind Kind{OperationKind::Apply};
    OperationState State{OperationState::Pending};
    rtsr::RTSR_ID PipelineId{};
    rtsr::RTSR_SHADER_STAGE Stage{rtsr::RTSR_SHADER_STAGE_UNKNOWN};
    std::string Diagnostic;
    // With Failed: the client was asked and answered that it could not rebuild
    // the pipeline. Any other failure never reached it, or the run ended.
    bool Refused{false};
    // With Succeeded: the pipeline already ran exactly these replacements, so
    // nothing was sent.
    bool Unchanged{false};
  };

  struct ApplyRequest {
    rtsr::RTSR_ID PipelineId{};
    rtsr::RTSR_SHADER_STAGE Stage{rtsr::RTSR_SHADER_STAGE_UNKNOWN};
    rtsr::RTSR_HASH OriginalShaderHash{};
    size_t D3DShaderVersion{};
    std::string EntrypointName;
    std::string Source;
    // Source is the disassembly of the shader, to be assembled, rather than
    // reconstructed source, to be compiled.
    bool Assembly{false};
    std::filesystem::path PlayerPath;
  };

  // One stage of a ReplaceRequest, with bytecode that is already built.
  struct StageReplacement {
    rtsr::RTSR_SHADER_STAGE Stage{rtsr::RTSR_SHADER_STAGE_UNKNOWN};
    // The binding being replaced, which the stage must still have.
    rtsr::RTSR_HASH OriginalShaderHash{};
    std::string OriginalEntrypointName;
    // Built once and shared by every pipeline that binds the shader.
    std::shared_ptr<const std::vector<uint8_t>> Bytecode;
    std::string EntrypointName;
  };

  struct ReplaceRequest {
    // The run the replacements were built for, as Generation() named it.
    uint64_t Generation{};
    rtsr::RTSR_ID PipelineId{};
    // What the pipeline must still be.
    rtsr::RTSR_PIPELINE_TYPE Type{rtsr::RTSR_PIPELINE_TYPE_UNKNOWN};
    rtsr::RTSR_HASH StateHash{};
    std::vector<StageReplacement> Stages;
  };

  RtsrReplacementService(const rtsr::SessionStore& store, rtsr::RtsrServer& server);
  ~RtsrReplacementService();

  RtsrReplacementService(const RtsrReplacementService&) = delete;
  RtsrReplacementService& operator=(const RtsrReplacementService&) = delete;

  OperationId Apply(ApplyRequest request);
  // Replaces stages of one pipeline with bytecode built beforehand, in one
  // request to the client. Nothing is sent when the run, the pipeline or one
  // of the bindings is not what the request names, or when the pipeline
  // already runs exactly these replacements.
  OperationId Replace(ReplaceRequest request);
  OperationId ResetPipeline(rtsr::RTSR_ID pipelineId);

  std::optional<OperationResult> Result(OperationId id) const;
  // Blocks until the operation has finished, then returns its result and
  // forgets it. Empty when the operation was dropped instead, which is when
  // the run ended or the service is going away. For a worker, never the UI
  // thread.
  std::optional<OperationResult> Await(OperationId id);

  // Identifies the run being served. It changes whenever Clear drops what was
  // queued and applied, which is when a run starts and when it ends.
  uint64_t Generation() const;
  // The pipelines that run a replacement.
  std::set<rtsr::RTSR_ID> ReplacedPipelines() const;

  bool HasActiveReplacement(rtsr::RTSR_ID pipelineId) const;
  bool HasActiveReplacement(rtsr::RTSR_ID pipelineId, rtsr::RTSR_SHADER_STAGE stage) const;
  // The hash of the bytecode a stage's replacement runs. Empty when the stage
  // runs the shader the application gave it.
  std::optional<rtsr::RTSR_HASH> ActiveReplacementHash(rtsr::RTSR_ID pipelineId,
                                                       rtsr::RTSR_SHADER_STAGE stage) const;
  bool HasPendingOperation(rtsr::RTSR_ID pipelineId) const;

  // Invalidates queued/in-flight work and forgets runtime overlays. An
  // operation already inside the client is allowed to answer, but its stale
  // result cannot be committed.
  void Clear();
  void ForgetPipeline(rtsr::RTSR_ID pipelineId);

private:
  using StageOverlays =
      std::map<rtsr::RTSR_SHADER_STAGE, rtsr::RTSR_COMMUNICATION_SHADER_STAGE_INFO>;

  struct Work {
    OperationId Id{};
    OperationKind Kind{OperationKind::Apply};
    uint64_t ServiceGeneration{};
    uint64_t PipelineGeneration{};
    rtsr::SessionStore::ReplacementSnapshot Snapshot;
    // The request of the operation's kind. The other one stays empty.
    ApplyRequest Apply;
    ReplaceRequest Replace;
  };

  // What else a finished operation says of itself: OperationResult's Refused
  // and Unchanged.
  enum class Detail {
    None,
    Refused,
    Unchanged
  };

  // Records the operation and hands it to the worker. It fails at once without
  // a snapshot, which is when the pipeline or the live session is gone, and
  // when it names a generation that is not the current one.
  OperationId Queue(Work work,
                    rtsr::RTSR_ID pipelineId,
                    rtsr::RTSR_SHADER_STAGE stage,
                    std::optional<rtsr::SessionStore::ReplacementSnapshot> snapshot,
                    std::optional<uint64_t> generation = std::nullopt);
  void Run();
  void ApplyShader(Work work);
  void ReplaceStages(Work work);
  void Reset(Work work);
  // Sends the pipeline to the client with these replacements on top of the
  // ones it already runs, and records them once the client has rebuilt it.
  // With skipInstalled, a pipeline that already runs all of them is left as it
  // is.
  void Install(const Work& work,
               StageOverlays replacements,
               std::string diagnostic,
               bool skipInstalled);
  void Finish(const Work& work,
              OperationState state,
              std::string diagnostic,
              Detail detail = Detail::None);
  bool WorkIsCurrent(const Work& work) const;

  std::optional<rtsr::RTSR_UPDATE_PIPELINES_REQUEST> BuildUpdateRequest(
      const Work& work, const StageOverlays& overlays, std::string& diagnostic) const;
  bool SnapshotIsCurrent(const rtsr::SessionStore::ReplacementSnapshot& snapshot) const;

  const rtsr::SessionStore& m_Store;
  rtsr::RtsrServer& m_Server;

  mutable std::mutex m_Mutex;
  std::condition_variable m_Wake;
  // Signalled whenever an operation finishes or is dropped, for Await.
  std::condition_variable m_Finished;
  std::deque<Work> m_Queue;
  std::unordered_map<OperationId, OperationResult> m_Results;
  std::unordered_map<rtsr::RTSR_ID, StageOverlays> m_Overlays;
  std::unordered_map<rtsr::RTSR_ID, uint64_t> m_PipelineGenerations;
  OperationId m_NextOperation{1};
  uint64_t m_Generation{};
  bool m_Stopping{false};
  // Last: everything the worker can access must exist before it starts.
  std::thread m_Worker;
};

} // namespace gits::gui

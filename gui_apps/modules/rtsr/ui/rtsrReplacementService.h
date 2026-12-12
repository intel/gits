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

namespace gits::rtsr {
struct ShaderCompileResult;
}

namespace gits::gui {

class RtsrReplacementService {
public:
  using OperationId = uint64_t;

  enum class OperationKind {
    Apply,
    Replace,
    RestoreStage,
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
    // nothing was sent. For RestoreStage: the stage ran no replacement.
    bool Unchanged{false};
    // For RestoreStage: the pipeline runs a replacement at another stage as
    // well, so it was sent again with what remains, which makes the client
    // build a replacement anew. False when a reset did, which builds nothing.
    // Set for a request the client refused as well.
    bool Rebuilt{false};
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
    // What the pipeline must still be. The incarnation tells it from a
    // pipeline that was created since and took its id.
    rtsr::RTSR_PIPELINE_INCARNATION Incarnation{};
    rtsr::RTSR_PIPELINE_TYPE Type{rtsr::RTSR_PIPELINE_TYPE_UNKNOWN};
    rtsr::RTSR_HASH StateHash{};
    std::vector<StageReplacement> Stages;
  };

  struct RestoreStageRequest {
    // The run the stage is restored in, as Generation() named it.
    uint64_t Generation{};
    rtsr::RTSR_ID PipelineId{};
    // The pipeline the stage is restored in, told from one that was created
    // since and took its id. The replacements of that one are not restored.
    rtsr::RTSR_PIPELINE_INCARNATION Incarnation{};
    rtsr::RTSR_SHADER_STAGE Stage{rtsr::RTSR_SHADER_STAGE_UNKNOWN};
    // The binding whose replacement goes, which the stage must still have.
    rtsr::RTSR_HASH OriginalShaderHash{};
    std::string OriginalEntrypointName;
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
  // Gives one stage of a pipeline its original shader back and keeps the
  // replacements of its other stages. A replacement is one pipeline for all
  // stages. So the pipeline is reset when that stage has its only
  // replacement, and is otherwise sent again with the replacements that
  // remain, which the client has to build like any other replacement.
  OperationId RestoreStage(RestoreStageRequest request);
  OperationId ResetPipeline(rtsr::RTSR_ID pipelineId);

  // The build step of Apply: compiles or assembles the text of the request
  // into bytecode that can replace original in a run of that API. For a
  // caller that builds once for many pipelines and replaces with Replace.
  // CPU-only and potentially slow: call it off the UI thread.
  static rtsr::ShaderCompileResult Build(const ApplyRequest& request,
                                         const rtsr::SessionStore::ShaderBlob& original,
                                         rtsr::RTSR_API api);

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
  // The same pipelines with what they run: the hash of the replacement's
  // bytecode at each stage that has one.
  using StageHashes = std::map<rtsr::RTSR_SHADER_STAGE, rtsr::RTSR_HASH>;
  using ReplacedStageMap = std::map<rtsr::RTSR_ID, StageHashes>;
  ReplacedStageMap ReplacedStages() const;
  // How many replacements of this run something has taken the place of: a
  // later replacement of the pipeline, a restore, or the pipeline's release.
  // The client may still keep each of them, and does not say when it lets one
  // go.
  size_t SupersededReplacements() const;

  bool HasActiveReplacement(rtsr::RTSR_ID pipelineId) const;
  bool HasActiveReplacement(rtsr::RTSR_ID pipelineId, rtsr::RTSR_SHADER_STAGE stage) const;
  // The hash of the bytecode a stage's replacement runs. Empty when the stage
  // runs the shader the application gave it.
  std::optional<rtsr::RTSR_HASH> ActiveReplacementHash(rtsr::RTSR_ID pipelineId,
                                                       rtsr::RTSR_SHADER_STAGE stage) const;
  bool HasPendingOperation(rtsr::RTSR_ID pipelineId) const;
  // Whether any operation is queued or with the client.
  bool HasPendingOperations() const;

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
    // The request of the operation's kind. The others stay empty.
    ApplyRequest Apply;
    ReplaceRequest Replace;
    RestoreStageRequest Restore;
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
  void RestoreOneStage(Work work);
  // The replacements the pipeline of the work runs. Empty once the work has
  // been overtaken: the run has ended, or the pipeline was released or
  // reported again.
  std::optional<StageOverlays> CurrentOverlays(const Work& work) const;
  // Sends the pipeline to the client with these replacements on top of the
  // ones it already runs, and records them once the client has rebuilt it.
  // With skipInstalled, a pipeline that already runs all of them is left as it
  // is.
  void Install(const Work& work,
               StageOverlays replacements,
               std::string diagnostic,
               bool skipInstalled);
  // Sends the pipeline to the client with exactly these replacements, and
  // records them as what it runs once the client has rebuilt it. rebuilt is
  // what the result says of itself.
  void SendUpdate(const Work& work, StageOverlays overlays, std::string diagnostic, bool rebuilt);
  // Asks the client to drop the replacement of the pipeline, and forgets it
  // once the client has.
  void SendReset(const Work& work);
  void Finish(const Work& work,
              OperationState state,
              std::string diagnostic,
              Detail detail = Detail::None,
              bool rebuilt = false);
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
  // Counted for SupersededReplacements, since the last Clear.
  size_t m_Superseded{};
  OperationId m_NextOperation{1};
  uint64_t m_Generation{};
  bool m_Stopping{false};
  // Last: everything the worker can access must exist before it starts.
  std::thread m_Worker;
};

} // namespace gits::gui

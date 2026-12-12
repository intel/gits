// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "rtsr/shared/server/rtsrSessionStore.h"
#include "rtsr/ui/rtsrReplacementService.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

// Replacing edited shaders in many pipelines of a run, and taking such
// replacements out again. Everything here is a function of a copy of the run
// and of the replacement service: no thread of its own, no widget.
// RtsrShaderImportJob and RtsrShaderBatchJob run it on their workers.

namespace gits::gui {

bool IsVulkan(rtsr::RTSR_API api);

// What an edited shader was built into for one stage.
struct BuiltStage {
  std::shared_ptr<const std::vector<uint8_t>> Bytecode;
  // Its hash, by which the replacement service names what a stage runs.
  rtsr::RTSR_HASH Hash{};
  // The entry point of that bytecode, which the rebuilt pipeline names. It is
  // not always the one of the binding: source compiled back can rename it.
  std::string EntrypointName;
};

// An edited shader that is ready to take the place of the original: the
// bytecode hash and the entry point a pipeline binds the original with, and
// what the edit was built into for each stage it can be replaced at. Without
// a built stage it replaces nothing.
struct BatchShader {
  rtsr::RTSR_HASH Hash{};
  std::string BindingEntrypoint;
  std::map<rtsr::RTSR_SHADER_STAGE, BuiltStage> Built;
};

// A stage to replace, and the shader that replaces it as its place in the
// shaders of the batch.
struct TargetStage {
  rtsr::RTSR_SHADER_STAGE Stage{rtsr::RTSR_SHADER_STAGE_UNKNOWN};
  size_t Shader{};
};

// A pipeline to replace: what it must still be when its turn comes, and its
// stages to replace in the order of the stages. The incarnation tells it from
// a pipeline that was created since and took its id, which is not replaced.
struct BatchTarget {
  rtsr::RTSR_ID Pipeline{};
  rtsr::RTSR_PIPELINE_INCARNATION Incarnation{};
  rtsr::RTSR_PIPELINE_TYPE Type{rtsr::RTSR_PIPELINE_TYPE_UNKNOWN};
  rtsr::RTSR_HASH StateHash{};
  std::vector<TargetStage> Stages;
};

// A binding of a shader of the batch that cannot be replaced, and why.
struct SkippedBinding {
  rtsr::RTSR_ID Pipeline{};
  rtsr::RTSR_SHADER_STAGE Stage{rtsr::RTSR_SHADER_STAGE_UNKNOWN};
  size_t Shader{};
  std::string Reason;
};

// Where a run binds the shaders of a batch.
struct BatchTargets {
  // By id.
  std::vector<BatchTarget> Targets;
  std::vector<SkippedBinding> NotReplaceable;
  // Bindings at a stage the shader was not built for. They are counted, and
  // left alone: the same bytecode and name at another stage is another shader.
  size_t OtherStages{};
};

// Every binding of the shaders in the run: the same bytecode hash and entry
// point, at a stage the shader was built for. Nothing is taken from an export:
// which pipeline it is and whether it takes replacements is what the run says
// of it. The run is a SessionStore::Snapshot, whose pipelines are ordered by
// id.
BatchTargets FindTargets(const std::vector<BatchShader>& shaders,
                         const rtsr::SessionStore::SessionSnapshot& run);

// What a batch would do, counted before it starts.
struct BatchPreview {
  // Pipelines that would be sent to the application.
  size_t ToReplace{};
  // Of those, the ones in which a stage to replace runs another replacement,
  // which goes.
  size_t Overwritten{};
  // Pipelines that run exactly these shaders already. They are not sent.
  size_t AlreadyApplied{};
  // Pipelines that bind a shader of the batch and take no replacement.
  size_t NotReplaceable{};
  size_t OtherStages{};

  // The rest is about the limit of the Vulkan plugin, and is left as it is
  // for another API. The plugin keeps a limited number of replacements of a
  // device, those it has put aside and not let go of yet among them, and tells
  // the module neither. So all of it is the module's own count.
  bool Limited{false};
  // Pipelines of the run that run a replacement now.
  size_t Active{};
  // The pipelines to send that run none, and those that run one, which the
  // application has to put aside for the new one.
  size_t Added{};
  size_t Rebuilt{};
  // Replacements that were put aside earlier in the run.
  size_t Superseded{};
  // The application is certain to refuse a part of the batch: it would have
  // to keep more replaced pipelines than the limit allows.
  bool CannotFit{false};
  // It may refuse a part, should it still keep every replacement that was
  // put aside.
  bool MayNotFit{false};
};

BatchPreview PreviewBatch(const std::vector<BatchShader>& shaders,
                          const BatchTargets& targets,
                          const RtsrReplacementService::ReplacedStageMap& replaced,
                          size_t superseded,
                          rtsr::RTSR_API api);

// What the module can say of the limit before the batch: the replaced
// pipelines the run would have against what the application keeps, as the
// module's count. It does not say that the batch fits, which the module
// cannot know. Empty without a limit.
std::string EstimateText(const BatchPreview& preview);
// The estimate when the batch is certain not to fit, and why it may not fit
// when it is not certain. Empty when it is not so.
std::string CannotFitText(const BatchPreview& preview);
std::string MayNotFitText(const BatchPreview& preview);

// How a pipeline of a batch ended.
enum class PipelineOutcome {
  Replaced,
  // It ran exactly these shaders already.
  AlreadyApplied,
  // The application was asked and could not rebuild it.
  Refused,
  // It went away or changed before its turn.
  Gone,
  // Not sent, because the Vulkan plugin would refuse it.
  LeftOut,
  // The batch stopped before its turn.
  NotReached
};

struct PipelineResult {
  rtsr::RTSR_ID Pipeline{};
  std::vector<TargetStage> Stages;
  PipelineOutcome Outcome{PipelineOutcome::NotReached};
  // What the replacement service said of a pipeline it did not replace.
  std::string Diagnostic;
};

// Which pipelines a batch is about. It decides what the batch does at the
// limit of the Vulkan plugin and after a pipeline the application refuses.
enum class BatchScope {
  // The bindings an export lists. What can be applied is applied: a pipeline
  // the limit has no room for is left out, and the batch goes on after a
  // refusal.
  Listed,
  // Every pipeline of the run that binds the shader. Every one is meant, not
  // some of them: nothing is sent when the limit has no room for all, and on
  // Vulkan the batch stops at the first refusal, which is most likely the
  // limit. Without a limit a refusal is about that pipeline alone, and the
  // batch goes on.
  Run
};

struct BatchOutcome {
  // By id, which is the order they were replaced in.
  std::vector<PipelineResult> Pipelines;
  size_t Replaced{};
  size_t AlreadyApplied{};
  size_t Refused{};
  size_t Gone{};
  size_t LeftOut{};
  size_t NotReached{};
  bool Cancelled{false};
  // Why the batch stopped before every pipeline had its turn. Empty when it
  // did not, and when it was cancelled.
  std::string Error;
};

// Why a batch stops when the run it replaces in is over.
inline constexpr const char* RUN_ENDED = "The run ended before every pipeline had its turn.";

// How a job follows a batch and stops it: how many pipelines there are, how
// many have had their turn, and the flag that ends it before the next one.
struct BatchControl {
  const std::atomic<bool>& Cancel;
  std::atomic<size_t>& Done;
  std::atomic<size_t>& Total;
};

// Replaces the targets in the order they are given in, one request for each
// with every stage of it to replace, and waits for each. It replaces in the
// run the generation names and stops when that run has ended. The outcome is
// filled as it goes, so that what was done is known also when this ends with
// an exception. For a worker, never the UI thread.
void ReplaceTargets(RtsrReplacementService& replacements,
                    uint64_t generation,
                    rtsr::RTSR_API api,
                    BatchScope scope,
                    const std::vector<BatchShader>& shaders,
                    const std::vector<BatchTarget>& targets,
                    const BatchControl& control,
                    BatchOutcome& outcome);

// How the restore of a pipeline's stage ended.
enum class RestoreOutcome {
  // The pipeline was reset: the stage had its only replacement.
  Reset,
  // It was built again with the replacements of its other stages.
  Rebuilt,
  // The stage ran no replacement any more.
  AlreadyRestored,
  // The application was asked and could not do it.
  Refused,
  // The pipeline went away or changed before its turn.
  Gone,
  // The restore stopped before its turn.
  NotReached
};

struct PipelineRestore {
  rtsr::RTSR_ID Pipeline{};
  RestoreOutcome Outcome{RestoreOutcome::NotReached};
  // What the replacement service said of a pipeline it did not restore.
  std::string Diagnostic;
};

struct RestoreSummary {
  // In the order they had their turn in.
  std::vector<PipelineRestore> Pipelines;
  size_t Reset{};
  size_t Rebuilt{};
  size_t AlreadyRestored{};
  size_t Refused{};
  size_t Gone{};
  size_t NotReached{};
  bool Cancelled{false};
  // Why the restore stopped before every pipeline had its turn. Empty when it
  // did not, and when it was cancelled.
  std::string Error;
};

// Gives the shader back to every stage of the run that binds it, with that
// bytecode hash and entry point at that stage, and runs a replacement,
// whatever made it. The other stages of those pipelines keep theirs.
//
// A replacement is one pipeline for all stages. So a pipeline whose only
// replacement is that stage is reset, which builds nothing, and one that has
// another stage replaced as well is built again with what remains, which the
// Vulkan plugin can refuse for its limit like any replacement. The resets come
// first: they need no room, and each can free a place. On Vulkan the restore
// stops at the first pipeline that is refused to be built again; without a
// limit it goes on. The summary is filled as it goes, like the outcome of
// ReplaceTargets. For a worker, never the UI thread.
void RestoreShader(RtsrReplacementService& replacements,
                   uint64_t generation,
                   rtsr::RTSR_API api,
                   rtsr::RTSR_HASH shaderHash,
                   const std::string& bindingEntrypoint,
                   rtsr::RTSR_SHADER_STAGE stage,
                   const rtsr::SessionStore::SessionSnapshot& run,
                   const BatchControl& control,
                   RestoreSummary& summary);

// The lines of a report.

// "`<HASH>` (`<entry point>`)", which is how a report names a shader.
std::string ShaderName(rtsr::RTSR_HASH hash, std::string_view bindingEntrypoint);

// What follows the colon of a list item: a reason of one line on that line, a
// longer one as a block below it, which is the shape of what a compiler says.
std::string Explained(std::string_view reason);

void AppendCount(std::string& text, const char* what, size_t count);

// The pipelines of a batch counted by what became of them.
void AppendOutcome(std::string& text, const BatchOutcome& outcome);

// Why a batch or a restore stopped before its end. Nothing when it did not.
void AppendStopped(std::string& text, bool cancelled, const std::string& error);

// Why a pipeline of a batch was not replaced. Empty for one that was.
std::string OutcomeText(const PipelineResult& pipeline);

// A binding that was not applied, and the rest of its line in a report: the
// shader and the reason.
using NotApplied = std::tuple<rtsr::RTSR_ID, rtsr::RTSR_SHADER_STAGE, std::string>;

// The bindings a batch did not apply, and those it had to leave out before it
// started.
std::vector<NotApplied> NotAppliedBindings(const std::vector<BatchShader>& shaders,
                                           const BatchOutcome& outcome,
                                           const std::vector<SkippedBinding>& skipped);

// One line for each of them by pipeline and stage, under a heading. Nothing
// when there is none.
void AppendNotApplied(std::string& text, std::vector<NotApplied> bindings);

// The pipelines of a restore counted by what became of them.
void AppendRestoreOutcome(std::string& text, const RestoreSummary& summary);

// One line for every pipeline that still runs the replacement, with the
// reason, under a heading. Nothing when there is none.
void AppendNotRestored(std::string& text, const RestoreSummary& summary);

} // namespace gits::gui

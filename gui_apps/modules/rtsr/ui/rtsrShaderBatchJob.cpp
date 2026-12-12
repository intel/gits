// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "rtsr/ui/rtsrShaderBatchJob.h"
#include "rtsr/shared/rtsrCommon.h"
#include "rtsr/toolchain/rtsrShaderToolchain.h"
#include "rtsr/ui/rtsrText.h"

#include <cstdio>
#include <exception>
#include <set>
#include <system_error>
#include <utility>

namespace gits::gui {

namespace {

constexpr const char* NO_RUN = "No run is live.";

using Clock = std::chrono::steady_clock;

// When a step ended and how long it took, for its result.
template <typename Result>
void Stamp(Result& result, Clock::time_point started) {
  result.Ended = std::time(nullptr);
  result.Took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started);
}

// The lines a report begins with: the shader it is about, the run, and when
// the step ended.
template <typename Result>
std::string Heading(const char* title,
                    rtsr::RTSR_HASH shaderHash,
                    const std::string& bindingEntrypoint,
                    rtsr::RTSR_SHADER_STAGE stage,
                    const rtsr::SessionInfo& run,
                    const Result& result) {
  char took[32]{};
  std::snprintf(took, sizeof(took), "%.1f s", static_cast<double>(result.Took.count()) / 1000.0);

  std::string text = std::string("# ") + title + "\n\n";
  text += "- Shader: " + ShaderName(shaderHash, bindingEntrypoint) + ", " + StageText(stage) + "\n";
  if (!run.ApplicationName.empty()) {
    text += "- Run: " + run.ApplicationName + ", " + ApiText(run.UsedApi) + "\n";
  }
  text +=
      "- Ended: " + TimeText(result.Ended, "%Y-%m-%d %H:%M:%S", false) + ", after " + took + "\n";
  return text;
}

// The application keeps what it has put aside until the run ends, unless it
// is the Vulkan plugin, which lets go of it.
void AppendSuperseded(std::string& text, rtsr::RTSR_API api, size_t superseded) {
  if (!IsVulkan(api)) {
    AppendCount(text,
                "Replacements of this run that the application has put aside and keeps until "
                "the run ends, at least",
                superseded);
  }
}

} // namespace

struct RtsrShaderBatchJob::Prepared {
  // The run the edit was built in.
  uint64_t Generation{};
  // The edited shader alone, built for its stage.
  std::vector<BatchShader> Shaders;
  rtsr::RTSR_SHADER_STAGE Stage{rtsr::RTSR_SHADER_STAGE_UNKNOWN};
  bool Assembly{false};
  // What else the toolchain said of the edit.
  std::string Diagnostic;
};

RtsrShaderBatchJob::RtsrShaderBatchJob(const rtsr::SessionStore& store,
                                       RtsrReplacementService& replacements)
    : m_Store(store), m_Replacements(replacements) {}

RtsrShaderBatchJob::~RtsrShaderBatchJob() {
  Cancel();
  if (m_Worker.joinable()) {
    m_Worker.join();
  }
}

bool RtsrShaderBatchJob::Launch(Step step, std::function<void()> work) {
  // The worker of the step before has finished its work and is at most
  // returning.
  if (m_Worker.joinable()) {
    m_Worker.join();
  }
  m_Step = step;
  m_Cancel = false;
  m_Done = 0;
  m_Total = 0;
  try {
    m_Worker = std::thread(std::move(work));
  } catch (const std::system_error&) {
    return false;
  }
  return true;
}

void RtsrShaderBatchJob::Prepare(Request request) {
  if (m_Running.exchange(true)) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Prepared.reset();
    m_PrepareResult.reset();
    m_ApplyResult.reset();
    m_RestoreResult.reset();
    m_Discarded = false;
  }
  // Read here and not on the worker: a run that begins before the worker does
  // has another generation, and nothing is prepared for it.
  const uint64_t generation = m_Replacements.Generation();
  if (!Launch(Step::Prepare, [this, request = std::move(request), generation] {
        RunPrepare(request, generation);
      })) {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_PrepareResult = PrepareResult{.Error = "The build could not be started."};
    m_Running = false;
  }
}

void RtsrShaderBatchJob::Apply() {
  if (m_Running.exchange(true)) {
    return;
  }
  std::shared_ptr<const Prepared> prepared;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    prepared = std::exchange(m_Prepared, nullptr);
    m_ApplyResult.reset();
    m_Discarded = false;
  }
  if (prepared == nullptr) {
    m_Running = false;
    return;
  }
  const uint64_t generation = m_Replacements.Generation();
  if (!Launch(Step::Apply, [this, prepared, generation] { RunApply(*prepared, generation); })) {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_ApplyResult = ApplyResult{.Error = "Apply could not be started."};
    m_Running = false;
  }
}

void RtsrShaderBatchJob::Restore(rtsr::RTSR_HASH shaderHash,
                                 std::string bindingEntrypoint,
                                 rtsr::RTSR_SHADER_STAGE stage) {
  if (m_Running.exchange(true)) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Prepared.reset();
    m_PrepareResult.reset();
    m_ApplyResult.reset();
    m_RestoreResult.reset();
    m_Discarded = false;
  }
  const uint64_t generation = m_Replacements.Generation();
  if (!Launch(Step::Restore,
              [this, shaderHash, bindingEntrypoint = std::move(bindingEntrypoint), stage,
               generation] { RunRestore(shaderHash, bindingEntrypoint, stage, generation); })) {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_RestoreResult = RestoreResult{.Error = "The restore could not be started."};
    m_Running = false;
  }
}

void RtsrShaderBatchJob::Cancel() {
  m_Cancel = true;
}

void RtsrShaderBatchJob::Discard() {
  m_Cancel = true;
  std::lock_guard<std::mutex> lock(m_Mutex);
  m_Discarded = true;
  m_Prepared.reset();
  m_PrepareResult.reset();
  m_ApplyResult.reset();
  m_RestoreResult.reset();
}

bool RtsrShaderBatchJob::IsRunning() const {
  return m_Running;
}

RtsrShaderBatchJob::Step RtsrShaderBatchJob::CurrentStep() const {
  return m_Step;
}

RtsrShaderBatchJob::Counts RtsrShaderBatchJob::Progress() const {
  return {m_Done, m_Total};
}

std::optional<RtsrShaderBatchJob::PrepareResult> RtsrShaderBatchJob::TakePrepareResult() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  return std::exchange(m_PrepareResult, std::nullopt);
}

std::optional<RtsrShaderBatchJob::ApplyResult> RtsrShaderBatchJob::TakeApplyResult() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  return std::exchange(m_ApplyResult, std::nullopt);
}

std::optional<RtsrShaderBatchJob::RestoreResult> RtsrShaderBatchJob::TakeRestoreResult() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  return std::exchange(m_RestoreResult, std::nullopt);
}

rtsr::SessionStore::SessionSnapshot RtsrShaderBatchJob::Bindings() const {
  rtsr::SessionStore::SnapshotFilter filter;
  // The bindings are all that is looked at, so no shader is copied.
  filter.Stages.emplace();
  return m_Store.Snapshot(filter);
}

void RtsrShaderBatchJob::RunPrepare(const Request& request, uint64_t generation) {
  PrepareResult result;
  std::shared_ptr<const Prepared> prepared;
  try {
    const rtsr::SessionStore::SessionSnapshot run = Bindings();
    // The session's copy of the shader, which the edit is checked against.
    const std::optional<rtsr::SessionStore::ShaderBlob> original =
        m_Store.Shader(request.ShaderHash, request.BindingEntrypoint);
    if (!run.SessionOpen || m_Replacements.Generation() != generation) {
      result.Error = NO_RUN;
    } else if (!original.has_value() || request.Text == nullptr) {
      result.Error = "The shader is no longer a shader of the run.";
    } else {
      // What a single apply gives the toolchain, so that the edit is built
      // and checked the same way.
      RtsrReplacementService::ApplyRequest build;
      build.Stage = request.Stage;
      build.OriginalShaderHash = request.ShaderHash;
      build.D3DShaderVersion = request.D3DShaderVersion;
      build.EntrypointName = request.EntrypointName;
      build.Source = *request.Text;
      build.Assembly = request.Assembly;
      build.PlayerPath = request.PlayerPath;
      rtsr::ShaderCompileResult built =
          RtsrReplacementService::Build(build, *original, run.Session.UsedApi);
      if (!built) {
        result.BuildFailed = true;
        result.Error = built.Diagnostic.empty() ? "The shader could not be built."
                                                : std::move(built.Diagnostic);
      } else {
        BuiltStage stage;
        stage.Bytecode = std::make_shared<const std::vector<uint8_t>>(std::move(built.Bytecode));
        stage.Hash = rtsr::ComputeBytecodeHash(stage.Bytecode->data(), stage.Bytecode->size());
        stage.EntrypointName = std::move(built.EntrypointName);
        result.Diagnostic = std::move(built.Diagnostic);

        const auto edit = std::make_shared<Prepared>();
        edit->Generation = generation;
        edit->Stage = request.Stage;
        edit->Assembly = request.Assembly;
        edit->Diagnostic = result.Diagnostic;
        edit->Shaders.push_back(
            {request.ShaderHash, request.BindingEntrypoint, {{request.Stage, std::move(stage)}}});
        result.Preview = PreviewBatch(edit->Shaders, FindTargets(edit->Shaders, run),
                                      m_Replacements.ReplacedStages(),
                                      m_Replacements.SupersededReplacements(), run.Session.UsedApi);
        prepared = edit;
      }
    }
  } catch (const std::exception& error) {
    result.Error = error.what();
  } catch (...) {
    result.Error = "Unknown failure while the shader was built.";
  }
  if (!result.Error.empty()) {
    prepared.reset();
  }
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (!m_Discarded) {
      m_Prepared = std::move(prepared);
      m_PrepareResult = std::move(result);
    }
  }
  m_Running = false;
}

void RtsrShaderBatchJob::RunApply(const Prepared& prepared, uint64_t generation) {
  const Clock::time_point started = Clock::now();
  const BatchShader& shader = prepared.Shaders.front();
  ApplyResult result;
  result.BytecodeHash = shader.Built.at(prepared.Stage).Hash;
  result.Diagnostic = prepared.Diagnostic;
  rtsr::SessionInfo session;
  BatchTargets targets;
  BatchOutcome outcome;
  // Set once the targets were found. Until then nothing was attempted.
  bool found = false;
  try {
    const rtsr::SessionStore::SessionSnapshot run = Bindings();
    session = run.Session;
    if (!run.SessionOpen) {
      result.Error = NO_RUN;
    } else if (prepared.Generation != generation || m_Replacements.Generation() != generation) {
      // The run the edit was built in has ended, and another one may be live
      // by now. A run that ends later is noticed by the loop, where a
      // replacement is refused for a generation that is no longer current.
      result.Error = RUN_ENDED;
    } else {
      targets = FindTargets(prepared.Shaders, run);
      found = true;
      ReplaceTargets(m_Replacements, generation, run.Session.UsedApi, BatchScope::Run,
                     prepared.Shaders, targets.Targets, BatchControl{m_Cancel, m_Done, m_Total},
                     outcome);
    }
  } catch (const std::exception& error) {
    result.Error = error.what();
  } catch (...) {
    result.Error = "Unknown failure while the shader was applied.";
  }

  // What was replaced stays replaced and is reported, whatever happens to the
  // report.
  Stamp(result, started);
  try {
    result.Cancelled = outcome.Cancelled;
    if (result.Error.empty()) {
      result.Error = outcome.Error;
    }
    result.Replaced = outcome.Replaced;
    result.AlreadyApplied = outcome.AlreadyApplied;
    result.Refused = outcome.Refused;
    result.Gone = outcome.Gone;
    result.LeftOut = outcome.LeftOut;
    result.NotReached = outcome.NotReached;
    result.OtherStages = targets.OtherStages;
    std::set<rtsr::RTSR_ID> notReplaceable;
    for (const SkippedBinding& binding : targets.NotReplaceable) {
      notReplaceable.insert(binding.Pipeline);
    }
    result.NotReplaceable = notReplaceable.size();
    for (const PipelineResult& pipeline : outcome.Pipelines) {
      if (pipeline.Outcome == PipelineOutcome::Replaced) {
        result.Applied.push_back(pipeline.Pipeline);
      }
    }
    result.Superseded = m_Replacements.SupersededReplacements();

    std::string& text = result.Report;
    text = Heading("RTSR: an edited shader in every pipeline that uses it", shader.Hash,
                   shader.BindingEntrypoint, prepared.Stage, session, result);
    text += std::string("- Edit: ") + (prepared.Assembly ? "disassembly" : "source") + "\n";
    text += "\n## Apply\n\n";
    if (!found) {
      text += "Nothing was applied. " + result.Error + "\n";
    } else {
      AppendOutcome(text, outcome);
      AppendCount(text, "Pipelines that bind the shader at this stage and take no replacement",
                  result.NotReplaceable);
      AppendCount(text, "Bindings of the shader at another stage, left alone", result.OtherStages);
      AppendSuperseded(text, session.UsedApi, result.Superseded);
      AppendStopped(text, result.Cancelled, result.Error);
      AppendNotApplied(text, NotAppliedBindings(prepared.Shaders, outcome, targets.NotReplaceable));
    }
  } catch (...) {
    result.Report.clear();
  }
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (!m_Discarded) {
      m_ApplyResult = std::move(result);
    }
  }
  m_Running = false;
}

void RtsrShaderBatchJob::RunRestore(rtsr::RTSR_HASH shaderHash,
                                    const std::string& bindingEntrypoint,
                                    rtsr::RTSR_SHADER_STAGE stage,
                                    uint64_t generation) {
  const Clock::time_point started = Clock::now();
  RestoreResult result;
  rtsr::SessionInfo session;
  RestoreSummary summary;
  // Set once the run was looked at. Until then nothing was attempted.
  bool found = false;
  try {
    const rtsr::SessionStore::SessionSnapshot run = Bindings();
    session = run.Session;
    if (!run.SessionOpen) {
      result.Error = NO_RUN;
    } else if (m_Replacements.Generation() != generation) {
      result.Error = RUN_ENDED;
    } else {
      found = true;
      RestoreShader(m_Replacements, generation, run.Session.UsedApi, shaderHash, bindingEntrypoint,
                    stage, run, BatchControl{m_Cancel, m_Done, m_Total}, summary);
    }
  } catch (const std::exception& error) {
    result.Error = error.what();
  } catch (...) {
    result.Error = "Unknown failure while the shader was restored.";
  }

  // What was restored stays restored and is reported, whatever happens to the
  // report.
  Stamp(result, started);
  try {
    result.Cancelled = summary.Cancelled;
    if (result.Error.empty()) {
      result.Error = summary.Error;
    }
    result.Reset = summary.Reset;
    result.Rebuilt = summary.Rebuilt;
    result.AlreadyRestored = summary.AlreadyRestored;
    result.Refused = summary.Refused;
    result.Gone = summary.Gone;
    result.NotReached = summary.NotReached;
    for (const PipelineRestore& pipeline : summary.Pipelines) {
      if (pipeline.Outcome == RestoreOutcome::Reset ||
          pipeline.Outcome == RestoreOutcome::Rebuilt ||
          pipeline.Outcome == RestoreOutcome::AlreadyRestored) {
        result.Restored.push_back(pipeline.Pipeline);
      }
    }
    result.Superseded = m_Replacements.SupersededReplacements();

    std::string& text = result.Report;
    text = Heading("RTSR: a shader restored in every pipeline that uses it", shaderHash,
                   bindingEntrypoint, stage, session, result);
    text += "\n## Restore\n\n";
    if (!found) {
      text += "Nothing was restored. " + result.Error + "\n";
    } else {
      AppendRestoreOutcome(text, summary);
      AppendSuperseded(text, session.UsedApi, result.Superseded);
      AppendStopped(text, result.Cancelled, result.Error);
      AppendNotRestored(text, summary);
    }
  } catch (...) {
    result.Report.clear();
  }
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (!m_Discarded) {
      m_RestoreResult = std::move(result);
    }
  }
  m_Running = false;
}

} // namespace gits::gui

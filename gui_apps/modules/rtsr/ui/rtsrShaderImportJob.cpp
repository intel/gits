// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "rtsr/ui/rtsrShaderImportJob.h"
#include "rtsr/shared/rtsrCommon.h"
#include "rtsr/toolchain/rtsrShaderToolchain.h"
#include "rtsr/ui/rtsrEvents.h"
#include "rtsr/ui/rtsrShaderFile.h"
#include "rtsr/ui/rtsrText.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>

namespace gits::gui {

namespace {

using Scope = RtsrShaderImportJob::Scope;

// What the check made of one row of the manifest.
struct CheckedShader {
  enum class Kind {
    Unchanged,
    // Edited, and built.
    Ready,
    Problem
  };

  Kind State{Kind::Unchanged};
  // The form that was edited and its file, as the manifest names it. With a
  // problem, what the problem is about; no file when that is several.
  ShaderForm Form{ShaderForm::Source};
  std::string File;
  // Why it is a problem. For a ready shader, what else the toolchain said.
  std::string Diagnostic;
  // Ready only: the edited text.
  std::shared_ptr<const std::string> Text;
};

// What Apply did, for the report. A shader is named by its row of the
// manifest.
struct ApplyDetails {
  rtsr::SessionInfo Run;
  // Set once the pipelines to replace were found in the run. Until then
  // nothing was attempted.
  bool Matched{false};
  BatchOutcome Outcome;
  // Bindings of a ready shader that Apply had to leave out before it started.
  // Under the scope of the manifest, those it lists that are not of the run.
  // Under the scope of the run, those of a pipeline that takes no replacement.
  std::vector<SkippedBinding> Skipped;
  // Under the scope of the manifest: pipelines of the run that bind a ready
  // shader where the manifest does not list it. They are counted, and left
  // alone.
  size_t OtherPipelines{};
};

const char* FormText(ShaderForm form) {
  switch (form) {
  case ShaderForm::Source:
    return "source";
  case ShaderForm::Disassembly:
    return "disassembly";
  case ShaderForm::Bytecode:
    return "bytecode";
  case ShaderForm::Original:
    return "original source";
  }
  return "";
}

void AppendLine(std::string& text, const std::string& line) {
  if (line.empty()) {
    return;
  }
  if (!text.empty() && text.back() != '\n') {
    text += '\n';
  }
  text += line;
}

// Builds an edited shader once for every stage the manifest binds it at,
// which is a single stage for nearly every shader, into batch. All it is built
// from is the folder's: the text, and as the original the bytecode file, which
// the check has found to be the shader the manifest describes.
void Build(const ImportManifest& manifest,
           const ImportedShader& shader,
           const ShaderEdit& edit,
           const std::string& bytecode,
           const std::filesystem::path& playerPath,
           CheckedShader& checked,
           BatchShader& batch) {
  const rtsr::SessionStore::ShaderBlob original{
      shader.BytecodeType, shader.BindingEntrypoint, shader.D3DShaderVersion,
      std::vector<uint8_t>(bytecode.begin(), bytecode.end())};
  const bool assembly = edit.Form == ShaderForm::Disassembly;
  checked.Form = edit.Form;
  checked.File = edit.File;

  for (const ImportedBinding& binding : shader.BoundAt) {
    if (batch.Built.find(binding.Stage) != batch.Built.end()) {
      continue;
    }

    rtsr::ShaderCompileInput input;
    input.Stage = binding.Stage;
    input.D3DShaderVersion = shader.D3DShaderVersion;
    // An assembled shader keeps the entry point of its binding. Compiled
    // source has the one its reconstruction gave it.
    input.EntrypointName = assembly ? shader.BindingEntrypoint : shader.SourceEntrypoint;
    input.OriginalEntrypointName = shader.BindingEntrypoint;
    input.Source = *edit.Text;
    input.TargetApi = manifest.Api;
    rtsr::ShaderCompileResult built = rtsr::BuildReplacement(input, assembly, original, playerPath);
    if (!built) {
      checked.State = CheckedShader::Kind::Problem;
      checked.Diagnostic =
          built.Diagnostic.empty() ? "The shader could not be built." : std::move(built.Diagnostic);
      batch.Built.clear();
      return;
    }
    // Two stages usually get the same remarks.
    if (checked.Diagnostic.find(built.Diagnostic) == std::string::npos) {
      AppendLine(checked.Diagnostic, built.Diagnostic);
    }
    BuiltStage stage;
    stage.Bytecode = std::make_shared<const std::vector<uint8_t>>(std::move(built.Bytecode));
    stage.Hash = rtsr::ComputeBytecodeHash(stage.Bytecode->data(), stage.Bytecode->size());
    stage.EntrypointName = std::move(built.EntrypointName);
    batch.Built.emplace(binding.Stage, std::move(stage));
  }
  checked.State = CheckedShader::Kind::Ready;
  checked.Text = edit.Text;
}

const char* MatchText(BindingMatch match) {
  switch (match) {
  case BindingMatch::NotInRun:
    return "The run has no pipeline of this id.";
  case BindingMatch::OtherPipeline:
    return "The run's pipeline of this id is another one: its type, its state or its shader at "
           "this stage is not what the manifest lists.";
  case BindingMatch::NotReplaceable:
    return "The pipeline takes no replacement.";
  case BindingMatch::Target:
    break;
  }
  return "";
}

// The pipelines to replace under the scope of the manifest, by id: those of
// the run that are what the manifest describes, each with the stages to
// replace and the shaders that replace them. A binding of a ready shader that
// is not one of the run is noted in details instead, and so is how many other
// pipelines of the run bind such a shader.
std::vector<BatchTarget> MatchRun(const ImportManifest& manifest,
                                  const std::vector<CheckedShader>& shaders,
                                  const rtsr::SessionStore::SessionSnapshot& run,
                                  ApplyDetails& details) {
  std::map<rtsr::RTSR_ID, std::vector<TargetStage>> stages;
  // The ready shaders by what a pipeline binds: a hash and an entry point.
  std::map<std::pair<rtsr::RTSR_HASH, std::string_view>, size_t> ready;
  for (size_t row = 0; row < manifest.Shaders.size(); ++row) {
    if (shaders[row].State != CheckedShader::Kind::Ready) {
      continue;
    }
    const ImportedShader& shader = manifest.Shaders[row];
    ready.emplace(std::pair{shader.Hash, std::string_view(shader.BindingEntrypoint)}, row);
    for (const ImportedBinding& binding : shader.BoundAt) {
      const BindingMatch match = MatchBinding(manifest, shader, binding, run);
      if (match == BindingMatch::Target) {
        // A stage binds one shader, so no second row can claim it.
        stages[binding.Pipeline].push_back({binding.Stage, row});
      } else {
        details.Skipped.push_back({binding.Pipeline, binding.Stage, row, MatchText(match)});
      }
    }
  }
  // The pipelines are in the order of their ids. The stages of each get the
  // order of the stages, whatever shader each belongs to. Each pipeline has to
  // be the one the manifest describes when its turn comes, and the run's
  // pipeline that matched it, not one that is created since and takes its id.
  std::vector<BatchTarget> targets;
  targets.reserve(stages.size());
  for (auto& [pipelineId, replaced] : stages) {
    const auto matched = std::lower_bound(
        run.Pipelines.begin(), run.Pipelines.end(), pipelineId,
        [](const rtsr::PipelineRecord& record, rtsr::RTSR_ID id) { return record.Id < id; });
    if (matched == run.Pipelines.end() || matched->Id != pipelineId) {
      continue;
    }
    std::sort(replaced.begin(), replaced.end(),
              [](const TargetStage& a, const TargetStage& b) { return a.Stage < b.Stage; });
    const ImportedPipeline& exported = manifest.Pipelines.at(pipelineId);
    targets.push_back(
        {pipelineId, matched->Incarnation, exported.Type, exported.StateHash, std::move(replaced)});
  }

  // An edited shader replaces the original only where the manifest lists it.
  // Where else the run binds it is counted, so that the report can say so.
  for (const rtsr::PipelineRecord& pipeline : run.Pipelines) {
    const bool elsewhere = std::any_of(
        pipeline.Stages.begin(), pipeline.Stages.end(), [&](const rtsr::PipelineStage& stage) {
          const auto shader =
              ready.find({stage.BytecodeHash, std::string_view(stage.EntrypointName)});
          if (shader == ready.end()) {
            return false;
          }
          const auto& listed = manifest.Shaders[shader->second].BoundAt;
          return !std::binary_search(listed.begin(), listed.end(),
                                     ImportedBinding{pipeline.Id, stage.Stage});
        });
    if (elsewhere) {
      ++details.OtherPipelines;
    }
  }
  return targets;
}

std::string ShaderName(const ImportedShader& shader) {
  return gui::ShaderName(shader.Hash, shader.BindingEntrypoint);
}

// The bindings of a shader as the report lists them: by stage, then by
// pipeline.
std::string BindingsText(const std::vector<ImportedBinding>& bindings) {
  std::map<rtsr::RTSR_SHADER_STAGE, std::vector<rtsr::RTSR_ID>> stages;
  for (const ImportedBinding& binding : bindings) {
    stages[binding.Stage].push_back(binding.Pipeline);
  }
  std::string text;
  for (const auto& [stage, pipelines] : stages) {
    if (!text.empty()) {
      text += "; ";
    }
    text += StageText(stage);
    text += pipelines.size() == 1 ? " of pipeline " : " of pipelines ";
    for (size_t i = 0; i < pipelines.size(); ++i) {
      if (i != 0) {
        text += ", ";
      }
      text += std::to_string(pipelines[i]);
    }
  }
  return text;
}

// The report of a check: where the folder is and what it was exported from,
// the counts, every shader with a problem and why, and every shader that is
// ready with the bindings the manifest lists for it. A function of the folder
// alone, so two checks of the same content give the same report.
std::string CheckReport(const std::filesystem::path& folder,
                        const ImportManifest& manifest,
                        const std::vector<CheckedShader>& shaders,
                        const RtsrShaderImportJob::CheckResult& result) {
  std::string text = "# RTSR shader import\n\n";
  text += "- Folder: `" + PathText(folder) + "`\n";
  text += "- Exported from: " + manifest.Application + ", " + ApiText(manifest.Api) + ", at " +
          manifest.ExportedAt + "\n";
  if (!manifest.Complete) {
    text += "- The export was cancelled, so the folder holds only a part of its run.\n";
  }

  text += "\n## Check\n\n";
  AppendCount(text, "Shaders in the manifest", result.Shaders);
  AppendCount(text, "Unchanged", result.Unchanged);
  AppendCount(text, "Edited and ready to apply", result.Ready);
  AppendCount(text, "With a problem, and not applied", result.Problems);

  if (result.Problems != 0) {
    text += "\n### Problems\n\n";
    for (size_t row = 0; row < shaders.size(); ++row) {
      const CheckedShader& shader = shaders[row];
      if (shader.State != CheckedShader::Kind::Problem) {
        continue;
      }
      text += "- " + ShaderName(manifest.Shaders[row]);
      if (!shader.File.empty()) {
        text += ", `" + shader.File + "`";
      }
      text += ":" + Explained(shader.Diagnostic);
    }
  }

  if (result.Ready != 0) {
    text += "\n### Ready to apply\n\n";
    for (size_t row = 0; row < shaders.size(); ++row) {
      const CheckedShader& shader = shaders[row];
      if (shader.State != CheckedShader::Kind::Ready) {
        continue;
      }
      text += "- " + ShaderName(manifest.Shaders[row]) + ", `" + shader.File + "` (" +
              FormText(shader.Form) + "): " + BindingsText(manifest.Shaders[row].BoundAt) + "\n";
      if (!shader.Diagnostic.empty()) {
        text += "  The toolchain also said:" + Explained(shader.Diagnostic);
      }
    }
  }
  return text;
}

// What Apply adds to the report of the check: the run and the scope, the
// counts, and every binding that was not applied with the reason. shaders are
// the rows of the manifest as a batch takes them.
std::string ApplyReport(const std::vector<BatchShader>& shaders,
                        const ApplyDetails& details,
                        const RtsrShaderImportJob::ApplyResult& result) {
  std::string text = "\n## Apply\n\n";
  if (!details.Matched) {
    return text + "Nothing was applied. " + result.Error + "\n";
  }

  const bool listed = result.ApplyScope == Scope::Manifest;
  text += "- Run: " + details.Run.ApplicationName + ", " + ApiText(details.Run.UsedApi) + "\n";
  text += std::string("- Scope: ") +
          (listed ? "the bindings the manifest lists"
                  : "every pipeline of the run that binds an edited shader") +
          "\n";
  AppendOutcome(text, details.Outcome);
  if (listed) {
    AppendCount(text, "Bindings of the manifest that this run does not have", result.Unmatched);
    AppendCount(text,
                "Other pipelines of this run that bind an edited shader, left alone because the "
                "manifest does not list them for it",
                details.OtherPipelines);
  } else {
    AppendCount(text, "Pipelines that bind an edited shader and take no replacement",
                result.NotReplaceable);
    AppendCount(text,
                "Bindings of an edited shader at a stage the manifest does not bind it at, left "
                "alone",
                result.OtherStages);
  }
  AppendStopped(text, result.Cancelled, result.Error);
  // One line for every binding that was not applied, by pipeline and stage.
  AppendNotApplied(text, NotAppliedBindings(shaders, details.Outcome, details.Skipped));
  return text;
}

// Tells the panel, on the UI thread, that the step has ended and what it left
// waits to be taken.
void PublishFinished() {
  RtsrEvent event;
  event.EventType = RtsrEvent::Type::JobFinished;
  EventBus::GetInstance().publish<RtsrEvent>(event);
}

} // namespace

struct RtsrShaderImportJob::Checked {
  std::filesystem::path Folder;
  ImportManifest Manifest;
  // Parallel to Manifest.Shaders.
  std::vector<CheckedShader> Shaders;
  // The rows as a batch takes them, parallel as well. A ready shader has its
  // bytecode for each stage the manifest binds it at; any other has none, and
  // replaces nothing.
  std::vector<BatchShader> Batch;
  // The report of the check, which Apply adds its part to.
  std::string Report;
};

RtsrShaderImportJob::RtsrShaderImportJob(const rtsr::SessionStore& store,
                                         RtsrReplacementService& replacements)
    : m_Store(store), m_Replacements(replacements) {}

RtsrShaderImportJob::~RtsrShaderImportJob() {
  Cancel();
  if (m_Worker.joinable()) {
    m_Worker.join();
  }
}

bool RtsrShaderImportJob::Launch(std::function<void()> step) {
  // The worker of the step before has finished its work and is at most
  // returning.
  if (m_Worker.joinable()) {
    m_Worker.join();
  }
  m_Cancel = false;
  m_Done = 0;
  m_Total = 0;
  try {
    m_Worker = std::thread(std::move(step));
  } catch (const std::system_error&) {
    return false;
  }
  return true;
}

void RtsrShaderImportJob::Check(std::filesystem::path folder, std::filesystem::path playerPath) {
  if (m_Running.exchange(true)) {
    return;
  }
  m_Applying = false;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Checked.reset();
    m_CheckResult.reset();
    m_ApplyResult.reset();
    m_Discarded = false;
  }
  if (!Launch([this, folder, playerPath] { RunCheck(folder, playerPath); })) {
    {
      std::lock_guard<std::mutex> lock(m_Mutex);
      m_CheckResult =
          CheckResult{.Folder = std::move(folder), .Error = "The check could not be started."};
    }
    m_Running = false;
    PublishFinished();
  }
}

void RtsrShaderImportJob::Apply(Scope scope) {
  if (m_Running.exchange(true)) {
    return;
  }
  std::shared_ptr<const Checked> checked;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    checked = m_Checked;
    m_ApplyResult.reset();
    m_Discarded = false;
  }
  if (checked == nullptr) {
    m_Running = false;
    return;
  }
  m_Applying = true;
  // Read here and not on the worker: a run that begins before the worker does
  // has another generation, and nothing is replaced in it.
  const uint64_t generation = m_Replacements.Generation();
  if (!Launch([this, checked, scope, generation] { RunApply(*checked, scope, generation); })) {
    {
      std::lock_guard<std::mutex> lock(m_Mutex);
      m_ApplyResult = ApplyResult{.ApplyScope = scope, .Error = "Apply could not be started."};
    }
    m_Running = false;
    PublishFinished();
  }
}

std::optional<BatchPreview> RtsrShaderImportJob::Preview() {
  std::shared_ptr<const Checked> checked;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    checked = m_Checked;
  }
  if (m_Running || checked == nullptr) {
    return std::nullopt;
  }
  const rtsr::SessionStore::SessionSnapshot run = Bindings();
  if (!run.SessionOpen || run.Session.UsedApi != checked->Manifest.Api) {
    return std::nullopt;
  }
  return PreviewBatch(checked->Batch, FindTargets(checked->Batch, run),
                      m_Replacements.ReplacedStages(), m_Replacements.SupersededReplacements(),
                      run.Session.UsedApi);
}

rtsr::SessionStore::SessionSnapshot RtsrShaderImportJob::Bindings() const {
  rtsr::SessionStore::SnapshotFilter filter;
  // The bindings are all that is matched, so no shader is copied.
  filter.Stages.emplace();
  return m_Store.Snapshot(filter);
}

void RtsrShaderImportJob::Cancel() {
  m_Cancel = true;
}

void RtsrShaderImportJob::Discard() {
  m_Cancel = true;
  std::lock_guard<std::mutex> lock(m_Mutex);
  m_Discarded = true;
  m_Checked.reset();
  m_CheckResult.reset();
  m_ApplyResult.reset();
}

bool RtsrShaderImportJob::IsRunning() const {
  return m_Running;
}

bool RtsrShaderImportJob::IsApplying() const {
  return m_Applying;
}

RtsrShaderImportJob::Counts RtsrShaderImportJob::Progress() const {
  return {m_Done, m_Total};
}

std::optional<RtsrShaderImportJob::CheckResult> RtsrShaderImportJob::TakeCheckResult() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  return std::exchange(m_CheckResult, std::nullopt);
}

std::optional<RtsrShaderImportJob::ApplyResult> RtsrShaderImportJob::TakeApplyResult() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  return std::exchange(m_ApplyResult, std::nullopt);
}

void RtsrShaderImportJob::RunCheck(const std::filesystem::path& folder,
                                   const std::filesystem::path& playerPath) {
  CheckResult result;
  result.Folder = folder;
  std::shared_ptr<const Checked> checked;
  try {
    checked = CheckFolder(folder, playerPath, result);
  } catch (const std::exception& error) {
    result.Error = error.what();
  } catch (...) {
    result.Error = "Unknown shader import failure.";
  }
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (!m_Discarded) {
      m_Checked = std::move(checked);
      m_CheckResult = std::move(result);
    }
  }
  m_Running = false;
  PublishFinished();
}

std::shared_ptr<const RtsrShaderImportJob::Checked> RtsrShaderImportJob::CheckFolder(
    const std::filesystem::path& folder,
    const std::filesystem::path& playerPath,
    CheckResult& result) {
  ImportManifestResult read = ReadImportManifest(folder);
  if (!read.Error.empty()) {
    result.Error = std::move(read.Error);
    return nullptr;
  }

  const auto checked = std::make_shared<Checked>();
  checked->Folder = folder;
  checked->Manifest = std::move(read.Manifest);
  const ImportManifest& manifest = checked->Manifest;
  checked->Shaders.resize(manifest.Shaders.size());
  checked->Batch.reserve(manifest.Shaders.size());
  for (const ImportedShader& shader : manifest.Shaders) {
    checked->Batch.push_back({shader.Hash, shader.BindingEntrypoint, {}});
  }
  result.Shaders = manifest.Shaders.size();
  m_Total = manifest.Shaders.size();

  for (size_t first = 0; first < manifest.Shaders.size();) {
    // The rows of one bytecode follow each other. Its bytecode file, its
    // original source and its disassembly are theirs in common, and are read
    // once for all of them.
    size_t end = first + 1;
    while (end < manifest.Shaders.size() &&
           manifest.Shaders[end].Hash == manifest.Shaders[first].Hash) {
      ++end;
    }
    const ImportedFileState bytecode = ReadImportedBytecode(manifest.Shaders[first].Bytecode);
    std::optional<ImportedFileState> original;
    std::optional<ImportedFileState> disassembly;

    for (size_t row = first; row < end; ++row) {
      // A cancelled check leaves the folder unchecked.
      if (m_Cancel) {
        result.Cancelled = true;
        return nullptr;
      }
      const ImportedShader& shader = manifest.Shaders[row];
      if (shader.Original.has_value() && !original.has_value()) {
        original = ReadImportedText(*shader.Original);
      }
      if (shader.Disassembly.has_value() && !disassembly.has_value()) {
        disassembly = ReadImportedText(*shader.Disassembly);
      }
      std::optional<ImportedFileState> source;
      if (shader.Source.has_value()) {
        source = ReadImportedText(*shader.Source);
      }
      const ShaderEdit edit =
          ClassifyShader(shader, bytecode, shader.Original.has_value() ? &*original : nullptr,
                         shader.Disassembly.has_value() ? &*disassembly : nullptr,
                         source.has_value() ? &*source : nullptr);
      if (edit.SourceChanged) {
        result.EditedFiles.push_back(
            {shader.Hash, shader.BindingEntrypoint, ShaderForm::Source, shader.Source->Path});
      }
      if (edit.DisassemblyChanged) {
        result.EditedFiles.push_back({shader.Hash, shader.BindingEntrypoint,
                                      ShaderForm::Disassembly, shader.Disassembly->Path});
      }

      CheckedShader& entry = checked->Shaders[row];
      switch (edit.State) {
      case ShaderEdit::Kind::Unchanged:
        ++result.Unchanged;
        break;
      case ShaderEdit::Kind::Problem:
        entry.State = CheckedShader::Kind::Problem;
        entry.Form = edit.Form;
        entry.File = edit.File;
        entry.Diagnostic = edit.Reason;
        ++result.Problems;
        break;
      case ShaderEdit::Kind::Edited:
        Build(manifest, shader, edit, bytecode.Content, playerPath, entry, checked->Batch[row]);
        ++(entry.State == CheckedShader::Kind::Ready ? result.Ready : result.Problems);
        break;
      }
      ++m_Done;
    }
    first = end;
  }

  checked->Report = CheckReport(folder, manifest, checked->Shaders, result);
  result.Report = checked->Report;
  result.ReportWritten = WriteFile(folder / REPORT_FILE, result.Report);
  return checked;
}

void RtsrShaderImportJob::RunApply(const Checked& checked, Scope scope, uint64_t generation) {
  const ImportManifest& manifest = checked.Manifest;
  ApplyResult result;
  result.ApplyScope = scope;
  ApplyDetails details;
  const BatchOutcome& outcome = details.Outcome;
  try {
    const rtsr::SessionStore::SessionSnapshot run = Bindings();
    details.Run = run.Session;

    if (!run.SessionOpen) {
      result.Error = "No run is live.";
    } else if (m_Replacements.Generation() != generation) {
      // The run Apply was called in has ended, and another one may be live by
      // now. None of its pipelines is matched. A run that ends later is
      // noticed while the pipelines are replaced, where a replacement is
      // refused for a generation that is no longer the current one.
      result.Error = RUN_ENDED;
    } else if (run.Session.UsedApi != manifest.Api) {
      result.Error = std::string("The folder was exported from a ") + ApiText(manifest.Api) +
                     " run, and this run is " + ApiText(run.Session.UsedApi) + ".";
    } else {
      // The pipelines to replace: those the manifest lists, as it describes
      // them, or those the run has, as the run describes them.
      std::vector<BatchTarget> targets;
      if (scope == Scope::Manifest) {
        targets = MatchRun(manifest, checked.Shaders, run, details);
        result.Unmatched = details.Skipped.size();
      } else {
        BatchTargets found = FindTargets(checked.Batch, run);
        targets = std::move(found.Targets);
        details.Skipped = std::move(found.NotReplaceable);
        std::set<rtsr::RTSR_ID> notReplaceable;
        for (const SkippedBinding& binding : details.Skipped) {
          notReplaceable.insert(binding.Pipeline);
        }
        result.NotReplaceable = notReplaceable.size();
        result.OtherStages = found.OtherStages;
      }
      details.Matched = true;
      ReplaceTargets(m_Replacements, generation, run.Session.UsedApi,
                     scope == Scope::Manifest ? BatchScope::Listed : BatchScope::Run, checked.Batch,
                     targets, BatchControl{m_Cancel, m_Done, m_Total}, details.Outcome);
    }
  } catch (const std::exception& error) {
    result.Error = error.what();
  } catch (...) {
    result.Error = "Unknown shader import failure.";
  }

  // What was replaced stays replaced and is reported, whatever happens to the
  // report.
  result.Ended = std::time(nullptr);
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
    for (const PipelineResult& pipeline : outcome.Pipelines) {
      if (pipeline.Outcome != PipelineOutcome::Replaced) {
        continue;
      }
      for (const TargetStage& stage : pipeline.Stages) {
        const CheckedShader& shader = checked.Shaders[stage.Shader];
        result.Applied.push_back({pipeline.Pipeline, stage.Stage, shader.Form, shader.Text,
                                  checked.Batch[stage.Shader].Built.at(stage.Stage).Hash});
      }
    }
    result.Report = checked.Report + ApplyReport(checked.Batch, details, result);
    result.ReportWritten = WriteFile(checked.Folder / REPORT_FILE, result.Report);
  } catch (...) {
    result.ReportWritten = false;
  }
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (!m_Discarded) {
      m_ApplyResult = std::move(result);
    }
  }
  m_Running = false;
  PublishFinished();
}

} // namespace gits::gui

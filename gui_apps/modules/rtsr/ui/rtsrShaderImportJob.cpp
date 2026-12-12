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
#include "rtsr/ui/rtsrShaderFile.h"
#include "rtsr/ui/rtsrText.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>

namespace gits::gui {

namespace {

constexpr const char* RUN_ENDED = "The run ended before every pipeline had its turn.";

// What an edited shader was built into for one stage.
struct BuiltStage {
  std::shared_ptr<const std::vector<uint8_t>> Bytecode;
  // Its hash, by which the replacement service names what a stage runs.
  rtsr::RTSR_HASH Hash{};
  // The entry point of that bytecode, which the rebuilt pipeline names.
  std::string EntrypointName;
};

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
  // Ready only: the edited text, and its bytecode for each stage the manifest
  // binds the shader at.
  std::shared_ptr<const std::string> Text;
  std::map<rtsr::RTSR_SHADER_STAGE, BuiltStage> Built;
};

// How Apply ended for a pipeline it meant to replace.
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
  // Apply stopped before its turn.
  NotReached
};

// A stage to replace, and the row of the manifest whose shader replaces it.
struct TargetStage {
  rtsr::RTSR_SHADER_STAGE Stage{rtsr::RTSR_SHADER_STAGE_UNKNOWN};
  size_t Shader{};
};

struct PipelineResult {
  rtsr::RTSR_ID Pipeline{};
  std::vector<TargetStage> Stages;
  PipelineOutcome Outcome{PipelineOutcome::NotReached};
  // What the replacement service said of a pipeline it did not replace.
  std::string Diagnostic;
};

// A binding of a ready shader that is not one of the run.
struct UnmatchedBinding {
  size_t Shader{};
  ImportedBinding Binding;
  BindingMatch Match{BindingMatch::NotInRun};
};

// What Apply did, for the report.
struct ApplyDetails {
  rtsr::SessionInfo Run;
  // Set once the manifest's bindings were matched to the run. Until then
  // nothing was attempted.
  bool Matched{false};
  // By id, which is the order they were replaced in.
  std::vector<PipelineResult> Pipelines;
  std::vector<UnmatchedBinding> Unmatched;
  // Pipelines of the run that bind a ready shader where the manifest does not
  // list it. They are counted, and left alone.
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

bool IsVulkan(rtsr::RTSR_API api) {
  return api >= rtsr::RTSR_API_VULKAN_1_0 && api <= rtsr::RTSR_API_VULKAN_1_3;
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
// which is a single stage for nearly every shader. All it is built from is the
// folder's: the text, and as the original the bytecode file, which the check
// has found to be the shader the manifest describes.
void Build(const ImportManifest& manifest,
           const ImportedShader& shader,
           const ShaderEdit& edit,
           const std::string& bytecode,
           const std::filesystem::path& playerPath,
           CheckedShader& checked) {
  const rtsr::SessionStore::ShaderBlob original{
      shader.BytecodeType, shader.BindingEntrypoint, shader.D3DShaderVersion,
      std::vector<uint8_t>(bytecode.begin(), bytecode.end())};
  const bool assembly = edit.Form == ShaderForm::Disassembly;
  checked.Form = edit.Form;
  checked.File = edit.File;

  for (const ImportedBinding& binding : shader.BoundAt) {
    if (checked.Built.find(binding.Stage) != checked.Built.end()) {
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
      checked.Built.clear();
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
    checked.Built.emplace(binding.Stage, std::move(stage));
  }
  checked.State = CheckedShader::Kind::Ready;
  checked.Text = edit.Text;
}

// The pipelines to replace, by id, each with the stages to replace and the
// shaders that replace them. A binding of a ready shader that is not one of
// the run is noted in details instead.
std::map<rtsr::RTSR_ID, std::vector<TargetStage>> MatchRun(
    const ImportManifest& manifest,
    const std::vector<CheckedShader>& shaders,
    const rtsr::SessionStore::SessionSnapshot& run,
    ApplyDetails& details) {
  std::map<rtsr::RTSR_ID, std::vector<TargetStage>> targets;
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
        targets[binding.Pipeline].push_back({binding.Stage, row});
      } else {
        details.Unmatched.push_back({row, binding, match});
      }
    }
  }
  // The pipelines are in the order of their ids. The stages of each get the
  // order of the stages, whatever shader each belongs to.
  for (auto& target : targets) {
    std::sort(target.second.begin(), target.second.end(),
              [](const TargetStage& a, const TargetStage& b) { return a.Stage < b.Stage; });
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
  return "`" + HashText(shader.Hash) + "` (`" + shader.BindingEntrypoint + "`)";
}

// What follows the colon of a list item in the report: a reason of one line on
// that line, a longer one as a block below it, which is the shape of what a
// compiler says.
std::string Explained(std::string_view reason) {
  while (!reason.empty() && (reason.back() == '\n' || reason.back() == '\r')) {
    reason.remove_suffix(1);
  }
  if (reason.find('\n') == std::string_view::npos) {
    return " " + std::string(reason) + "\n";
  }

  std::string block = "\n\n  ```\n";
  for (size_t begin = 0; begin <= reason.size();) {
    const size_t end = std::min(reason.find('\n', begin), reason.size());
    std::string_view line = reason.substr(begin, end - begin);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    block += "  ";
    block += line;
    block += '\n';
    begin = end + 1;
  }
  block += "  ```\n";
  return block;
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

void AppendCount(std::string& text, const char* what, size_t count) {
  text += std::string("- ") + what + ": " + std::to_string(count) + "\n";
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

std::string OutcomeText(const PipelineResult& pipeline) {
  switch (pipeline.Outcome) {
  case PipelineOutcome::Refused:
    return "The application could not rebuild the pipeline with it, and says why in the "
           "player's log. " +
           pipeline.Diagnostic;
  case PipelineOutcome::Gone:
    return pipeline.Diagnostic;
  case PipelineOutcome::LeftOut:
    return "Left out: the application keeps at most " +
           std::to_string(rtsr::MAX_RETAINED_VULKAN_REPLACEMENTS_PER_DEVICE) +
           " replaced pipelines of a Vulkan device.";
  case PipelineOutcome::NotReached:
    return "Not reached: Apply stopped before its turn.";
  case PipelineOutcome::Replaced:
  case PipelineOutcome::AlreadyApplied:
    break;
  }
  return {};
}

// What Apply adds to the report of the check: the run, the counts, and every
// binding that was not applied with the reason.
std::string ApplyReport(const ImportManifest& manifest,
                        const ApplyDetails& details,
                        const RtsrShaderImportJob::ApplyResult& result) {
  std::string text = "\n## Apply\n\n";
  if (!details.Matched) {
    return text + "Nothing was applied. " + result.Error + "\n";
  }

  text += "- Run: " + details.Run.ApplicationName + ", " + ApiText(details.Run.UsedApi) + "\n";
  AppendCount(text, "Pipelines replaced", result.Replaced);
  AppendCount(text, "Pipelines that ran these shaders already", result.AlreadyApplied);
  AppendCount(text, "Pipelines the application could not rebuild", result.Refused);
  AppendCount(text, "Pipelines that went away or changed before their turn", result.Gone);
  AppendCount(text, "Pipelines left out at the Vulkan replacement limit", result.LeftOut);
  AppendCount(text, "Pipelines not reached", result.NotReached);
  AppendCount(text, "Bindings of the manifest that this run does not have", result.Unmatched);
  AppendCount(text,
              "Other pipelines of this run that bind an edited shader, left alone because the "
              "manifest does not list them for it",
              details.OtherPipelines);
  if (result.Cancelled) {
    text += "- Stopped: cancelled.\n";
  } else if (!result.Error.empty()) {
    text += "- Stopped: " + result.Error + "\n";
  }

  // One line for every binding that was not applied, by pipeline and stage.
  std::vector<std::tuple<rtsr::RTSR_ID, rtsr::RTSR_SHADER_STAGE, std::string>> notApplied;
  for (const UnmatchedBinding& unmatched : details.Unmatched) {
    notApplied.emplace_back(unmatched.Binding.Pipeline, unmatched.Binding.Stage,
                            ShaderName(manifest.Shaders[unmatched.Shader]) + ":" +
                                Explained(MatchText(unmatched.Match)));
  }
  for (const PipelineResult& pipeline : details.Pipelines) {
    if (pipeline.Outcome == PipelineOutcome::Replaced ||
        pipeline.Outcome == PipelineOutcome::AlreadyApplied) {
      continue;
    }
    const std::string reason = Explained(OutcomeText(pipeline));
    for (const TargetStage& stage : pipeline.Stages) {
      notApplied.emplace_back(pipeline.Pipeline, stage.Stage,
                              ShaderName(manifest.Shaders[stage.Shader]) + ":" + reason);
    }
  }
  std::sort(notApplied.begin(), notApplied.end());

  if (!notApplied.empty()) {
    text += "\n### Not applied\n\n";
    for (const auto& [pipeline, stage, reason] : notApplied) {
      text += "- Pipeline " + std::to_string(pipeline) + ", " + StageText(stage) + ", " + reason;
    }
  }
  return text;
}

} // namespace

struct RtsrShaderImportJob::Checked {
  std::filesystem::path Folder;
  ImportManifest Manifest;
  // Parallel to Manifest.Shaders.
  std::vector<CheckedShader> Shaders;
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
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_CheckResult =
        CheckResult{.Folder = std::move(folder), .Error = "The check could not be started."};
    m_Running = false;
  }
}

void RtsrShaderImportJob::Apply() {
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
  if (!Launch([this, checked, generation] { RunApply(*checked, generation); })) {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_ApplyResult = ApplyResult{.Error = "Apply could not be started."};
    m_Running = false;
  }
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
        Build(manifest, shader, edit, bytecode.Content, playerPath, entry);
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

void RtsrShaderImportJob::RunApply(const Checked& checked, uint64_t generation) {
  const ImportManifest& manifest = checked.Manifest;
  ApplyResult result;
  ApplyDetails details;
  try {
    rtsr::SessionStore::SnapshotFilter filter;
    // The bindings are all that is matched, so no shader is copied.
    filter.Stages.emplace();
    const rtsr::SessionStore::SessionSnapshot run = m_Store.Snapshot(filter);
    details.Run = run.Session;

    if (!run.SessionOpen) {
      result.Error = "No run is live.";
    } else if (m_Replacements.Generation() != generation) {
      // The run Apply was called in has ended, and another one may be live by
      // now. None of its pipelines is matched. A run that ends later is
      // noticed below, where a replacement is refused for a generation that is
      // no longer the current one.
      result.Error = RUN_ENDED;
    } else if (run.Session.UsedApi != manifest.Api) {
      result.Error = std::string("The folder was exported from a ") + ApiText(manifest.Api) +
                     " run, and this run is " + ApiText(run.Session.UsedApi) + ".";
    } else {
      const auto targets = MatchRun(manifest, checked.Shaders, run, details);
      details.Matched = true;
      result.Unmatched = details.Unmatched.size();
      m_Total = targets.size();

      const bool vulkan = IsVulkan(run.Session.UsedApi);
      bool stopped = false;
      for (const auto& [pipelineId, stages] : targets) {
        PipelineResult& pipeline =
            details.Pipelines.emplace_back(PipelineResult{pipelineId, stages});
        if (!stopped && m_Cancel) {
          result.Cancelled = true;
          stopped = true;
        }
        if (stopped) {
          ++result.NotReached;
          continue;
        }

        // The plugin refuses a replacement beyond its limit, after building
        // it. It counts for each device, and with what it still keeps of
        // earlier replacements. The module counts the replaced pipelines of
        // the run, whose devices it is not told. With one device that is the
        // lower bound of the plugin's count. With several it is not: a
        // pipeline can be left out while its device has room.
        if (vulkan) {
          const std::set<rtsr::RTSR_ID> replaced = m_Replacements.ReplacedPipelines();
          if (replaced.size() >= rtsr::MAX_RETAINED_VULKAN_REPLACEMENTS_PER_DEVICE &&
              replaced.find(pipelineId) == replaced.end()) {
            pipeline.Outcome = PipelineOutcome::LeftOut;
            ++result.LeftOut;
            ++m_Done;
            continue;
          }
        }

        // One request for the pipeline, with every stage of it to replace.
        const ImportedPipeline& exported = manifest.Pipelines.at(pipelineId);
        RtsrReplacementService::ReplaceRequest request;
        request.Generation = generation;
        request.PipelineId = pipelineId;
        request.Type = exported.Type;
        request.StateHash = exported.StateHash;
        for (const TargetStage& stage : stages) {
          const ImportedShader& shader = manifest.Shaders[stage.Shader];
          const BuiltStage& built = checked.Shaders[stage.Shader].Built.at(stage.Stage);
          request.Stages.push_back({stage.Stage, shader.Hash, shader.BindingEntrypoint,
                                    built.Bytecode, built.EntrypointName});
        }
        const auto finished = m_Replacements.Await(m_Replacements.Replace(std::move(request)));

        // An operation that was dropped, or failed while the run went away,
        // says nothing of the pipeline.
        const bool runEnded = m_Replacements.Generation() != generation;
        const bool succeeded = finished.has_value() &&
                               finished->State == RtsrReplacementService::OperationState::Succeeded;
        if (!succeeded && (runEnded || !finished.has_value())) {
          ++result.NotReached;
        } else if (!succeeded) {
          pipeline.Outcome = finished->Refused ? PipelineOutcome::Refused : PipelineOutcome::Gone;
          pipeline.Diagnostic = finished->Diagnostic;
          ++(finished->Refused ? result.Refused : result.Gone);
        } else if (finished->Unchanged) {
          pipeline.Outcome = PipelineOutcome::AlreadyApplied;
          ++result.AlreadyApplied;
        } else {
          pipeline.Outcome = PipelineOutcome::Replaced;
          ++result.Replaced;
          for (const TargetStage& stage : stages) {
            const CheckedShader& shader = checked.Shaders[stage.Shader];
            result.Applied.push_back({pipelineId, stage.Stage, shader.Form, shader.Text,
                                      shader.Built.at(stage.Stage).Hash});
          }
        }
        if (runEnded || !finished.has_value()) {
          result.Error = RUN_ENDED;
          stopped = true;
        }
        ++m_Done;
      }
    }
  } catch (const std::exception& error) {
    result.Error = error.what();
  } catch (...) {
    result.Error = "Unknown shader import failure.";
  }

  // What was replaced stays replaced and is reported, whatever happens to the
  // report.
  try {
    result.Report = checked.Report + ApplyReport(manifest, details, result);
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
}

} // namespace gits::gui

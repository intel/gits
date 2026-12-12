// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "rtsr/ui/rtsrShaderBatch.h"
#include "rtsr/shared/rtsrCommon.h"
#include "rtsr/ui/rtsrLabels.h"
#include "rtsr/ui/rtsrText.h"

#include <algorithm>
#include <set>
#include <utility>

namespace gits::gui {

namespace {

using ReplacedStageMap = RtsrReplacementService::ReplacedStageMap;
using OperationState = RtsrReplacementService::OperationState;

constexpr size_t LIMIT = rtsr::MAX_RETAINED_VULKAN_REPLACEMENTS_PER_DEVICE;

// Whether the pipeline runs exactly what the batch has for it, at every stage
// of it to replace. The replacement service sends nothing for such a pipeline.
bool RunsBatch(const ReplacedStageMap& replaced,
               const BatchTarget& target,
               const std::vector<BatchShader>& shaders) {
  const auto pipeline = replaced.find(target.Pipeline);
  if (pipeline == replaced.end()) {
    return false;
  }
  return std::all_of(target.Stages.begin(), target.Stages.end(), [&](const TargetStage& stage) {
    const auto current = pipeline->second.find(stage.Stage);
    return current != pipeline->second.end() &&
           current->second == shaders[stage.Shader].Built.at(stage.Stage).Hash;
  });
}

// The part of a preview that follows from what the pipelines run now.
void CountTargets(const std::vector<BatchShader>& shaders,
                  const std::vector<BatchTarget>& targets,
                  const ReplacedStageMap& replaced,
                  size_t superseded,
                  rtsr::RTSR_API api,
                  BatchPreview& preview) {
  for (const BatchTarget& target : targets) {
    if (RunsBatch(replaced, target, shaders)) {
      ++preview.AlreadyApplied;
      continue;
    }
    ++preview.ToReplace;
    const auto pipeline = replaced.find(target.Pipeline);
    if (pipeline == replaced.end()) {
      ++preview.Added;
      continue;
    }
    ++preview.Rebuilt;
    const bool overwritten =
        std::any_of(target.Stages.begin(), target.Stages.end(), [&](const TargetStage& stage) {
          const auto current = pipeline->second.find(stage.Stage);
          return current != pipeline->second.end() &&
                 current->second != shaders[stage.Shader].Built.at(stage.Stage).Hash;
        });
    if (overwritten) {
      ++preview.Overwritten;
    }
  }

  preview.Active = replaced.size();
  preview.Superseded = superseded;
  preview.Limited = IsVulkan(api);
  if (preview.Limited) {
    // The least the plugin has to keep is every pipeline that runs a
    // replacement afterwards. At its limit it takes no replacement at all,
    // also for a pipeline that runs one. The most it can have to keep adds
    // every replacement that was or will be put aside.
    preview.CannotFit =
        preview.Active + preview.Added > LIMIT || (preview.Active >= LIMIT && preview.Rebuilt != 0);
    preview.MayNotFit =
        !preview.CannotFit &&
        preview.Active + preview.Added + preview.Rebuilt + preview.Superseded > LIMIT;
  }
}

} // namespace

bool IsVulkan(rtsr::RTSR_API api) {
  return api >= rtsr::RTSR_API_VULKAN_1_0 && api <= rtsr::RTSR_API_VULKAN_1_3;
}

BatchTargets FindTargets(const std::vector<BatchShader>& shaders,
                         const rtsr::SessionStore::SessionSnapshot& run) {
  BatchTargets found;
  // The shaders by what a pipeline binds: a hash and an entry point.
  std::map<std::pair<rtsr::RTSR_HASH, std::string_view>, size_t> bound;
  for (size_t shader = 0; shader < shaders.size(); ++shader) {
    if (!shaders[shader].Built.empty()) {
      bound.emplace(
          std::pair{shaders[shader].Hash, std::string_view(shaders[shader].BindingEntrypoint)},
          shader);
    }
  }

  for (const rtsr::PipelineRecord& pipeline : run.Pipelines) {
    BatchTarget target{pipeline.Id, pipeline.Incarnation, pipeline.Type, pipeline.StateHash, {}};
    for (const rtsr::PipelineStage& stage : pipeline.Stages) {
      const auto shader = bound.find({stage.BytecodeHash, std::string_view(stage.EntrypointName)});
      if (shader == bound.end()) {
        continue;
      }
      const auto& built = shaders[shader->second].Built;
      if (built.find(stage.Stage) == built.end()) {
        ++found.OtherStages;
        continue;
      }
      // The stage has to bind the shader and nothing besides it: a pipeline
      // with two shaders at one stage cannot be rebuilt.
      const auto atStage = std::count_if(
          pipeline.Stages.begin(), pipeline.Stages.end(),
          [&stage](const rtsr::PipelineStage& other) { return other.Stage == stage.Stage; });
      if (atStage != 1) {
        found.NotReplaceable.push_back(
            {pipeline.Id, stage.Stage, shader->second,
             "The pipeline binds more than one shader at this stage, so it cannot be rebuilt."});
        continue;
      }
      if (!pipeline.ReplacementEligible) {
        std::string reason = "The pipeline takes no replacement.";
        if (!pipeline.ReplacementDiagnostic.empty()) {
          reason += " " + pipeline.ReplacementDiagnostic;
        }
        found.NotReplaceable.push_back(
            {pipeline.Id, stage.Stage, shader->second, std::move(reason)});
        continue;
      }
      target.Stages.push_back({stage.Stage, shader->second});
    }
    if (!target.Stages.empty()) {
      std::sort(target.Stages.begin(), target.Stages.end(),
                [](const TargetStage& a, const TargetStage& b) { return a.Stage < b.Stage; });
      found.Targets.push_back(std::move(target));
    }
  }
  return found;
}

BatchPreview PreviewBatch(const std::vector<BatchShader>& shaders,
                          const BatchTargets& targets,
                          const RtsrReplacementService::ReplacedStageMap& replaced,
                          size_t superseded,
                          rtsr::RTSR_API api) {
  BatchPreview preview;
  CountTargets(shaders, targets.Targets, replaced, superseded, api, preview);
  std::set<rtsr::RTSR_ID> notReplaceable;
  for (const SkippedBinding& binding : targets.NotReplaceable) {
    notReplaceable.insert(binding.Pipeline);
  }
  preview.NotReplaceable = notReplaceable.size();
  preview.OtherStages = targets.OtherStages;
  return preview;
}

std::string EstimateText(const BatchPreview& preview) {
  if (!preview.Limited) {
    return {};
  }
  if (preview.Active >= LIMIT && preview.Rebuilt != 0 && preview.Active + preview.Added <= LIMIT) {
    return "By the module's count the run has " + std::to_string(preview.Active) +
           " replaced pipelines, which is all the application keeps of a Vulkan device. It takes "
           "no replacement then, also for a pipeline that already runs one.";
  }
  return "By the module's count the run would have " +
         std::to_string(preview.Active + preview.Added) +
         " replaced pipelines, and the application keeps at most " + std::to_string(LIMIT) +
         " of a Vulkan device.";
}

std::string CannotFitText(const BatchPreview& preview) {
  return preview.CannotFit ? EstimateText(preview) : std::string();
}

std::string MayNotFitText(const BatchPreview& preview) {
  if (!preview.MayNotFit) {
    return {};
  }
  return "The application may still refuse some of them. It keeps at most " +
         std::to_string(LIMIT) +
         " replaced pipelines of a Vulkan device, and counts every replacement it has put "
         "aside until nothing uses it any more. With those of this run its count can reach " +
         std::to_string(preview.Active + preview.Added + preview.Rebuilt + preview.Superseded) +
         ".";
}

void ReplaceTargets(RtsrReplacementService& replacements,
                    uint64_t generation,
                    rtsr::RTSR_API api,
                    BatchScope scope,
                    const std::vector<BatchShader>& shaders,
                    const std::vector<BatchTarget>& targets,
                    const BatchControl& control,
                    BatchOutcome& outcome) {
  outcome.Pipelines.reserve(targets.size());
  control.Total = targets.size();
  const bool vulkan = IsVulkan(api);

  // Every pipeline is meant, so none is sent when the application is certain
  // to refuse some of them. The count is taken again here: pipelines can have
  // been replaced since the batch was looked at.
  if (vulkan && scope == BatchScope::Run) {
    BatchPreview preview;
    CountTargets(shaders, targets, replacements.ReplacedStages(),
                 replacements.SupersededReplacements(), api, preview);
    if (preview.CannotFit) {
      outcome.Error = CannotFitText(preview);
      for (const BatchTarget& target : targets) {
        outcome.Pipelines.push_back({target.Pipeline, target.Stages, PipelineOutcome::LeftOut, {}});
      }
      outcome.LeftOut = targets.size();
      return;
    }
  }

  bool stopped = false;
  for (const BatchTarget& target : targets) {
    PipelineResult& pipeline =
        outcome.Pipelines.emplace_back(PipelineResult{target.Pipeline, target.Stages});
    if (!stopped && control.Cancel) {
      outcome.Cancelled = true;
      stopped = true;
    }
    if (stopped) {
      ++outcome.NotReached;
      continue;
    }

    // The plugin refuses a replacement beyond its limit, after building it,
    // and at the limit also one for a pipeline that already runs a
    // replacement. It counts for each device, and with what it still keeps of
    // earlier replacements. The module counts the replaced pipelines of the
    // run, whose devices it is not told. With one device that is the lower
    // bound of the plugin's count. With several it is not: a pipeline can be
    // left out while its device has room.
    if (vulkan && scope == BatchScope::Listed) {
      const ReplacedStageMap replaced = replacements.ReplacedStages();
      if (replaced.size() >= LIMIT && !RunsBatch(replaced, target, shaders)) {
        pipeline.Outcome = PipelineOutcome::LeftOut;
        ++outcome.LeftOut;
        ++control.Done;
        continue;
      }
    }

    // One request for the pipeline, with every stage of it to replace.
    RtsrReplacementService::ReplaceRequest request;
    request.Generation = generation;
    request.PipelineId = target.Pipeline;
    request.Incarnation = target.Incarnation;
    request.Type = target.Type;
    request.StateHash = target.StateHash;
    for (const TargetStage& stage : target.Stages) {
      const BatchShader& shader = shaders[stage.Shader];
      const BuiltStage& built = shader.Built.at(stage.Stage);
      request.Stages.push_back({stage.Stage, shader.Hash, shader.BindingEntrypoint, built.Bytecode,
                                built.EntrypointName});
    }
    const auto finished = replacements.Await(replacements.Replace(std::move(request)));

    // An operation that was dropped, or failed while the run went away, says
    // nothing of the pipeline.
    const bool runEnded = replacements.Generation() != generation;
    const bool succeeded = finished.has_value() && finished->State == OperationState::Succeeded;
    if (!succeeded && (runEnded || !finished.has_value())) {
      ++outcome.NotReached;
    } else if (!succeeded) {
      pipeline.Outcome = finished->Refused ? PipelineOutcome::Refused : PipelineOutcome::Gone;
      pipeline.Diagnostic = finished->Diagnostic;
      ++(finished->Refused ? outcome.Refused : outcome.Gone);
      if (finished->Refused && vulkan && scope == BatchScope::Run) {
        outcome.Error =
            "The application refused a pipeline. On Vulkan that is most likely its limit: it "
            "keeps at most " +
            std::to_string(LIMIT) +
            " replaced pipelines of a device, and counts every replacement it has put aside "
            "until nothing uses it any more. The player's log says why.";
        stopped = true;
      }
    } else if (finished->Unchanged) {
      pipeline.Outcome = PipelineOutcome::AlreadyApplied;
      ++outcome.AlreadyApplied;
    } else {
      pipeline.Outcome = PipelineOutcome::Replaced;
      ++outcome.Replaced;
    }
    if (runEnded || !finished.has_value()) {
      outcome.Error = RUN_ENDED;
      stopped = true;
    }
    ++control.Done;
  }
}

void RestoreShader(RtsrReplacementService& replacements,
                   uint64_t generation,
                   rtsr::RTSR_API api,
                   rtsr::RTSR_HASH shaderHash,
                   const std::string& bindingEntrypoint,
                   rtsr::RTSR_SHADER_STAGE stage,
                   const rtsr::SessionStore::SessionSnapshot& run,
                   const BatchControl& control,
                   RestoreSummary& summary) {
  // The pipelines that bind the shader at the stage and run a replacement
  // there: first those the stage has the only replacement of, then the rest,
  // each in the order of the ids. Each is restored in the incarnation it has
  // here, not in a pipeline that is created since and takes its id.
  std::vector<const rtsr::PipelineRecord*> resets;
  std::vector<const rtsr::PipelineRecord*> rebuilds;
  {
    const ReplacedStageMap replaced = replacements.ReplacedStages();
    for (const rtsr::PipelineRecord& pipeline : run.Pipelines) {
      const bool binds = std::any_of(
          pipeline.Stages.begin(), pipeline.Stages.end(), [&](const rtsr::PipelineStage& bound) {
            return bound.Stage == stage && bound.BytecodeHash == shaderHash &&
                   bound.EntrypointName == bindingEntrypoint;
          });
      const auto stages = replaced.find(pipeline.Id);
      if (!binds || stages == replaced.end() ||
          stages->second.find(stage) == stages->second.end()) {
        continue;
      }
      (stages->second.size() == 1 ? resets : rebuilds).push_back(&pipeline);
    }
  }

  summary.Pipelines.reserve(resets.size() + rebuilds.size());
  control.Total = resets.size() + rebuilds.size();
  const bool vulkan = IsVulkan(api);
  // The rest of the reason the restore stops for, when the application has no
  // room to build a pipeline again.
  const std::string limit =
      ", which restoring one stage takes while another stage of the pipeline keeps its "
      "replacement. On Vulkan it keeps at most " +
      std::to_string(LIMIT) +
      " replaced pipelines of a device, and counts every replacement it has put aside until "
      "nothing uses it any more. The restore can be repeated, and " +
      RtsrLabels::RESTORE_PIPELINE + " resets such a pipeline with all its stages.";

  bool stopped = false;
  const auto restore = [&](const rtsr::PipelineRecord& target, bool rebuild) {
    PipelineRestore& pipeline = summary.Pipelines.emplace_back(PipelineRestore{target.Id});
    if (!stopped && control.Cancel) {
      summary.Cancelled = true;
      stopped = true;
    }
    // At its limit the plugin takes no replacement, and what it keeps is at
    // least what the module counts. So a pipeline that has to be built again
    // is not sent there: the plugin would refuse it after the driver built it.
    if (!stopped && rebuild && vulkan && replacements.ReplacedStages().size() >= LIMIT) {
      summary.Error =
          "By the module's count the application has no room to build a pipeline again" + limit;
      stopped = true;
    }
    if (stopped) {
      ++summary.NotReached;
      return;
    }

    const auto finished = replacements.Await(
        replacements.RestoreStage({.Generation = generation,
                                   .PipelineId = target.Id,
                                   .Incarnation = target.Incarnation,
                                   .Stage = stage,
                                   .OriginalShaderHash = shaderHash,
                                   .OriginalEntrypointName = bindingEntrypoint}));

    // An operation that was dropped, or failed while the run went away, says
    // nothing of the pipeline.
    const bool runEnded = replacements.Generation() != generation;
    const bool succeeded = finished.has_value() && finished->State == OperationState::Succeeded;
    if (!succeeded && (runEnded || !finished.has_value())) {
      ++summary.NotReached;
    } else if (!succeeded) {
      pipeline.Outcome = finished->Refused ? RestoreOutcome::Refused : RestoreOutcome::Gone;
      pipeline.Diagnostic = finished->Diagnostic;
      ++(finished->Refused ? summary.Refused : summary.Gone);
      if (finished->Refused && finished->Rebuilt && vulkan) {
        summary.Error = "The application refused to build a pipeline again" + limit;
        stopped = true;
      }
    } else if (finished->Unchanged) {
      pipeline.Outcome = RestoreOutcome::AlreadyRestored;
      ++summary.AlreadyRestored;
    } else if (finished->Rebuilt) {
      pipeline.Outcome = RestoreOutcome::Rebuilt;
      ++summary.Rebuilt;
    } else {
      pipeline.Outcome = RestoreOutcome::Reset;
      ++summary.Reset;
    }
    if (runEnded || !finished.has_value()) {
      summary.Error = RUN_ENDED;
      stopped = true;
    }
    ++control.Done;
  };

  for (const rtsr::PipelineRecord* target : resets) {
    restore(*target, false);
  }
  for (const rtsr::PipelineRecord* target : rebuilds) {
    restore(*target, true);
  }
}

std::string ShaderName(rtsr::RTSR_HASH hash, std::string_view bindingEntrypoint) {
  return "`" + HashText(hash) + "` (`" + std::string(bindingEntrypoint) + "`)";
}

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

void AppendCount(std::string& text, const char* what, size_t count) {
  text += std::string("- ") + what + ": " + std::to_string(count) + "\n";
}

void AppendOutcome(std::string& text, const BatchOutcome& outcome) {
  AppendCount(text, "Pipelines replaced", outcome.Replaced);
  AppendCount(text, "Pipelines that ran these shaders already", outcome.AlreadyApplied);
  AppendCount(text, "Pipelines the application could not rebuild", outcome.Refused);
  AppendCount(text, "Pipelines that went away or changed before their turn", outcome.Gone);
  AppendCount(text, "Pipelines left out at the Vulkan replacement limit", outcome.LeftOut);
  AppendCount(text, "Pipelines not reached", outcome.NotReached);
}

void AppendStopped(std::string& text, bool cancelled, const std::string& error) {
  if (cancelled) {
    text += "- Stopped: cancelled.\n";
  } else if (!error.empty()) {
    text += "- Stopped: " + error + "\n";
  }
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
    return "Left out: the application keeps at most " + std::to_string(LIMIT) +
           " replaced pipelines of a Vulkan device.";
  case PipelineOutcome::NotReached:
    return "Not reached: Apply stopped before its turn.";
  case PipelineOutcome::Replaced:
  case PipelineOutcome::AlreadyApplied:
    break;
  }
  return {};
}

std::vector<NotApplied> NotAppliedBindings(const std::vector<BatchShader>& shaders,
                                           const BatchOutcome& outcome,
                                           const std::vector<SkippedBinding>& skipped) {
  std::vector<NotApplied> bindings;
  for (const SkippedBinding& binding : skipped) {
    const BatchShader& shader = shaders[binding.Shader];
    bindings.emplace_back(binding.Pipeline, binding.Stage,
                          ShaderName(shader.Hash, shader.BindingEntrypoint) + ":" +
                              Explained(binding.Reason));
  }
  for (const PipelineResult& pipeline : outcome.Pipelines) {
    if (pipeline.Outcome == PipelineOutcome::Replaced ||
        pipeline.Outcome == PipelineOutcome::AlreadyApplied) {
      continue;
    }
    const std::string reason = Explained(OutcomeText(pipeline));
    for (const TargetStage& stage : pipeline.Stages) {
      const BatchShader& shader = shaders[stage.Shader];
      bindings.emplace_back(pipeline.Pipeline, stage.Stage,
                            ShaderName(shader.Hash, shader.BindingEntrypoint) + ":" + reason);
    }
  }
  return bindings;
}

void AppendNotApplied(std::string& text, std::vector<NotApplied> bindings) {
  if (bindings.empty()) {
    return;
  }
  std::sort(bindings.begin(), bindings.end());
  text += "\n### Not applied\n\n";
  for (const auto& [pipeline, stage, reason] : bindings) {
    text += "- Pipeline " + std::to_string(pipeline) + ", " + StageText(stage) + ", " + reason;
  }
}

void AppendRestoreOutcome(std::string& text, const RestoreSummary& summary) {
  AppendCount(text, "Pipelines reset to their original", summary.Reset);
  AppendCount(text, "Pipelines built again with the replacements of their other stages",
              summary.Rebuilt);
  AppendCount(text, "Pipelines whose stage ran no replacement any more", summary.AlreadyRestored);
  AppendCount(text, "Pipelines the application refused", summary.Refused);
  AppendCount(text, "Pipelines that went away or changed before their turn", summary.Gone);
  AppendCount(text, "Pipelines not reached", summary.NotReached);
}

void AppendNotRestored(std::string& text, const RestoreSummary& summary) {
  std::string notRestored;
  for (const PipelineRestore& pipeline : summary.Pipelines) {
    std::string reason;
    switch (pipeline.Outcome) {
    case RestoreOutcome::Refused:
      reason = "The application refused, and says why in the player's log. " + pipeline.Diagnostic;
      break;
    case RestoreOutcome::Gone:
      reason = pipeline.Diagnostic;
      break;
    case RestoreOutcome::NotReached:
      reason = "Not reached: the restore stopped before its turn.";
      break;
    case RestoreOutcome::Reset:
    case RestoreOutcome::Rebuilt:
    case RestoreOutcome::AlreadyRestored:
      continue;
    }
    notRestored += "- Pipeline " + std::to_string(pipeline.Pipeline) + ":" + Explained(reason);
  }
  if (!notRestored.empty()) {
    text += "\n### Not restored\n\n" + notRestored;
  }
}

} // namespace gits::gui

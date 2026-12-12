// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "rtsr/ui/rtsrEvents.h"
#include "rtsr/ui/rtsrModule.h"
#include "rtsr/ui/rtsrRunContext.h"
#include "rtsr/ui/rtsrShaderExportJob.h"
#include "rtsr/ui/rtsrShaderImportJob.h"
#include "rtsr/ui/rtsrShaderSourceCache.h"

#include "textEditorWidget.h"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "buttonGroup.h"
#include "yamlTreeViewer.h"

namespace gits::gui {

// The Shaders tab: the connected application, the pipelines it has created, and
// the shaders and serialized state of the selected one. A shader is shown as the
// disassembly of its bytecode unless another view is chosen. Reconstructed
// source and the disassembly of DXIL and SPIR-V are editable while their client
// session is live. A shader that carries the source it was compiled from shows
// that as well, for reading. The shaders of a run are exported to a folder from
// here, and the ones edited in such a folder are imported into a live run.
class RtsrShaderPanel {
public:
  explicit RtsrShaderPanel(RtsrModule& module);

  void Render();

  // Both are fanned in from RtsrPanel, which owns the single event
  // subscription for the whole module.
  void OnRtsrEvent(const RtsrEvent& event);
  void OnThemeChanged();

  // Selects a pipeline on behalf of another tab. Clears the filter if it would
  // hide the row and centres the row in the list, because otherwise the jump
  // leaves the user looking at an unrelated part of a list thousands of rows
  // long.
  void RevealPipeline(rtsr::RTSR_ID id);

  // Drops the harvested run. Called when the next one starts, and by RtsrPanel
  // when the module is disabled.
  void ClearSession();

  // Where the run came from. Kept after the run ends, because a finished run
  // can still be exported, and dropped with it by ClearSession.
  void SetRunContext(RtsrRunContext context);

  // Stops a running export. Called when the module is disabled, where its
  // progress and Cancel button are no longer drawn.
  void CancelExport();

  // Stops a running import and forgets the folder it checked. What it applied
  // stays applied. Called when the module is disabled.
  void DiscardImport();

private:
  // Ended keeps the finished run's rows, and the store behind them, so it can
  // still be browsed once the process being measured has exited.
  enum class SessionState {
    Idle,
    Open,
    Ended
  };

  // One row of the pipeline table. Built from RtsrEvent rather than read back
  // from the store every frame, which keeps rendering independent of how much
  // the session holds.
  struct PipelineRow {
    rtsr::RTSR_ID Id{};
    rtsr::RTSR_PIPELINE_TYPE Type{rtsr::RTSR_PIPELINE_TYPE_UNKNOWN};
    size_t StageCount{};
    std::string Name;
  };

  // One view of one stage of a pipeline. Each view that can be edited has a
  // draft of its own.
  struct ShaderDraftKey {
    rtsr::RTSR_ID Pipeline{};
    rtsr::RTSR_SHADER_STAGE Stage{rtsr::RTSR_SHADER_STAGE_UNKNOWN};
    RtsrShaderSourceCache::View View{RtsrShaderSourceCache::View::Disassembly};

    auto operator<=>(const ShaderDraftKey&) const = default;
  };

  // The edits made in one view. A draft starts when the view is first edited,
  // loaded into or saved, so that looking at shaders keeps no copies of their
  // text. Both drafts of a stage start from the original shader: applying one
  // replaces what the other one applied.
  struct ShaderDraft {
    // The view's text of the original shader, which Discard restores and every
    // edit is compared with.
    std::shared_ptr<const rtsr::ShaderSource> Base;
    std::string Text;
    // Exact text captured by the pending operation. The editor can process
    // another input event later in the same ImGui frame.
    std::string SubmittedText;
    // The text the stage runs, while this is the draft applied to it last.
    std::string AppliedText;
    std::string Diagnostic;
    std::optional<RtsrReplacementService::OperationId> Operation;
    bool Dirty{false};
  };

  enum class ShaderFileAction {
    Load,
    Save
  };

  // A view of a shader across runs: the bytecode hash and entry point, which a
  // stream's next run has again, and the view.
  struct ShaderFileKey {
    rtsr::RTSR_HASH Hash{};
    std::string EntrypointName;
    RtsrShaderSourceCache::View View{RtsrShaderSourceCache::View::Disassembly};

    auto operator<=>(const ShaderFileKey&) const = default;
  };

  // What the source file dialog was opened for.
  struct ShaderFileTarget {
    ShaderFileAction Action{ShaderFileAction::Load};
    ShaderDraftKey Draft;
    // The text the draft started from, which tells it from the draft of another
    // shader that has taken over the stage since.
    std::shared_ptr<const rtsr::ShaderSource> Base;
    ShaderFileKey File;
  };

  // What the export dialog was last set to. Kept for the life of the panel, so
  // the next export starts from the previous choices.
  struct ExportOptions {
    // Parallel to RtsrShaderExportJob::STAGES.
    std::array<bool, RtsrShaderExportJob::STAGES.size()> Stages{};
    RtsrShaderExportJob::Scope Scope{RtsrShaderExportJob::Scope::All};
    // Off by default: the bytecode is exported either way, and reconstructing
    // the source of every shader is what an export spends its time on.
    bool Sources{false};
    // Off by default as well: it doubles the files of a bytecode-only export.
    bool Disassembly{false};
    // Off by default: one file per pipeline, and a replay creates thousands.
    bool PipelineData{false};
    bool Performance{true};
    bool Metadata{true};
    std::string Folder;
  };

  // What is shown of an import: the folder being checked or checked last, and
  // what its check and its last Apply came to.
  struct ImportState {
    // Empty when no folder is checked or being checked.
    std::filesystem::path Folder;
    // Why the folder picked last was not taken, when it was not.
    std::string Notice;
    std::string CheckSummary;
    // The shaders the check found ready to apply.
    size_t Ready{};
    // Empty until Apply has run in the current run.
    std::string ApplySummary;
    // The report of the check, and what Details shows: that report, with the
    // part of the last Apply of the current run added.
    std::string CheckReport;
    std::string Report;
  };

  // The text an import applied to a view of a stage, kept until that view is
  // shown and its draft takes the text over. A draft cannot be made before
  // that: it starts from the view's text of the original shader, which is
  // only prepared when the view is looked at.
  struct ImportedText {
    std::shared_ptr<const std::string> Text;
    // Names the folder the text came from.
    std::shared_ptr<const std::string> Notice;
    // False once something else was applied to the stage, or the pipeline was
    // restored: the text is then an edit that is not applied.
    bool Applied{true};
  };

  void AddOrUpdateRow(const RtsrEvent& event);
  void RemoveRow(rtsr::RTSR_ID id);

  void RebuildVisibleRows();
  std::optional<size_t> VisiblePositionOf(rtsr::RTSR_ID id) const;
  void SelectPipeline(std::optional<rtsr::RTSR_ID> id);
  // Re-reads the store for the selected pipeline. Called when the selection
  // changes and when what it points at does.
  void RefreshSelection();

  void RenderSession();
  void RenderPipelineList();
  void RenderPipelineDetail();
  void RenderShader(const rtsr::PipelineRecord& pipeline, const rtsr::ShaderSummary& shader);
  // The draft of a view, started from the view's text when there is none yet.
  ShaderDraft& DraftFor(const ShaderDraftKey& key,
                        const std::shared_ptr<const rtsr::ShaderSource>& base);
  void ProcessApplyResult(const ShaderDraftKey& key, ShaderDraft& draft);
  void ProcessResetResult(rtsr::RTSR_ID pipelineId);
  void ClearPipelineDrafts(rtsr::RTSR_ID pipelineId);

  // Opens the dialog that picks a file to load into a view's draft, or one to
  // save the draft's text to.
  void OpenShaderFileDialog(ShaderFileAction action,
                            const ShaderDraftKey& key,
                            const ShaderDraft& draft,
                            const rtsr::ShaderSummary& shader);
  // Displays that dialog and acts on the file it returns.
  void RenderShaderFileDialog();
  // Both leave a notice in the draft that says what happened to the file.
  void LoadShaderFile(const ShaderFileTarget& target,
                      ShaderDraft& draft,
                      const std::filesystem::path& path);
  void SaveShaderFile(const ShaderFileTarget& target,
                      ShaderDraft& draft,
                      const std::filesystem::path& path);

  void RenderExportModal();
  void RenderExportProgress();
  // Copies the session and hands it to the export job.
  void StartExport();

  // The import's row under the list toolbar: its button, the progress of a
  // running step, and for a checked folder what to do with it and what came
  // of it.
  void RenderImport();
  void OpenImportFolderDialog();
  // Displays that dialog and starts the check of the folder it returns.
  void RenderImportFolderDialog();
  void StartImportCheck(std::filesystem::path folder);
  // Takes what the import job has finished: the summaries, the files the
  // editor is pointed at, and the text of every stage that was replaced.
  void TakeImportResults();
  void RenderImportReport();
  // Marks the text an import applied as no longer applied: for a stage, in
  // every view but the one that has just been applied to it; without a stage,
  // in the whole pipeline.
  void UnapplyImportedTexts(rtsr::RTSR_ID pipelineId,
                            std::optional<rtsr::RTSR_SHADER_STAGE> stage,
                            std::optional<RtsrShaderSourceCache::View> except);

  void PipelineToggleButton(const std::string& label,
                            const std::string& hint,
                            rtsr::RTSR_PIPELINE_TYPE type);

  RtsrModule& m_Module;
  const rtsr::SessionStore& m_Store;

  SessionState m_State{SessionState::Idle};
  std::string m_ApplicationName;
  std::string m_ApplicationPath;
  rtsr::RTSR_API m_UsedApi{rtsr::RTSR_API_UNKNOWN};
  RtsrRunContext m_RunContext;

  std::vector<PipelineRow> m_Pipelines;
  std::unordered_map<rtsr::RTSR_ID, size_t> m_RowByPipelineId;
  // Indices into m_Pipelines that pass the filter, rebuilt only when the filter
  // or the rows change.
  std::vector<size_t> m_VisibleRows;
  bool m_VisibleRowsDirty{true};
  char m_Filter[128]{};
  // Renders left in which to keep asking for the selected row to be centred,
  // counted down by the list render, which is the only place that can move the
  // table's scroll. More than one is needed because the tab switch that brings
  // this panel back only takes effect a frame later, and that first render is
  // also the first time the nested panes are laid out since the panel was last
  // visible. A scroll target computed from geometry that has not settled lands
  // nowhere, so the request is retried until the row really is on screen.
  int m_RevealAttemptsLeft{0};

  std::optional<rtsr::RTSR_ID> m_Selected;
  std::optional<rtsr::PipelineRecord> m_SelectedRecord;
  std::vector<rtsr::ShaderSummary> m_SelectedShaders;

  std::map<ShaderDraftKey, ShaderDraft> m_Drafts;
  std::optional<ShaderDraftKey> m_EditorKey;
  std::unordered_map<rtsr::RTSR_ID, RtsrReplacementService::OperationId> m_ResetOperations;
  std::unordered_map<rtsr::RTSR_ID, std::string> m_PipelineNotices;
  std::shared_ptr<const rtsr::ShaderSource> m_DisplayedSource;

  gits::ImGuiHelper::TextEditorWidget m_PipelineViewer;
  gits::ImGuiHelper::YamlTreeViewer m_YamlTreeViewer;
  gits::ImGuiHelper::TextEditorWidget m_SourceViewer;
  gits::ImGuiHelper::TextEditorWidget m_Log;
  RtsrShaderSourceCache m_SourceCache;
  // The view chosen for each bytecode type, used for every shader of that type.
  // A type without an entry shows its default view. Kept for the life of the
  // panel, so a new run starts from the previous choices.
  std::map<rtsr::RTSR_BYTECODE_TYPE, RtsrShaderSourceCache::View> m_SourceViews;
  // Whether a shader that carries the source it was compiled from shows that
  // where the reconstructed source is the chosen view. It does until the
  // reconstruction is picked for such a shader, and again once the original
  // source is picked. A stage whose reconstruction has a draft, or text of an
  // import that waits to become one, shows the reconstruction either way. Kept
  // like the views.
  bool m_PreferOriginal{true};
  // The stage on which the original source was last picked, until another
  // view is picked. The original source is shown there even over such a
  // reconstruction; the stages that only inherit the choice show theirs.
  std::optional<ShaderDraftKey> m_OriginalPicked;

  // Set while the source file dialog is open.
  std::optional<ShaderFileTarget> m_FileTarget;
  // The file last loaded or saved for each view of a shader, and the folder of
  // the most recent one. Kept for the life of the panel: a stream's shaders
  // hash the same in its next run, which finds its files again.
  std::map<ShaderFileKey, std::filesystem::path> m_ShaderFiles;
  std::filesystem::path m_ShaderFileFolder;

  ExportOptions m_ExportOptions;
  // Outcome of the last export, shown until the next one starts. It survives
  // the session, because the files it names do.
  std::string m_ExportSummary;
  // Not stopped by ClearSession, so a new run does not end it: it works on its
  // own copy of the run.
  RtsrShaderExportJob m_ExportJob;
  // Where the last export of this panel went, which is the first folder the
  // import offers.
  std::filesystem::path m_ExportedFolder;

  ImportState m_Import;
  // The folder picked last, which the folder dialog opens in again. It
  // outlives Discard.
  std::filesystem::path m_ImportFolder;
  std::map<ShaderDraftKey, ImportedText> m_ImportedTexts;
  // Counts the runs. An Apply reports when it is done, and what it replaced
  // belongs to the run it was started in, not to one that began since.
  uint64_t m_Run{};
  uint64_t m_ImportApplyRun{};
  gits::ImGuiHelper::TextEditorWidget m_ImportReport;
  // A check is not stopped by ClearSession either: it needs no run. An Apply
  // ends by itself with the run it replaces in.
  RtsrShaderImportJob m_ImportJob;

  std::map<rtsr::RTSR_PIPELINE_TYPE, bool> m_PipelineTypeFilters = {
      {rtsr::RTSR_PIPELINE_TYPE::RTSR_PIPELINE_TYPE_COMPUTE, true},
      {rtsr::RTSR_PIPELINE_TYPE::RTSR_PIPELINE_TYPE_GRAPHICS, true},
      {rtsr::RTSR_PIPELINE_TYPE::RTSR_PIPELINE_TYPE_RAY_TRACING, true},
      {rtsr::RTSR_PIPELINE_TYPE::RTSR_PIPELINE_TYPE_UNKNOWN, true},
  };
};

} // namespace gits::gui

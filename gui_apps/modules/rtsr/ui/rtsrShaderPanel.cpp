// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "rtsr/ui/rtsrShaderPanel.h"
#include "rtsr/shared/rtsrCommon.h"
#include "rtsr/toolchain/rtsrShaderToolchain.h"
#include "rtsr/ui/rtsrLabels.h"
#include "rtsr/ui/rtsrShaderFile.h"
#include "rtsr/ui/rtsrText.h"
#include "baseContext.h"
#include "imGuiHelper.h"
#include "ImGuiFileDialog.h"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <initializer_list>
#include <iterator>
#include <span>
#include <sstream>
#include <system_error>
#include <utility>

#include "metaDataActions.h"

namespace gits::gui {

namespace {

using LB = RtsrLabels;

// How many renders a reveal request survives. Two are always needed, one to set
// the scroll target and one for it to take effect; the rest cover the renders
// the nested panes take to settle after the tab switch. Small enough that a row
// which can never be shown stops being chased almost immediately.
constexpr int REVEAL_ATTEMPTS = 8;

// Identifies the folder picker to the module's own ImGuiFileDialog instance.
constexpr const char* EXPORT_FOLDER_DIALOG = "RtsrExportFolder";
// And the dialog that picks a source file to load into the editor or to save
// its text to.
constexpr const char* SOURCE_FILE_DIALOG = "RtsrSourceFile";
// And the one that picks an exported folder to import.
constexpr const char* IMPORT_FOLDER_DIALOG = "RtsrImportFolder";

// The client serializes the pipeline state without indentation, which is one
// enormous line.
// that does not parse is shown as it arrived rather than hidden.
std::string PrettyJson(const std::string& text) {
  try {
    return nlohmann::json::parse(text).dump(2);
  } catch (const nlohmann::json::exception&) {
    return text;
  }
}

using SourceView = RtsrShaderSourceCache::View;

// Whether a shader of this bytecode type can carry the source it was compiled
// from in a form that is read here.
bool MayCarrySource(rtsr::RTSR_BYTECODE_TYPE type) {
  return type == rtsr::RTSR_BYTECODE_TYPE_DXIL || type == rtsr::RTSR_BYTECODE_TYPE_SPIRV;
}

// The views a shader of this bytecode type can be shown in, its default first.
// A shader that carries its source has that as a view of its own, before the
// reconstructed source it stands in for.
std::span<const SourceView> SourceViewsFor(rtsr::RTSR_BYTECODE_TYPE type, bool original) {
  static constexpr SourceView WITH_ORIGINAL[] = {SourceView::Disassembly, SourceView::Original,
                                                 SourceView::Reconstructed, SourceView::Hex};
  static constexpr SourceView RECONSTRUCTABLE[] = {SourceView::Disassembly,
                                                   SourceView::Reconstructed, SourceView::Hex};
  static constexpr SourceView DISASSEMBLY_ONLY[] = {SourceView::Disassembly, SourceView::Hex};
  static constexpr SourceView BYTES_ONLY[] = {SourceView::Hex};
  switch (type) {
  case rtsr::RTSR_BYTECODE_TYPE_DXIL:
  case rtsr::RTSR_BYTECODE_TYPE_SPIRV:
    if (original) {
      return WITH_ORIGINAL;
    }
    return RECONSTRUCTABLE;
  case rtsr::RTSR_BYTECODE_TYPE_DXBC:
    return DISASSEMBLY_ONLY;
  default:
    return BYTES_ONLY;
  }
}

// original is the kind of the shader's original source, which names that view.
const char* SourceViewText(rtsr::RTSR_BYTECODE_TYPE type,
                           SourceView view,
                           rtsr::SourceKind original) {
  switch (view) {
  case SourceView::Disassembly:
    return type == rtsr::RTSR_BYTECODE_TYPE_SPIRV  ? LB::SOURCE_VIEW_SPIRV
           : type == rtsr::RTSR_BYTECODE_TYPE_DXBC ? LB::SOURCE_VIEW_DXBC
                                                   : LB::SOURCE_VIEW_DXIL;
  case SourceView::Reconstructed:
    return type == rtsr::RTSR_BYTECODE_TYPE_SPIRV ? LB::SOURCE_VIEW_GLSL : LB::SOURCE_VIEW_HLSL;
  case SourceView::Hex:
    return LB::SOURCE_VIEW_HEX;
  case SourceView::Original:
    return original == rtsr::SourceKind::Hlsl   ? LB::SOURCE_VIEW_HLSL_ORIGINAL
           : original == rtsr::SourceKind::Glsl ? LB::SOURCE_VIEW_GLSL_ORIGINAL
                                                : LB::SOURCE_VIEW_ORIGINAL;
  }
  return LB::UNKNOWN;
}

// The file dialog's filter for a view's text: source by its language,
// disassembly by the type of bytecode it was disassembled from.
const char* SourceFilter(rtsr::SourceKind kind, rtsr::RTSR_BYTECODE_TYPE type) {
  switch (kind) {
  case rtsr::SourceKind::Hlsl:
    return LB::SOURCE_FILTER_HLSL;
  case rtsr::SourceKind::Glsl:
    return LB::SOURCE_FILTER_GLSL;
  default:
    return type == rtsr::RTSR_BYTECODE_TYPE_SPIRV ? LB::SOURCE_FILTER_SPIRV
                                                  : LB::SOURCE_FILTER_DXIL;
  }
}

// The view that shows a text form of a shader.
SourceView ViewOf(ShaderForm form) {
  switch (form) {
  case ShaderForm::Source:
    return SourceView::Reconstructed;
  case ShaderForm::Original:
    return SourceView::Original;
  default:
    return SourceView::Disassembly;
  }
}

// A shader as a summary names it: the hash and the entry point as the panel
// shows them, and the stage.
std::string ShaderSubject(const rtsr::ShaderSummary& shader) {
  return HashText(shader.BytecodeHash) + " (" + shader.EntrypointName + "), " +
         StageText(shader.Stage);
}

// Studio's status bar shows one line: what was done last, by Studio or by a
// module. A line break would put the rest of the text below the bar.
void SetStatus(const std::string& text) {
  std::string line;
  line.reserve(text.size());
  for (const char c : text) {
    if (c != '\n' && c != '\r') {
      line += c;
    } else if (!line.empty() && line.back() != ' ') {
      line += ' ';
    }
  }
  BaseContext::GetBaseInstance().SetStatusMessage(line, rtsr::MODULE_NAME);
}

// How the status bar names a folder: by its name. The log names it by its path.
std::string FolderName(const std::filesystem::path& folder) {
  const std::filesystem::path name = folder.filename();
  return PathText(name.empty() ? folder : name);
}

// A count as the label words it, after a space. Empty for zero.
std::string CountText(const char* label, size_t count) {
  if (count == 0) {
    return {};
  }
  char text[160];
  std::snprintf(text, sizeof(text), label, count);
  return std::string(" ") + text;
}

// The counts above zero as one sentence after a space: what introduces them,
// then each as its label words it. Empty when all are zero.
std::string CountsText(const char* introduction,
                       std::initializer_list<std::pair<const char*, size_t>> counts) {
  std::string listed;
  for (const auto& [label, count] : counts) {
    if (count != 0) {
      listed += listed.empty() ? "" : ",";
      listed += CountText(label, count);
    }
  }
  return listed.empty() ? listed : std::string(" ") + introduction + listed + ".";
}

// The pipelines of an apply to many as a summary counts them: those that were
// replaced and those that ran the edit already, then what left a pipeline as
// it was, as far as it happened.
std::string OutcomeSummary(size_t replaced,
                           size_t alreadyApplied,
                           size_t refused,
                           size_t gone,
                           size_t leftOut,
                           size_t notReached) {
  char counts[160];
  std::snprintf(counts, sizeof(counts), LB::IMPORT_APPLY_SUMMARY, replaced, alreadyApplied);
  return counts + CountsText(LB::IMPORT_NOT_REPLACED, {{LB::IMPORT_COUNT_REFUSED, refused},
                                                       {LB::IMPORT_COUNT_GONE, gone},
                                                       {LB::IMPORT_COUNT_LEFT_OUT, leftOut},
                                                       {LB::IMPORT_COUNT_NOT_REACHED, notReached}});
}

} // namespace

RtsrShaderPanel::RtsrShaderPanel(RtsrModule& module)
    : m_Module(module),
      m_Store(module.Store()),
      m_PipelineViewer("RTSRPipelineViewer"),
      m_YamlTreeViewer(),
      m_SourceViewer("RTSRSourceViewer"),
      m_Log("RTSRLog"),
      m_SourceCache(m_Store),
      m_ImportJob(m_Store, module.Replacements()),
      m_BatchJob(m_Store, module.Replacements()),
      m_Report("RTSRReport") {
  m_YamlTreeViewer.SetTextEditor(&m_PipelineViewer.GetEditor());
  m_PipelineViewer.GetEditor().SetShowWhitespaces(false);
  m_PipelineViewer.GetEditor().SetTabSize(4);
  m_PipelineViewer.GetEditor().SetLanguageDefinition(TextEditorWidget::GetYamlLanguageDefinition());
  m_PipelineViewer.SetConfig(gits::ImGuiHelper::TextEditorWidget::CONFIG_NO_TOOLBAR);
  m_SourceViewer.SetConfig(gits::ImGuiHelper::TextEditorWidget::CONFIG_NO_TOOLBAR);
  m_SourceViewer.GetEditor().SetLanguageDefinition(TextEditor::LanguageDefinition::HLSL());
  m_SourceViewer.GetEditor().SetReadOnly(true);

  auto logConfig = gits::ImGuiHelper::TextEditorWidget::CONFIG_NO_TOOLBAR;
  logConfig.ScrollToBottom = true;
  m_Log.SetConfig(logConfig);
  m_ExportOptions.Stages.fill(true);

  m_Report.SetConfig(gits::ImGuiHelper::TextEditorWidget::CONFIG_NO_TOOLBAR);
  m_Report.GetEditor().SetColorizerEnable(false);
  m_Report.GetEditor().SetShowWhitespaces(false);
  m_Report.GetEditor().SetReadOnly(true);

  OnThemeChanged();
}

void RtsrShaderPanel::OnThemeChanged() {
  m_PipelineViewer.UpdatePalette();
  m_SourceViewer.UpdatePalette();
  m_Report.UpdatePalette();
  //m_Log.UpdatePalette();
}

// **********************************************************************************************
// * Session state, driven by events                                                            *
// **********************************************************************************************

void RtsrShaderPanel::OnRtsrEvent(const RtsrEvent& event) {
  switch (event.EventType) {
  case RtsrEvent::Type::SessionOpened:
    ClearSession();
    m_State = SessionState::Open;
    m_ApplicationName = event.ApplicationName;
    m_ApplicationPath = event.ApplicationPath;
    m_UsedApi = event.UsedApi;
    break;

  case RtsrEvent::Type::ShaderSourceReady:
    // Notification only; the visible stage reads the current cache in RenderShader.
    break;

  case RtsrEvent::Type::ReplacementUpdated:
    // The visible stage reads its operation from the replacement service. The
    // pipelines that run a replacement are read again before they are next
    // drawn.
    m_ReplacedDirty = true;
    break;

  case RtsrEvent::Type::SessionClosed:
    // Everything stays: which rows there are, which one is selected, and where
    // the list is scrolled. Only the run is over.
    m_State = SessionState::Ended;
    for (auto& entry : m_Drafts) {
      entry.second.Operation.reset();
    }
    m_ResetOperations.clear();
    m_PipelineNotices.clear();
    // No pipeline runs a replacement any more.
    m_ReplacedDirty = true;
    break;

  case RtsrEvent::Type::PipelineCreated:
    AddOrUpdateRow(event);
    break;

  case RtsrEvent::Type::PipelineEligibilityChanged:
    if (m_Selected == event.PipelineId && m_SelectedRecord) {
      const auto pipeline = m_Store.Pipeline(event.PipelineId);
      if (pipeline && pipeline->Incarnation == m_SelectedRecord->Incarnation) {
        m_SelectedRecord->ReplacementEligible = pipeline->ReplacementEligible;
        m_SelectedRecord->ReplacementDiagnostic = pipeline->ReplacementDiagnostic;
      }
    }
    break;

  case RtsrEvent::Type::PipelineNamed: {
    const auto it = m_RowByPipelineId.find(event.PipelineId);
    if (it != m_RowByPipelineId.end()) {
      m_Pipelines[it->second].Name = event.Name;
      m_VisibleRowsDirty = true;
      if (m_Selected == event.PipelineId) {
        RefreshSelection();
      }
    }
    break;
  }

  case RtsrEvent::Type::PipelineDeleted:
    RemoveRow(event.PipelineId);
    break;

  case RtsrEvent::Type::ShaderCreated:
    // Nothing to keep: shaders are shown per pipeline, read from the store, and
    // the count in the banner comes from there too.
    break;

  case RtsrEvent::Type::TimeStatsUpdated:
    // The performance tab's business.
    break;

  case RtsrEvent::Type::JobFinished:
    TakeExportResult();
    TakeImportResults();
    break;

  case RtsrEvent::Type::Log:
    LOG_INFO << event.Text;
    break;
  }
}

void RtsrShaderPanel::AddOrUpdateRow(const RtsrEvent& event) {
  const auto it = m_RowByPipelineId.find(event.PipelineId);
  if (it != m_RowByPipelineId.end()) {
    // The client reused an id, so the row describes a different pipeline now.
    ClearPipelineDrafts(event.PipelineId);
    auto& row = m_Pipelines[it->second];
    row.Type = event.PipelineType;
    row.StageCount = event.StageCount;
    if (m_Selected == event.PipelineId) {
      RefreshSelection();
    }
  } else {
    m_RowByPipelineId.emplace(event.PipelineId, m_Pipelines.size());
    m_Pipelines.push_back(
        PipelineRow{event.PipelineId, event.PipelineType, event.StageCount, std::string{}});
  }
  IndexPipeline(event.PipelineId);
  // A pipeline that is reported again has lost its replacement.
  m_ReplacedDirty = true;
  m_VisibleRowsDirty = true;
}

void RtsrShaderPanel::IndexPipeline(rtsr::RTSR_ID id) {
  UnindexPipeline(id);
  // One read of the pipeline's bindings for each pipeline that is reported.
  // It copies neither bytecode nor state. A pipeline that has gone again
  // since the event binds nothing, and its release follows.
  std::vector<ShaderUse> uses;
  for (const rtsr::ShaderSummary& shader : m_Store.PipelineShaders(id)) {
    ShaderUse use{shader.BytecodeHash, shader.EntrypointName, shader.Stage};
    m_PipelinesByShader[use].insert(id);
    uses.push_back(std::move(use));
  }
  if (!uses.empty()) {
    m_ShaderUses.emplace(id, std::move(uses));
  }
}

void RtsrShaderPanel::UnindexPipeline(rtsr::RTSR_ID id) {
  const auto uses = m_ShaderUses.find(id);
  if (uses == m_ShaderUses.end()) {
    return;
  }
  for (const ShaderUse& use : uses->second) {
    const auto pipelines = m_PipelinesByShader.find(use);
    if (pipelines != m_PipelinesByShader.end()) {
      pipelines->second.erase(id);
      if (pipelines->second.empty()) {
        m_PipelinesByShader.erase(pipelines);
      }
    }
  }
  m_ShaderUses.erase(uses);
}

const std::set<rtsr::RTSR_ID>* RtsrShaderPanel::PipelinesUsing(
    const rtsr::ShaderSummary& shader) const {
  const auto pipelines =
      m_PipelinesByShader.find(ShaderUse{shader.BytecodeHash, shader.EntrypointName, shader.Stage});
  return pipelines == m_PipelinesByShader.end() ? nullptr : &pipelines->second;
}

void RtsrShaderPanel::RemoveRow(rtsr::RTSR_ID id) {
  const auto it = m_RowByPipelineId.find(id);
  if (it == m_RowByPipelineId.end()) {
    return;
  }

  const size_t index = it->second;
  m_Pipelines.erase(m_Pipelines.begin() + static_cast<std::ptrdiff_t>(index));
  m_RowByPipelineId.erase(it);

  // Rows stay in creation order, which is the order the user has been watching
  // them appear in, so everything behind the hole shifts down by one.
  for (auto& entry : m_RowByPipelineId) {
    if (entry.second > index) {
      --entry.second;
    }
  }

  UnindexPipeline(id);
  m_ReplacedDirty = true;
  m_VisibleRowsDirty = true;
  ClearPipelineDrafts(id);
  if (m_Selected == id) {
    SelectPipeline(std::nullopt);
  }
}

void RtsrShaderPanel::ClearPipelineDrafts(rtsr::RTSR_ID pipelineId) {
  for (auto draft = m_Drafts.begin(); draft != m_Drafts.end();) {
    draft = draft->first.Pipeline == pipelineId ? m_Drafts.erase(draft) : std::next(draft);
  }
  std::erase_if(m_ImportedTexts,
                [pipelineId](const auto& text) { return text.first.Pipeline == pipelineId; });
  m_ResetOperations.erase(pipelineId);
  m_PipelineNotices.erase(pipelineId);
  if (m_EditorKey.has_value() && m_EditorKey->Pipeline == pipelineId) {
    m_EditorKey.reset();
    m_DisplayedSource.reset();
    m_SourceViewer.SetText({});
  }
}

void RtsrShaderPanel::ClearSession() {
  m_SourceCache.Clear();
  m_Drafts.clear();
  // A checked folder stays, for the next run. What was applied from it went
  // with this one.
  m_ImportedTexts.clear();
  m_OriginalPicked.reset();
  ++m_Run;
  m_Import.Report = m_Import.CheckReport;
  // An edit that was applied to many pipelines went with the run as well, and
  // one that waits to be confirmed was built for it.
  DiscardBatch();
  m_EditorKey.reset();
  m_ResetOperations.clear();
  m_PipelineNotices.clear();
  m_DisplayedSource.reset();
  m_SourceViewer.SetText({});
  m_State = SessionState::Idle;
  m_ApplicationName.clear();
  m_ApplicationPath.clear();
  m_UsedApi = rtsr::RTSR_API_UNKNOWN;
  m_RunContext = {};

  m_Pipelines.clear();
  m_RowByPipelineId.clear();
  m_PipelinesByShader.clear();
  m_ShaderUses.clear();
  m_Replaced.clear();
  m_ReplacedDirty = true;
  m_VisibleRows.clear();
  m_VisibleRowsDirty = true;
  m_RevealAttemptsLeft = 0;

  SelectPipeline(std::nullopt);
}

void RtsrShaderPanel::SetRunContext(RtsrRunContext context) {
  m_RunContext = std::move(context);
}

void RtsrShaderPanel::CancelExport() {
  m_ExportJob.Cancel();
}

void RtsrShaderPanel::DiscardImport() {
  // No line may be left saying that a step is under way. What has finished
  // says what came of it before it is dropped, and a step that was running
  // is cancelled. Read before the results are taken: a step that is no longer
  // running has left its result, so only one that was can end unreported.
  const bool running = m_ImportJob.IsRunning();
  TakeImportResults();
  if (running) {
    SetStatus(m_ImportJob.IsApplying() ? LB::IMPORT_APPLY_CANCELLED : LB::IMPORT_CHECK_CANCELLED);
  }
  m_ImportJob.Discard();
  m_Import = {};
  // The confirmation of its Apply is not asked any more.
  if (m_Confirmation.has_value() && m_Confirmation->Import) {
    m_Confirmation.reset();
    m_OpenConfirmation = false;
  }
}

void RtsrShaderPanel::DiscardBatch() {
  m_BatchJob.Discard();
  m_Batch = {};
  m_Confirmation.reset();
  m_OpenConfirmation = false;
}

void RtsrShaderPanel::RebuildVisibleRows() {
  m_VisibleRowsDirty = false;
  m_VisibleRows.clear();
  m_VisibleRows.reserve(m_Pipelines.size());

  const std::string filter = ToLower(m_Filter);
  // A filter that can begin a bytecode hash also lists the pipelines that
  // bind such a shader, at any stage and with any entry point. The lookup is
  // ordered by the hash first, so the entries of one bytecode follow each
  // other.
  std::set<rtsr::RTSR_ID> byShader;
  if (CanBeginHash(filter)) {
    std::optional<rtsr::RTSR_HASH> hash;
    bool matches = false;
    for (const auto& [use, pipelines] : m_PipelinesByShader) {
      if (hash != use.Hash) {
        hash = use.Hash;
        matches = HashBeginsWith(use.Hash, filter);
      }
      if (matches) {
        byShader.insert(pipelines.begin(), pipelines.end());
      }
    }
  }

  for (size_t i = 0; i < m_Pipelines.size(); ++i) {
    if (!m_PipelineTypeFilters[m_Pipelines[i].Type]) {
      continue;
    }
    if (filter.empty() || ToLower(m_Pipelines[i].Name).find(filter) != std::string::npos ||
        std::to_string(m_Pipelines[i].Id).find(filter) != std::string::npos ||
        byShader.contains(m_Pipelines[i].Id)) {
      m_VisibleRows.push_back(i);
    }
  }
}

std::optional<size_t> RtsrShaderPanel::VisiblePositionOf(rtsr::RTSR_ID id) const {
  for (size_t position = 0; position < m_VisibleRows.size(); ++position) {
    if (m_Pipelines[m_VisibleRows[position]].Id == id) {
      return position;
    }
  }
  return std::nullopt;
}

void RtsrShaderPanel::SelectPipeline(std::optional<rtsr::RTSR_ID> id) {
  m_Selected = id;
  RefreshSelection();
}

void RtsrShaderPanel::RefreshSelection() {
  m_SelectedRecord.reset();
  m_SelectedShaders.clear();
  m_PipelineViewer.SetText({});

  if (!m_Selected.has_value()) {
    return;
  }

  m_SelectedRecord = m_Store.Pipeline(*m_Selected);
  if (!m_SelectedRecord.has_value()) {
    // It went away between the click and the read.
    m_Selected.reset();
    return;
  }

  m_SelectedShaders = m_Store.PipelineShaders(*m_Selected);
  const auto& pipelineJson = PrettyJson(m_SelectedRecord->State);
  auto yml = orderedJsonStrToYaml(pipelineJson);
  auto ymlStr = YAML::Dump(yml);
  m_YamlTreeViewer.SetYAMLText(ymlStr);
  m_PipelineViewer.SetText(ymlStr);
}

void RtsrShaderPanel::RevealPipeline(rtsr::RTSR_ID id) {
  const auto it = m_RowByPipelineId.find(id);
  if (it == m_RowByPipelineId.end()) {
    return;
  }
  SelectPipeline(id);

  RebuildVisibleRows();
  if (!VisiblePositionOf(id).has_value()) {
    // The active filters hide the row we were asked to show.
    m_Filter[0] = '\0';
    m_PipelineTypeFilters[m_Pipelines[it->second].Type] = true;
    RebuildVisibleRows();
  }
  m_RevealAttemptsLeft = REVEAL_ATTEMPTS;
}

// **********************************************************************************************
// * Rendering                                                                                  *
// **********************************************************************************************

void RtsrShaderPanel::Render() {
  RenderSession();
  ImGui::Separator();

  // Each pane is a child window so that the tables inside them have a definite
  // height to scroll within.
  ImGui::BeginChild("RtsrBrowser");
  if (ImGui::BeginTable("RtsrPanes", 2,
                        ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
    ImGui::TableNextColumn();
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::BeginChild("RtsrListPane", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Border);

    RenderPipelineList();
    ImGui::EndChild();
    ImGui::PopStyleVar();

    ImGui::TableNextColumn();
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::BeginChild("RtsrDetailPane", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Border);
    RenderPipelineDetail();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::EndTable();
  }
  ImGui::EndChild();

  // Here rather than in RenderShader, which does not run while a source is
  // being prepared or nothing is selected.
  RenderShaderFileDialog();
  RenderImportFolderDialog();
}

void RtsrShaderPanel::RenderSession() {
  if (m_State == SessionState::Idle) {
    ImGui::TextUnformatted(LB::WAITING_FOR_CLIENT);
    return;
  }

  if (m_State == SessionState::Ended) {
    ImGui::TextUnformatted(LB::SESSION_ENDED);
  }

  ImGui::Text("%s: %s", LB::SESSION_APPLICATION, m_ApplicationName.c_str());
  ImGui::Text("%s: %s", LB::SESSION_PATH, m_ApplicationPath.c_str());
  ImGui::Text("%s: %s", LB::SESSION_API, ApiText(m_UsedApi));
  // Read from the store rather than counted here, so this reports everything
  // received even when the tables are a frame behind during a burst.
  ImGui::Text("%s: %zu pipelines, %zu shaders", LB::SESSION_CONTENTS, m_Store.PipelineCount(),
              m_Store.ShaderCount());
}

void RtsrShaderPanel::PipelineToggleButton(const std::string& label,
                                           const std::string& hint,
                                           rtsr::RTSR_PIPELINE_TYPE type) {
  if (m_PipelineTypeFilters[type]) {
    ImGuiHelper::PushButtonStyle(ImGuiHelper::ButtonStyle::BUTTON_STYLE_SUCCESS);
  } else {
    ImGuiHelper::PushButtonStyle(ImGuiHelper::ButtonStyle::BUTTON_STYLE_FAILURE);
  }
  if (ImGui::Button(label.c_str())) {
    m_PipelineTypeFilters[type] = !m_PipelineTypeFilters[type];
    m_VisibleRowsDirty = true;
  }
  ImGuiHelper::AddTooltip(hint);
  ImGuiHelper::PopButtonStyle();
}

void RtsrShaderPanel::RenderPipelineList() {
  auto area = ImGui::GetContentRegionAvail();
  auto size = ImGuiHelper::WidthOf(ImGuiHelper::Widgets::Button, RtsrLabels::PIPELINES_FILTER_CMP) +
              ImGuiHelper::WidthOf(ImGuiHelper::Widgets::Button, RtsrLabels::PIPELINES_FILTER_GFX) +
              ImGuiHelper::WidthOf(ImGuiHelper::Widgets::Button, RtsrLabels::EXPORT_SHADERS) +
              ImGui::GetStyle().ItemSpacing.x * 2.0f;
  auto width = area.x - size - ImGui::GetStyle().ItemSpacing.x;
  ImGui::PushItemWidth(width);
  if (ImGui::InputTextWithHint("##RtsrFilter", LB::FILTER_HINT, m_Filter, sizeof(m_Filter))) {
    m_VisibleRowsDirty = true;
  }
  ImGui::PopItemWidth();
  ImGuiHelper::AddTooltip(LB::FILTER_TOOLTIP);

  ImGui::SameLine();
  PipelineToggleButton(RtsrLabels::PIPELINES_FILTER_CMP, RtsrLabels::PIPELINES_FILTER_CMP_HINT,
                       rtsr::RTSR_PIPELINE_TYPE::RTSR_PIPELINE_TYPE_COMPUTE);
  ImGui::SameLine();
  PipelineToggleButton(RtsrLabels::PIPELINES_FILTER_GFX, RtsrLabels::PIPELINES_FILTER_GFX_HINT,
                       rtsr::RTSR_PIPELINE_TYPE::RTSR_PIPELINE_TYPE_GRAPHICS);

  if (m_VisibleRowsDirty) {
    RebuildVisibleRows();
    if (m_Selected.has_value() && !VisiblePositionOf(*m_Selected).has_value()) {
      SelectPipeline(std::nullopt);
    }
  }

  ImGui::SameLine();
  ImGui::BeginDisabled(m_Pipelines.empty() || m_ExportJob.IsRunning());
  if (ImGui::Button(LB::EXPORT_SHADERS)) {
    if (m_ExportOptions.Folder.empty()) {
      // Next to what the run came from: the stream, or the captured application.
      m_ExportOptions.Folder = m_RunContext.Source.parent_path().string();
    }
    ImGui::OpenPopup(LB::EXPORT_TITLE);
  }
  ImGui::EndDisabled();
  ImGuiHelper::AddTooltip(LB::EXPORT_SHADERS_HINT);
  RenderExportModal();
  RenderExportProgress();
  RenderImport();
  RenderBatch();
  // Both are opened from the rows above, and belong to neither.
  RenderBatchConfirmation();
  RenderReport();

  // The rows mark the pipelines that run a replacement, which the replacement
  // service is asked for again only after something that can change them.
  if (m_ReplacedDirty) {
    m_ReplacedDirty = false;
    m_Replaced = m_Module.Replacements().ReplacedStages();
  }

  constexpr auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                         ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY |
                         ImGuiTableFlags_Resizable;
  if (!ImGui::BeginTable("RtsrPipelines", 4, flags)) {
    return;
  }

  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn(LB::COLUMN_ID);
  ImGui::TableSetupColumn(LB::COLUMN_NAME);
  ImGui::TableSetupColumn(LB::COLUMN_TYPE);
  ImGui::TableSetupColumn(LB::COLUMN_STAGES);
  ImGui::TableHeadersRow();

  // Which row to reveal, resolved here rather than when it was asked for,
  // because pipelines arriving meanwhile move it.
  std::optional<int> reveal;
  if (m_RevealAttemptsLeft > 0 && m_Selected.has_value()) {
    if (const auto position = VisiblePositionOf(*m_Selected)) {
      reveal = static_cast<int>(*position);
    }
  }
  // Counted down here rather than where the row is submitted, so a row that
  // never gets submitted cannot keep the request alive indefinitely.
  m_RevealAttemptsLeft = reveal.has_value() ? m_RevealAttemptsLeft - 1 : 0;

  // A replay creates thousands of pipelines, so only the rows on screen are
  // built.
  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(m_VisibleRows.size()));
  // A row to reveal is almost always outside the range the clipper would build,
  // and a row that is never submitted has no position to scroll to. Forcing it
  // in lets the row ask to be centred itself, which is how ImGui's own list box
  // reveals its selection.
  if (reveal.has_value()) {
    clipper.IncludeItemByIndex(*reveal);
  }
  while (clipper.Step()) {
    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
      const auto& row = m_Pipelines[m_VisibleRows[static_cast<size_t>(i)]];
      const std::string id = std::to_string(row.Id);

      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      // The id is unique, so it identifies the row to ImGui as well and the
      // selection survives the list growing underneath it.
      const bool selected = m_Selected == row.Id;
      if (ImGui::Selectable(id.c_str(), selected, ImGuiSelectableFlags_SpanAllColumns)) {
        SelectPipeline(row.Id);
      }
      if (reveal == i) {
        // Derived from the row's own rectangle, so the frozen header row and the
        // real row height are accounted for. Halfway down the list, except for a
        // row close enough to an end that the list cannot scroll that far, which
        // ImGui snaps to the edge instead.
        ImGui::SetScrollHereY(0.5f);
        // A scroll only takes effect on the next render, so the row being on
        // screen is what says the target was computed from settled geometry and
        // has since been applied. Until then, keep asking.
        if (ImGui::IsItemVisible()) {
          m_RevealAttemptsLeft = 0;
        }
      }
      if (m_Replaced.contains(row.Id)) {
        ImGui::SameLine();
        ImGui::TextColored(ImGuiHelper::Colors::SUCCESS, "%s", LB::PIPELINE_REPLACED);
        ImGuiHelper::AddTooltip(LB::PIPELINE_REPLACED_HINT);
      }

      ImGui::TableNextColumn();
      ImGui::TextUnformatted(row.Name.empty() ? LB::UNNAMED_PIPELINE : row.Name.c_str());
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(PipelineTypeText(row.Type));
      ImGui::TableNextColumn();
      ImGui::Text("%zu", row.StageCount);
    }
  }

  ImGui::EndTable();
}

void RtsrShaderPanel::RenderExportModal() {
  using Scope = RtsrShaderExportJob::Scope;

  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                          ImVec2(0.5f, 0.5f));
  if (!ImGui::BeginPopupModal(LB::EXPORT_TITLE, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    return;
  }
  ExportOptions& options = m_ExportOptions;

  ImGui::TextUnformatted(LB::EXPORT_STAGES);
  for (size_t i = 0; i < options.Stages.size(); ++i) {
    if (i != 0) {
      ImGui::SameLine();
    }
    ImGui::Checkbox(StageText(RtsrShaderExportJob::STAGES[i]), &options.Stages[i]);
  }

  ImGui::TextUnformatted(LB::EXPORT_PIPELINES);
  if (ImGui::RadioButton(LB::EXPORT_PIPELINES_ALL, options.Scope == Scope::All)) {
    options.Scope = Scope::All;
  }
  if (ImGui::RadioButton(LB::EXPORT_PIPELINES_FILTERED, options.Scope == Scope::Listed)) {
    options.Scope = Scope::Listed;
  }

  ImGui::Checkbox(LB::EXPORT_SOURCES, &options.Sources);
  ImGuiHelper::AddTooltip(LB::EXPORT_SOURCES_HINT);
  ImGui::Checkbox(LB::EXPORT_DISASSEMBLY, &options.Disassembly);
  ImGuiHelper::AddTooltip(LB::EXPORT_DISASSEMBLY_HINT);

  ImGui::TextUnformatted(LB::EXPORT_CONTEXT);
  ImGui::Checkbox(LB::EXPORT_PIPELINE_DATA, &options.PipelineData);
  ImGuiHelper::AddTooltip(LB::EXPORT_PIPELINE_DATA_HINT);

  // Shown unticked while there is nothing to export, without losing the choice.
  const bool hasFrames = m_Module.Performance().FrameCount() != 0;
  bool unticked = false;
  ImGui::BeginDisabled(!hasFrames);
  ImGui::Checkbox(LB::EXPORT_PERFORMANCE, hasFrames ? &options.Performance : &unticked);
  ImGui::EndDisabled();
  // A disabled item reports hovering only when asked to.
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", hasFrames ? LB::EXPORT_PERFORMANCE_HINT : LB::EXPORT_PERFORMANCE_NONE);
  }

  ImGui::Checkbox(LB::EXPORT_METADATA, &options.Metadata);
  ImGuiHelper::AddTooltip(LB::EXPORT_METADATA_HINT);

  ImGui::TextUnformatted(LB::EXPORT_FOLDER);
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 30.0f);
  ImGui::InputText("##RtsrExportFolder", options.Folder.data(), options.Folder.size() + 1,
                   ImGuiInputTextFlags_ReadOnly);
  ImGui::SameLine();
  if (ImGui::Button(LB::BROWSE)) {
    // No filter puts the dialog in directory mode.
    IGFD::FileDialogConfig config;
    config.path = options.Folder;
    config.flags = ImGuiFileDialogFlags_Modal;
    ImGuiFileDialog::Instance()->OpenDialog(EXPORT_FOLDER_DIALOG, LB::EXPORT_FOLDER_HINT, nullptr,
                                            config);
  }
  ImGuiHelper::AddTooltip(LB::EXPORT_FOLDER_HINT);

  const ImVec2 viewport = ImGui::GetMainViewport()->Size;
  if (ImGuiFileDialog::Instance()->Display(EXPORT_FOLDER_DIALOG, ImGuiWindowFlags_NoCollapse,
                                           ImVec2(viewport.x * 0.5f, viewport.y * 0.5f),
                                           viewport)) {
    if (ImGuiFileDialog::Instance()->IsOk()) {
      options.Folder = ImGuiFileDialog::Instance()->GetCurrentPath();
    }
    ImGuiFileDialog::Instance()->Close();
  }

  const bool anyStage =
      std::find(options.Stages.begin(), options.Stages.end(), true) != options.Stages.end();
  ImGui::BeginDisabled(options.Folder.empty() || !anyStage ||
                       (options.Scope == Scope::Listed && m_VisibleRows.empty()));
  if (ImGui::Button(LB::EXPORT)) {
    StartExport();
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button(LB::CANCEL)) {
    ImGui::CloseCurrentPopup();
  }

  ImGui::EndPopup();
}

void RtsrShaderPanel::StartExport() {
  using Scope = RtsrShaderExportJob::Scope;

  rtsr::SessionStore::SnapshotFilter filter;
  filter.IncludeState = m_ExportOptions.PipelineData;
  filter.Stages.emplace();
  for (size_t i = 0; i < m_ExportOptions.Stages.size(); ++i) {
    if (m_ExportOptions.Stages[i]) {
      filter.Stages->insert(RtsrShaderExportJob::STAGES[i]);
    }
  }
  if (m_ExportOptions.Scope == Scope::Listed) {
    filter.Pipelines.emplace();
    for (const size_t row : m_VisibleRows) {
      filter.Pipelines->insert(m_Pipelines[row].Id);
    }
  }

  RtsrShaderExportJob::Request request;
  request.Snapshot = m_Store.Snapshot(filter);
  request.Stages = std::move(*filter.Stages);
  request.PipelineScope = m_ExportOptions.Scope;
  request.Folder = m_ExportOptions.Folder;
  request.PlayerPath = BaseContext::GetBaseInstance().GetGITSPlayerPath();
  request.Run = m_RunContext;
  request.Sources = m_ExportOptions.Sources;
  request.Disassembly = m_ExportOptions.Disassembly;
  request.PipelineData = m_ExportOptions.PipelineData;
  request.Metadata = m_ExportOptions.Metadata;
  request.Performance = m_ExportOptions.Performance;
  if (request.Performance) {
    const PerformanceStats& performance = m_Module.Performance();
    std::vector<float> positions;
    std::vector<float> presentToPresent;
    std::vector<size_t> frameNumbers;
    performance.ReadFrameSeries(positions, presentToPresent, frameNumbers);
    if (!frameNumbers.empty()) {
      request.Timings = RtsrShaderExportJob::TimingWindow{
          performance.ReadWindow(0, SIZE_MAX), frameNumbers.front(), frameNumbers.back()};
    }
  }

  SetStatus(LB::EXPORT_STARTED);
  m_ExportJob.Start(std::move(request));
}

void RtsrShaderPanel::RenderExportProgress() {
  if (!m_ExportJob.IsRunning()) {
    return;
  }
  const auto counts = m_ExportJob.Progress();
  char overlay[64];
  std::snprintf(overlay, sizeof(overlay), LB::EXPORT_PROGRESS, counts.Done, counts.Total);
  const float cancelWidth = ImGuiHelper::WidthOf(ImGuiHelper::Widgets::Button, LB::CANCEL) +
                            ImGui::GetStyle().ItemSpacing.x;
  ImGui::ProgressBar(
      counts.Total == 0 ? 0.0f : static_cast<float>(counts.Done) / static_cast<float>(counts.Total),
      ImVec2(ImGui::GetContentRegionAvail().x - cancelWidth, 0.0f), overlay);
  ImGui::SameLine();
  if (ImGui::Button(LB::CANCEL)) {
    m_ExportJob.Cancel();
  }
}

void RtsrShaderPanel::TakeExportResult() {
  const auto result = m_ExportJob.TakeResult();
  if (!result.has_value()) {
    return;
  }

  std::string headline;
  if (!result->Error.empty()) {
    headline = std::string(LB::EXPORT_FAILED) + " " + result->Error;
  } else if (result->Cancelled) {
    headline = LB::EXPORT_CANCELLED;
  } else if (result->Exported + result->Failed == 0) {
    headline = LB::EXPORT_NOTHING;
  } else {
    headline = LB::EXPORT_SUCCEEDED;
  }
  char counts[160];
  std::snprintf(counts, sizeof(counts), LB::EXPORT_SUMMARY, result->Pipelines, result->Exported,
                result->Failed);

  // The status bar has the shaders of an export that wrote some, and the name
  // of the folder of one that finished. The log has every count and the path.
  std::string status = headline;
  if (result->Error.empty() && result->Exported + result->Failed != 0) {
    status += std::string(" ") + counts;
    if (!result->Cancelled && !result->OutputFolder.empty()) {
      status += std::string(" ") + LB::EXPORT_FOLDER + ": " + FolderName(result->OutputFolder);
    }
  }
  SetStatus(status);

  std::string summary = headline + " " + counts;
  if (result->Originals + result->OriginalFailures != 0) {
    std::snprintf(counts, sizeof(counts), LB::EXPORT_SUMMARY_ORIGINALS, result->Originals,
                  result->OriginalFailures);
    summary += " ";
    summary += counts;
  }
  if (result->Disassemblies + result->DisassemblyFailures != 0) {
    std::snprintf(counts, sizeof(counts), LB::EXPORT_SUMMARY_DISASSEMBLY, result->Disassemblies,
                  result->DisassemblyFailures);
    summary += " ";
    summary += counts;
  }
  if (result->Sources + result->SourceFailures != 0) {
    std::snprintf(counts, sizeof(counts), LB::EXPORT_SUMMARY_SOURCES, result->Sources,
                  result->SourceFailures);
    summary += " ";
    summary += counts;
  }
  if (!result->OutputFolder.empty()) {
    summary += " ";
    summary += result->OutputFolder.string();
    // The folder an import offers first. One that failed has no manifest.
    if (result->Error.empty()) {
      m_ExportedFolder = result->OutputFolder;
    }
  }
  LOG_INFO << summary;
}

void RtsrShaderPanel::RenderImport() {
  // Its Cancel has the label of the export's, which can be on screen with it.
  ImGui::PushID("RtsrImport");
  const bool running = m_ImportJob.IsRunning();

  ImGui::BeginDisabled(running);
  if (ImGui::Button(LB::IMPORT_SHADERS)) {
    OpenImportFolderDialog();
  }
  ImGui::EndDisabled();
  ImGuiHelper::AddTooltip(LB::IMPORT_SHADERS_HINT);

  if (running) {
    const auto counts = m_ImportJob.Progress();
    char overlay[64];
    std::snprintf(overlay, sizeof(overlay),
                  m_ImportJob.IsApplying() ? LB::IMPORT_APPLY_PROGRESS : LB::IMPORT_CHECK_PROGRESS,
                  counts.Done, counts.Total);
    const float cancelWidth = ImGuiHelper::WidthOf(ImGuiHelper::Widgets::Button, LB::CANCEL) +
                              ImGui::GetStyle().ItemSpacing.x;
    ImGui::SameLine();
    ImGui::ProgressBar(counts.Total == 0
                           ? 0.0f
                           : static_cast<float>(counts.Done) / static_cast<float>(counts.Total),
                       ImVec2(ImGui::GetContentRegionAvail().x - cancelWidth, 0.0f), overlay);
    ImGui::SameLine();
    if (ImGui::Button(LB::CANCEL)) {
      m_ImportJob.Cancel();
    }
    ImGui::PopID();
    return;
  }

  if (!m_Import.Folder.empty()) {
    using Scope = RtsrShaderImportJob::Scope;
    const bool live = m_State == SessionState::Open;
    // An edit of the editor that is applied to many pipelines, or waits to be
    // confirmed, has the replacing to itself.
    const bool batchBusy = m_BatchJob.IsRunning() || m_Confirmation.has_value();
    ImGui::SameLine();
    ImGui::BeginDisabled(!live || m_Import.Ready == 0 || batchBusy);
    if (ImGui::Button(LB::IMPORT_APPLY)) {
      // Every pipeline of the run is confirmed first, with the counts. Without
      // them, which is when the run is not one to apply to, Apply says why.
      const auto preview = m_ImportEveryPipeline ? m_ImportJob.Preview() : std::nullopt;
      if (preview.has_value()) {
        m_Confirmation =
            BatchConfirmation{true,
                              std::string(LB::BATCH_CONFIRM_IMPORT) + " " +
                                  PathText(m_Import.Folder) + ": " + std::to_string(m_Import.Ready),
                              *preview,
                              {}};
        m_OpenConfirmation = true;
      } else {
        StartImportApply(m_ImportEveryPipeline ? Scope::Run : Scope::Manifest);
      }
    }
    ImGui::EndDisabled();
    // A disabled item reports hovering only when asked to.
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", m_Import.Ready == 0     ? LB::IMPORT_APPLY_NOTHING
                              : !live                 ? LB::IMPORT_APPLY_NO_RUN
                              : batchBusy             ? LB::IMPORT_APPLY_BUSY
                              : m_ImportEveryPipeline ? LB::IMPORT_APPLY_RUN_HINT
                                                      : LB::IMPORT_APPLY_HINT);
    }

    // Both name the folder, which nothing else on the panel does. AddTooltip
    // would read its path as part of a format string.
    const std::string folder = PathText(m_Import.Folder);
    ImGui::SameLine();
    if (ImGui::Button(LB::IMPORT_CHECK_AGAIN)) {
      StartImportCheck(m_Import.Folder);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s\n%s", LB::IMPORT_CHECK_AGAIN_HINT, folder.c_str());
    }

    ImGui::SameLine();
    ImGui::BeginDisabled(m_Import.Report.empty());
    if (ImGui::Button(LB::IMPORT_DETAILS)) {
      char note[128];
      std::snprintf(note, sizeof(note), LB::IMPORT_REPORT_NOTE, RtsrShaderImportJob::REPORT_FILE);
      OpenReport(LB::IMPORT_REPORT_TITLE, m_Import.Report, note);
    }
    ImGui::EndDisabled();
    ImGuiHelper::AddTooltip(LB::IMPORT_DETAILS_HINT);

    ImGui::SameLine();
    if (ImGui::Button(LB::IMPORT_DISCARD)) {
      DiscardImport();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s\n%s", LB::IMPORT_DISCARD_HINT, folder.c_str());
    }

    // On a line of its own: the list pane is narrow.
    ImGui::Checkbox(LB::IMPORT_SCOPE_RUN, &m_ImportEveryPipeline);
    ImGuiHelper::AddTooltip(LB::IMPORT_SCOPE_RUN_HINT);
  }
  ImGui::PopID();
}

void RtsrShaderPanel::OpenImportFolderDialog() {
  // The dialog is the one the export's folder and the editor's files use, and
  // it shows one thing at a time.
  if (ImGuiFileDialog::Instance()->IsOpened()) {
    return;
  }

  // In the folder imported last or else exported last, where confirming takes
  // that folder. Before either, next to what the run came from.
  std::filesystem::path folder = m_RunContext.Source.parent_path();
  if (!m_ImportFolder.empty()) {
    folder = m_ImportFolder;
  } else if (!m_ExportedFolder.empty()) {
    folder = m_ExportedFolder;
  }

  // Paths go to the dialog and come back as narrow strings, not UTF-8, as they
  // do for Studio's own dialogs. No filter puts it in directory mode.
  IGFD::FileDialogConfig config;
  config.path = folder.string();
  config.flags = ImGuiFileDialogFlags_Modal;
  ImGuiFileDialog::Instance()->OpenDialog(IMPORT_FOLDER_DIALOG, LB::IMPORT_FOLDER_HINT, nullptr,
                                          config);
}

void RtsrShaderPanel::RenderImportFolderDialog() {
  auto* dialog = ImGuiFileDialog::Instance();
  const ImVec2 viewport = ImGui::GetMainViewport()->Size;
  if (!dialog->Display(IMPORT_FOLDER_DIALOG, ImGuiWindowFlags_NoCollapse,
                       ImVec2(viewport.x * 0.5f, viewport.y * 0.5f), viewport)) {
    return;
  }

  if (dialog->IsOk()) {
    const std::filesystem::path folder = dialog->GetCurrentPath();
    // The folder an export was made into holds one folder per export, and is
    // easily picked in place of one of them. It is refused here, before a
    // check that could only say the same.
    std::error_code error;
    if (std::filesystem::is_regular_file(folder / SHADER_MANIFEST_FILE, error)) {
      StartImportCheck(folder);
    } else {
      SetStatus(std::string(LB::IMPORT_NO_MANIFEST) + " " + FolderName(folder));
      LOG_INFO << LB::IMPORT_NO_MANIFEST << " " << PathText(folder);
    }
  }
  dialog->Close();
}

void RtsrShaderPanel::StartImportCheck(std::filesystem::path folder) {
  m_Import = {};
  m_ImportFolder = folder;
  SetStatus(std::string(LB::IMPORT_CHECK_STARTED) + " " + FolderName(folder) + "...");
  m_ImportJob.Check(folder, BaseContext::GetBaseInstance().GetGITSPlayerPath());
  m_Import.Folder = std::move(folder);
}

void RtsrShaderPanel::StartImportApply(RtsrShaderImportJob::Scope scope) {
  m_ImportApplyRun = m_Run;
  SetStatus(std::string(LB::IMPORT_APPLY_STARTED) + " " + FolderName(m_Import.Folder) + "...");
  m_ImportJob.Apply(scope);
}

void RtsrShaderPanel::TakeImportResults() {
  if (auto check = m_ImportJob.TakeCheckResult()) {
    std::string status;
    if (!check->Error.empty()) {
      status = std::string(LB::IMPORT_REFUSED) + " " + check->Error;
    } else if (check->Cancelled) {
      status = LB::IMPORT_CHECK_CANCELLED;
    } else {
      char counts[200];
      std::snprintf(counts, sizeof(counts), LB::IMPORT_CHECK_SUMMARY, check->Shaders,
                    check->Unchanged, check->Ready, check->Problems);
      status = std::string(LB::IMPORT_CHECKED) + " " + counts;
      if (!check->ReportWritten) {
        status += " ";
        status += LB::IMPORT_REPORT_NOT_WRITTEN;
      }
      m_Import.Ready = check->Ready;
      m_Import.CheckReport = std::move(check->Report);
      m_Import.Report = m_Import.CheckReport;

      // Load and Save of the editor open on the files that were edited, so a
      // shader that does not build can be put right there and saved back.
      for (const RtsrShaderImportJob::EditedFile& file : check->EditedFiles) {
        m_ShaderFiles[ShaderFileKey{file.Hash, file.EntrypointName, ViewOf(file.Form)}] = file.Path;
      }
    }
    SetStatus(status);
    LOG_INFO << status << " " << PathText(check->Folder);
  }

  auto apply = m_ImportJob.TakeApplyResult();
  if (!apply.has_value()) {
    return;
  }

  const bool applied = apply->Replaced + apply->AlreadyApplied != 0;
  const size_t notReplaced = apply->Refused + apply->Gone + apply->LeftOut + apply->NotReached;
  std::string summary;
  if (!applied) {
    summary = LB::IMPORT_NOT_APPLIED;
  } else if (apply->Cancelled) {
    summary = LB::IMPORT_APPLY_CANCELLED;
  } else if (!apply->Error.empty()) {
    summary = LB::IMPORT_APPLY_STOPPED;
  } else {
    summary = LB::IMPORT_APPLIED;
  }
  // Nothing to count when the run was not one to apply to.
  const bool counted = apply->Replaced + apply->AlreadyApplied + notReplaced + apply->Unmatched +
                           apply->NotReplaceable !=
                       0;
  if (counted) {
    summary += " " + OutcomeSummary(apply->Replaced, apply->AlreadyApplied, apply->Refused,
                                    apply->Gone, apply->LeftOut, apply->NotReached);
  }

  // The status bar has the pipelines, and the reason when nothing was applied.
  // Why an Apply stopped part way is in the report and in the log.
  std::string status = summary;
  if (!applied && !apply->Error.empty()) {
    status += " " + apply->Error;
  }
  if (!apply->ReportWritten) {
    status += " ";
    status += LB::IMPORT_REPORT_NOT_WRITTEN;
  }
  SetStatus(status);

  if (counted) {
    summary += CountText(LB::IMPORT_COUNT_UNMATCHED, apply->Unmatched);
    summary += CountText(LB::BATCH_COUNT_NOT_REPLACEABLE, apply->NotReplaceable);
  }
  if (!apply->Error.empty()) {
    summary += " " + apply->Error;
  }
  // When every pipeline was meant, the time says which frames ran a mix of
  // the shaders of before and after. An application that keeps every
  // replacement it has put aside holds that many by now, as far as the module
  // knows; the Vulkan plugin lets go of them.
  if (apply->ApplyScope == RtsrShaderImportJob::Scope::Run) {
    char ended[64];
    std::snprintf(ended, sizeof(ended), LB::IMPORT_ENDED,
                  TimeText(apply->Ended, "%H:%M:%S", false).c_str());
    summary += " ";
    summary += ended;
    if (!IsVulkan(m_UsedApi)) {
      summary += CountText(LB::BATCH_SUPERSEDED, m_Module.Replacements().SupersededReplacements());
    }
  }
  if (!apply->ReportWritten) {
    summary += " ";
    summary += LB::IMPORT_REPORT_NOT_WRITTEN;
  }
  LOG_INFO << summary;

  // An Apply of a run that has been replaced since is not about the pipelines
  // on screen, and neither is its report.
  if (m_ImportApplyRun != m_Run) {
    return;
  }
  m_Import.Report = std::move(apply->Report);

  // The editor shows what runs: the text of every stage that was replaced
  // becomes the draft of its view when that view is next shown.
  const auto notice = std::make_shared<const std::string>(std::string(LB::IMPORT_DRAFT_NOTICE) +
                                                          " " + PathText(m_Import.Folder));
  for (RtsrShaderImportJob::AppliedStage& stage : apply->Applied) {
    AdoptAppliedText(ShaderDraftKey{stage.Pipeline, stage.Stage, ViewOf(stage.Form)},
                     stage.BytecodeHash, std::move(stage.Text), notice);
  }
}

void RtsrShaderPanel::AdoptAppliedText(const ShaderDraftKey& key,
                                       rtsr::RTSR_HASH bytecodeHash,
                                       std::shared_ptr<const std::string> text,
                                       const std::shared_ptr<const std::string>& notice) {
  // A pipeline that has gone since has no row, and no draft either.
  if (m_RowByPipelineId.find(key.Pipeline) == m_RowByPipelineId.end()) {
    return;
  }
  // What replaced the stage reports when all its pipelines are done. A stage
  // that was applied to by hand, restored, or created anew since its turn no
  // longer runs this text, and what the editor holds of it is newer.
  if (m_Module.Replacements().ActiveReplacementHash(key.Pipeline, key.Stage) != bytecodeHash) {
    return;
  }
  // The stage runs this text, so what has finished on it came before its turn.
  // It is taken now, in either view: taken when the view is next shown, it
  // would say that it is what the stage runs.
  ProcessFinishedResults(key.Pipeline, key.Stage);
  // What the stage's other view applied, by hand or from elsewhere, is no
  // longer what runs.
  UnapplyImportedTexts(key.Pipeline, key.Stage, key.View);
  for (const SourceView other : {SourceView::Disassembly, SourceView::Reconstructed}) {
    const auto draft = m_Drafts.find(ShaderDraftKey{key.Pipeline, key.Stage, other});
    if (other != key.View && draft != m_Drafts.end()) {
      draft->second.AppliedText.clear();
      draft->second.Diagnostic.clear();
    }
  }
  m_ImportedTexts[key] = ImportedText{std::move(text), notice, true};
  // The original source was picked on the stage before this text came, so
  // the pick does not hold against it.
  if (m_OriginalPicked.has_value() && m_OriginalPicked->Pipeline == key.Pipeline &&
      m_OriginalPicked->Stage == key.Stage) {
    m_OriginalPicked.reset();
  }
}

void RtsrShaderPanel::OpenReport(const char* title, const std::string& text, std::string note) {
  m_Report.SetText(text);
  m_ReportTitle = title;
  m_ReportNote = std::move(note);
  m_OpenReport = true;
}

void RtsrShaderPanel::RenderReport() {
  // One window for every report. What follows ### names it, so it stays the
  // same window whatever its title says.
  const std::string title = m_ReportTitle + "###RtsrReport";
  if (m_OpenReport) {
    m_OpenReport = false;
    ImGui::OpenPopup(title.c_str());
  }
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(viewport->Size.x * 0.6f, viewport->Size.y * 0.7f),
                           ImGuiCond_Appearing);
  // Closed with the button of its title bar.
  bool open = true;
  if (!ImGui::BeginPopupModal(title.c_str(), &open, ImGuiWindowFlags_NoCollapse)) {
    return;
  }
  if (!m_ReportNote.empty()) {
    ImGui::TextUnformatted(m_ReportNote.c_str());
  }
  m_Report.Render(ImVec2(0.0f, 0.0f));
  ImGui::EndPopup();
}

void RtsrShaderPanel::RenderBatch() {
  // Its Cancel has the label of the export's and the import's, which can be
  // on screen with it.
  ImGui::PushID("RtsrBatch");
  if (m_BatchJob.IsRunning()) {
    using Step = RtsrShaderBatchJob::Step;
    const Step step = m_BatchJob.CurrentStep();
    if (step == Step::Prepare) {
      // A build has no parts to count, and is not stopped: Cancel leaves it
      // to end by itself and forgets it.
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(LB::BATCH_BUILDING);
      ImGui::SameLine();
      if (ImGui::Button(LB::CANCEL)) {
        DiscardBatch();
      }
    } else {
      const auto counts = m_BatchJob.Progress();
      char overlay[64];
      std::snprintf(overlay, sizeof(overlay),
                    step == Step::Apply ? LB::IMPORT_APPLY_PROGRESS : LB::BATCH_RESTORE_PROGRESS,
                    counts.Done, counts.Total);
      const float cancelWidth = ImGuiHelper::WidthOf(ImGuiHelper::Widgets::Button, LB::CANCEL) +
                                ImGui::GetStyle().ItemSpacing.x;
      ImGui::ProgressBar(counts.Total == 0
                             ? 0.0f
                             : static_cast<float>(counts.Done) / static_cast<float>(counts.Total),
                         ImVec2(ImGui::GetContentRegionAvail().x - cancelWidth, 0.0f), overlay);
      ImGui::SameLine();
      if (ImGui::Button(LB::CANCEL)) {
        m_BatchJob.Cancel();
      }
    }
    ImGui::PopID();
    return;
  }

  TakeBatchResults();
  if (!m_Batch.Summary.empty()) {
    if (!m_Batch.Report.empty()) {
      if (ImGui::Button(LB::IMPORT_DETAILS)) {
        OpenReport(LB::BATCH_REPORT_TITLE, m_Batch.Report, {});
      }
      ImGuiHelper::AddTooltip(LB::BATCH_DETAILS_HINT);
      ImGui::SameLine();
    }
    ImGui::TextWrapped("%s", m_Batch.Summary.c_str());
  }
  ImGui::PopID();
}

void RtsrShaderPanel::StartBatch(const ShaderDraftKey& key,
                                 const ShaderDraft& draft,
                                 const rtsr::ShaderSummary& shader,
                                 std::string entrypointName,
                                 bool assembly) {
  m_Batch = {};
  m_Batch.Stage = shader.Stage;
  m_Batch.Subject = ShaderSubject(shader);
  m_Batch.Draft = key;
  m_Batch.Base = draft.Base;
  // The text as it is now. The editor can take more input while it is built
  // and applied.
  m_Batch.Text = std::make_shared<const std::string>(draft.Text);
  m_Batch.Run = m_Run;

  RtsrShaderBatchJob::Request request;
  request.ShaderHash = shader.BytecodeHash;
  request.BindingEntrypoint = shader.EntrypointName;
  request.Stage = shader.Stage;
  request.D3DShaderVersion = shader.D3DShaderVersion;
  request.EntrypointName = std::move(entrypointName);
  request.Text = m_Batch.Text;
  request.Assembly = assembly;
  request.PlayerPath = BaseContext::GetBaseInstance().GetGITSPlayerPath();
  m_BatchJob.Prepare(std::move(request));
}

void RtsrShaderPanel::StartShaderRestore(const rtsr::ShaderSummary& shader) {
  m_Batch = {};
  m_Batch.Stage = shader.Stage;
  m_Batch.Subject = ShaderSubject(shader);
  m_Batch.Run = m_Run;
  m_BatchJob.Restore(shader.BytecodeHash, shader.EntrypointName, shader.Stage);
}

void RtsrShaderPanel::TakeBatchResults() {
  auto prepared = m_BatchJob.TakePrepareResult();
  auto applied = m_BatchJob.TakeApplyResult();
  auto restored = m_BatchJob.TakeRestoreResult();
  // What a step of a run that has been replaced since reports is not about
  // the pipelines on screen.
  if (m_Batch.Run != m_Run) {
    return;
  }

  // When a step ended, because the frames that were timed meanwhile ran a mix
  // of the shaders of before and after. And what an application that keeps
  // every replacement it has put aside holds by now, as far as the module
  // knows; the Vulkan plugin lets go of them.
  const auto ended = [this](std::time_t at, std::chrono::milliseconds took, size_t superseded) {
    char text[200];
    std::snprintf(text, sizeof(text), LB::BATCH_ENDED, TimeText(at, "%H:%M:%S", false).c_str(),
                  static_cast<double>(took.count()) / 1000.0);
    std::string line = std::string(" ") + text;
    if (!IsVulkan(m_UsedApi)) {
      line += CountText(LB::BATCH_SUPERSEDED, superseded);
    }
    return line;
  };

  if (prepared.has_value() && prepared->Error.empty()) {
    // Built: the counts are shown before anything is replaced.
    m_Confirmation = BatchConfirmation{false, m_Batch.Subject, prepared->Preview,
                                       std::move(prepared->Diagnostic)};
    m_OpenConfirmation = true;
  } else if (prepared.has_value()) {
    const auto draft = m_Batch.Draft.has_value() ? m_Drafts.find(*m_Batch.Draft) : m_Drafts.end();
    m_Batch.Summary = std::string(LB::BATCH_NOT_APPLIED) + " " + m_Batch.Subject + ". ";
    if (prepared->BuildFailed && draft != m_Drafts.end() && draft->second.Base == m_Batch.Base) {
      // The draft says why, as after an apply to its own pipeline.
      draft->second.Diagnostic = std::string(LB::APPLY_FAILED) + "\n" + prepared->Error;
      m_Batch.Summary += LB::BATCH_NOT_BUILT;
    } else {
      m_Batch.Summary += prepared->Error;
    }
    LOG_INFO << m_Batch.Summary;
  }

  if (applied.has_value()) {
    std::string& summary = m_Batch.Summary;
    const size_t notReplaced =
        applied->Refused + applied->Gone + applied->LeftOut + applied->NotReached;
    if (applied->Replaced + applied->AlreadyApplied == 0) {
      summary = LB::BATCH_NOT_APPLIED;
    } else if (applied->Cancelled) {
      summary = LB::BATCH_APPLY_CANCELLED;
    } else if (!applied->Error.empty()) {
      summary = LB::BATCH_APPLY_STOPPED;
    } else {
      summary = LB::BATCH_APPLIED;
    }
    summary += " " + m_Batch.Subject + ".";
    // Nothing to count when the run was not one to apply to.
    if (applied->Replaced + applied->AlreadyApplied + notReplaced + applied->NotReplaceable != 0) {
      summary += " " + OutcomeSummary(applied->Replaced, applied->AlreadyApplied, applied->Refused,
                                      applied->Gone, applied->LeftOut, applied->NotReached);
      summary += CountText(LB::BATCH_COUNT_NOT_REPLACEABLE, applied->NotReplaceable);
    }
    if (!applied->Error.empty()) {
      summary += " " + applied->Error;
    }
    // A part of the pipelines runs the edit and a part does not.
    if (applied->Replaced + applied->AlreadyApplied != 0 && notReplaced != 0) {
      summary += " ";
      summary += LB::BATCH_OFFER_RESTORE;
    }
    summary += ended(applied->Ended, applied->Took, applied->Superseded);
    m_Batch.Report = std::move(applied->Report);
    LOG_INFO << summary;

    // The editor shows what runs. The draft the edit was taken from is the
    // applied text, as after an apply to its own pipeline, and keeps what was
    // typed since. In every other pipeline that was replaced, the text
    // becomes the draft of that view when the view is next shown.
    if (m_Batch.Draft.has_value() && m_Batch.Text != nullptr) {
      const ShaderDraftKey source = *m_Batch.Draft;
      const auto draft = m_Drafts.find(source);
      // The stage of that draft may run the edit because it was replaced now,
      // or because it ran it already.
      const bool taken = draft != m_Drafts.end() && draft->second.Base == m_Batch.Base &&
                         m_Module.Replacements().ActiveReplacementHash(
                             source.Pipeline, source.Stage) == applied->BytecodeHash;
      if (taken) {
        // What has finished on that stage came before this, also an apply
        // from its other view, and says so first.
        ProcessFinishedResults(source.Pipeline, source.Stage);
        DraftApplied(source, draft->second, *m_Batch.Text, applied->Diagnostic);
      }
      const auto notice = std::make_shared<const std::string>(
          std::string(LB::BATCH_DRAFT_NOTICE) + " " + std::to_string(source.Pipeline) + ".");
      for (const rtsr::RTSR_ID pipeline : applied->Applied) {
        if (!taken || pipeline != source.Pipeline) {
          AdoptAppliedText(ShaderDraftKey{pipeline, source.Stage, source.View},
                           applied->BytecodeHash, m_Batch.Text, notice);
        }
      }
    }
  }

  if (restored.has_value()) {
    std::string& summary = m_Batch.Summary;
    const size_t done = restored->Reset + restored->Rebuilt + restored->AlreadyRestored;
    const size_t notRestored = restored->Refused + restored->Gone + restored->NotReached;
    if (done == 0) {
      summary = LB::BATCH_NOT_RESTORED;
    } else if (restored->Cancelled) {
      summary = LB::BATCH_RESTORE_CANCELLED;
    } else if (!restored->Error.empty()) {
      summary = LB::BATCH_RESTORE_STOPPED;
    } else {
      summary = LB::BATCH_RESTORED;
    }
    summary += " " + m_Batch.Subject + ".";
    if (done + notRestored != 0) {
      char counts[160];
      std::snprintf(counts, sizeof(counts), LB::BATCH_RESTORE_SUMMARY, restored->Reset,
                    restored->Rebuilt);
      summary += " ";
      summary += counts;
      summary += CountsText(LB::BATCH_NOT_RESTORED_COUNTS,
                            {{LB::IMPORT_COUNT_REFUSED, restored->Refused},
                             {LB::IMPORT_COUNT_GONE, restored->Gone},
                             {LB::IMPORT_COUNT_NOT_REACHED, restored->NotReached}});
    }
    if (!restored->Error.empty()) {
      summary += " " + restored->Error;
    }
    summary += ended(restored->Ended, restored->Took, restored->Superseded);
    m_Batch.Report = std::move(restored->Report);
    LOG_INFO << summary;

    // A restored stage is not shown as applied any more: its drafts lose the
    // applied text, what they said of it, and the result of an apply that the
    // restore has undone. Their texts stay, as edits that can be applied
    // again.
    for (const rtsr::RTSR_ID pipeline : restored->Restored) {
      // The restore reports when all its pipelines are done. A stage that was
      // applied to since runs a replacement again, and what the editor holds
      // of it is newer.
      if (m_Module.Replacements().HasActiveReplacement(pipeline, m_Batch.Stage)) {
        continue;
      }
      // The key orders by pipeline first, so the drafts of one follow each
      // other.
      for (auto draft = m_Drafts.lower_bound(ShaderDraftKey{pipeline});
           draft != m_Drafts.end() && draft->first.Pipeline == pipeline; ++draft) {
        if (draft->first.Stage != m_Batch.Stage) {
          continue;
        }
        ShaderDraft& stageDraft = draft->second;
        if (stageDraft.Operation.has_value()) {
          const auto result = m_Module.Replacements().Result(*stageDraft.Operation);
          // An apply that is still on its way says what the stage runs when
          // it is done.
          if (result.has_value() &&
              result->State == RtsrReplacementService::OperationState::Pending) {
            continue;
          }
          stageDraft.Operation.reset();
        }
        stageDraft.AppliedText.clear();
        stageDraft.Diagnostic.clear();
      }
      UnapplyImportedTexts(pipeline, m_Batch.Stage, std::nullopt);
    }
  }
}

void RtsrShaderPanel::RenderBatchConfirmation() {
  if (m_OpenConfirmation) {
    m_OpenConfirmation = false;
    ImGui::OpenPopup(LB::BATCH_CONFIRM_TITLE);
  }
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                          ImVec2(0.5f, 0.5f));
  if (!ImGui::BeginPopupModal(LB::BATCH_CONFIRM_TITLE, nullptr,
                              ImGuiWindowFlags_AlwaysAutoResize)) {
    return;
  }
  // What it asked about has gone: the run, or the checked folder.
  if (!m_Confirmation.has_value()) {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  const bool import = m_Confirmation->Import;
  const BatchPreview& preview = m_Confirmation->Preview;
  const bool live = m_State == SessionState::Open;

  // The window is as wide as its content, so the long lines need a limit.
  ImGui::PushTextWrapPos(ImGui::GetFontSize() * 40.0f);
  ImGui::TextUnformatted(m_Confirmation->Subject.c_str());
  ImGui::Separator();
  ImGui::Text(LB::BATCH_CONFIRM_REPLACE, preview.ToReplace);
  if (preview.Overwritten != 0) {
    ImGui::Indent();
    ImGui::Text(LB::BATCH_CONFIRM_OVERWRITE, preview.Overwritten);
    ImGui::Unindent();
  }
  if (preview.AlreadyApplied != 0) {
    ImGui::Text(LB::BATCH_CONFIRM_ALREADY, preview.AlreadyApplied);
  }
  if (preview.NotReplaceable != 0) {
    ImGui::Text(LB::BATCH_CONFIRM_NOT_REPLACEABLE, preview.NotReplaceable);
  }
  if (preview.OtherStages != 0) {
    ImGui::Text(LB::BATCH_CONFIRM_OTHER_STAGES, preview.OtherStages);
  }

  // Of the Vulkan limit the module can only give its own count. It names it
  // as that, and never says that everything fits.
  const std::string estimate = EstimateText(preview);
  if (!estimate.empty()) {
    ImGui::PushStyleColor(ImGuiCol_Text, preview.CannotFit
                                             ? ImGuiHelper::Colors::FAILURE
                                             : ImGui::GetStyleColorVec4(ImGuiCol_Text));
    ImGui::TextUnformatted(estimate.c_str());
    ImGui::PopStyleColor();
  }
  const std::string warning = MayNotFitText(preview);
  if (!warning.empty()) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGuiHelper::Colors::CRITICAL);
    ImGui::TextUnformatted(warning.c_str());
    ImGui::PopStyleColor();
  }
  if (!m_Confirmation->Diagnostic.empty()) {
    ImGui::TextUnformatted(LB::BATCH_CONFIRM_TOOLCHAIN);
    ImGui::TextUnformatted(m_Confirmation->Diagnostic.c_str());
  }
  if (preview.ToReplace == 0) {
    ImGui::TextUnformatted(LB::BATCH_CONFIRM_NOTHING);
  }
  if (!live) {
    ImGui::TextUnformatted(LB::IMPORT_APPLY_NO_RUN);
  }
  ImGui::PopTextWrapPos();

  bool close = false;
  ImGui::BeginDisabled(!live || preview.ToReplace == 0 || preview.CannotFit);
  if (ImGui::Button(LB::BATCH_CONFIRM_APPLY)) {
    if (import) {
      StartImportApply(RtsrShaderImportJob::Scope::Run);
    } else {
      m_BatchJob.Apply();
    }
    m_Confirmation.reset();
    close = true;
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button(LB::CANCEL)) {
    if (import) {
      m_Confirmation.reset();
    } else {
      // The edit that was built for it is not kept.
      DiscardBatch();
    }
    close = true;
  }
  if (close) {
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void RtsrShaderPanel::UnapplyImportedTexts(rtsr::RTSR_ID pipelineId,
                                           std::optional<rtsr::RTSR_SHADER_STAGE> stage,
                                           std::optional<RtsrShaderSourceCache::View> except) {
  // The key orders by pipeline first, so the texts of one follow each other.
  for (auto text = m_ImportedTexts.lower_bound(ShaderDraftKey{pipelineId});
       text != m_ImportedTexts.end() && text->first.Pipeline == pipelineId; ++text) {
    if ((!stage.has_value() || text->first.Stage == *stage) &&
        (!except.has_value() || text->first.View != *except)) {
      text->second.Applied = false;
    }
  }
}

void RtsrShaderPanel::RenderPipelineDetail() {
  if (!m_SelectedRecord.has_value()) {
    ImGui::TextUnformatted(LB::NO_SELECTION);
    return;
  }
  const auto& record = *m_SelectedRecord;

  ImGui::Text("%s: %s", LB::STATE_HASH, HashText(record.StateHash).c_str());

  ImGui::PushID(std::to_string(record.Id).c_str());
  if (ImGui::BeginTabBar("RtsrShaderStages")) {
    for (size_t i = 0; i < m_SelectedShaders.size(); ++i) {
      const auto& shader = m_SelectedShaders[i];
      // Ray tracing and other unsupported stages are outside this viewer's scope.
      if (shader.Stage < rtsr::RTSR_SHADER_STAGE_VERTEX ||
          shader.Stage > rtsr::RTSR_SHADER_STAGE_COMPUTE) {
        continue;
      }
      ImGui::PushID(static_cast<int>(i));
      if (ImGui::BeginTabItem(StageText(shader.Stage))) {
        RenderShader(record, shader);
        ImGui::EndTabItem();
      }
      ImGui::PopID();
    }
    if (ImGui::BeginTabItem(LB::TAB_PIPELINE_STATE)) {
      ImVec2 available = ImGui::GetContentRegionAvail();
      const auto col1Ratio = std::min(256.0f / available.x, 0.25f);
      if (ImGui::BeginTable("MetaDataTable", 2,
                            ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("TreeViewColumn", ImGuiTableColumnFlags_WidthStretch, col1Ratio);
        ImGui::TableSetupColumn("EditorColumn", ImGuiTableColumnFlags_WidthStretch,
                                1.0f - col1Ratio);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        m_YamlTreeViewer.Render();
        ImGui::TableSetColumnIndex(1);
        m_PipelineViewer.Render(ImVec2(0.0f, 0.0f));
        ImGui::EndTable();
      }

      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  ImGui::PopID();
}

RtsrShaderPanel::ShaderDraft& RtsrShaderPanel::DraftFor(
    const ShaderDraftKey& key, const std::shared_ptr<const rtsr::ShaderSource>& base) {
  const auto [draft, started] = m_Drafts.try_emplace(key);
  if (started) {
    draft->second.Base = base;
    draft->second.Text = base->Text;
  }
  return draft->second;
}

void RtsrShaderPanel::ProcessApplyResult(const ShaderDraftKey& key, ShaderDraft& draft) {
  if (!draft.Operation.has_value()) {
    return;
  }

  const auto result = m_Module.Replacements().Result(*draft.Operation);
  if (!result.has_value()) {
    draft.Operation.reset();
    draft.Diagnostic = LB::OPERATION_CANCELLED;
    return;
  }
  if (result->State == RtsrReplacementService::OperationState::Pending) {
    return;
  }

  if (result->State == RtsrReplacementService::OperationState::Succeeded) {
    DraftApplied(key, draft, draft.SubmittedText, result->Diagnostic);
  } else {
    draft.Diagnostic = LB::APPLY_FAILED;
    if (!result->Diagnostic.empty()) {
      draft.Diagnostic += '\n';
      draft.Diagnostic += result->Diagnostic;
    }
  }
  draft.Operation.reset();
}

void RtsrShaderPanel::DraftApplied(const ShaderDraftKey& key,
                                   ShaderDraft& draft,
                                   std::string text,
                                   const std::string& diagnostic) {
  draft.AppliedText = std::move(text);
  // The stage runs this draft now. The draft of its other view is no longer
  // what is applied: it can be applied again, and what it last reported is
  // out of date.
  for (auto& [otherKey, other] : m_Drafts) {
    if (otherKey.Pipeline == key.Pipeline && otherKey.Stage == key.Stage &&
        otherKey.View != key.View) {
      other.AppliedText.clear();
      other.Diagnostic.clear();
    }
  }
  // The same for text applied there from elsewhere that no draft has taken
  // yet.
  UnapplyImportedTexts(key.Pipeline, key.Stage, key.View);
  draft.Diagnostic = LB::APPLY_SUCCEEDED;
  if (!diagnostic.empty()) {
    draft.Diagnostic += '\n';
    draft.Diagnostic += diagnostic;
  }
}

void RtsrShaderPanel::ProcessResetResult(rtsr::RTSR_ID pipelineId) {
  const auto operation = m_ResetOperations.find(pipelineId);
  if (operation == m_ResetOperations.end()) {
    return;
  }

  const auto result = m_Module.Replacements().Result(operation->second);
  if (!result.has_value()) {
    m_PipelineNotices[pipelineId] = LB::OPERATION_CANCELLED;
    m_ResetOperations.erase(operation);
    return;
  }
  if (result->State == RtsrReplacementService::OperationState::Pending) {
    m_PipelineNotices[pipelineId] = LB::RESET_PENDING;
    return;
  }

  if (result->State == RtsrReplacementService::OperationState::Succeeded) {
    m_PipelineNotices[pipelineId] = LB::RESET_SUCCEEDED;
    // Completed apply results from a tab that was not visible must not later
    // announce an active replacement after this reset has superseded them.
    for (auto& [draftKey, draft] : m_Drafts) {
      if (draftKey.Pipeline == pipelineId) {
        draft.Operation.reset();
        draft.Diagnostic.clear();
      }
    }
    // Text an import applied to the pipeline is an edit like any other now.
    UnapplyImportedTexts(pipelineId, std::nullopt, std::nullopt);
  } else {
    m_PipelineNotices[pipelineId] = std::string(LB::RESET_FAILED) +
                                    (result->Diagnostic.empty() ? "" : "\n" + result->Diagnostic);
  }
  m_ResetOperations.erase(operation);
}

void RtsrShaderPanel::ProcessFinishedResults(rtsr::RTSR_ID pipelineId,
                                             rtsr::RTSR_SHADER_STAGE stage) {
  // In the order RenderShader takes them in. One that is still pending was
  // sent after what replaced the stage, and says what the stage runs when it
  // is done. The key orders by pipeline first, so the drafts of one follow
  // each other.
  for (auto draft = m_Drafts.lower_bound(ShaderDraftKey{pipelineId});
       draft != m_Drafts.end() && draft->first.Pipeline == pipelineId; ++draft) {
    if (draft->first.Stage == stage) {
      ProcessApplyResult(draft->first, draft->second);
    }
  }
  // A reset that has ended came before what replaced the stage, so what it
  // says of the pipeline is no longer so.
  const bool resetSent = m_ResetOperations.contains(pipelineId);
  ProcessResetResult(pipelineId);
  if (resetSent && !m_ResetOperations.contains(pipelineId)) {
    m_PipelineNotices.erase(pipelineId);
  }
}

void RtsrShaderPanel::OpenShaderFileDialog(ShaderFileAction action,
                                           const ShaderDraftKey& key,
                                           const ShaderDraft& draft,
                                           const rtsr::ShaderSummary& shader) {
  // m_FileTarget has to stay that of the dialog on screen.
  if (ImGuiFileDialog::Instance()->IsOpened()) {
    return;
  }
  const bool save = action == ShaderFileAction::Save;
  ShaderFileTarget target{
      action, key, draft.Base, {shader.BytecodeHash, shader.EntrypointName, key.View}};

  // The file last used for this view of the shader if it is still there;
  // otherwise the folder last used or, before any was, the one the run came
  // from.
  std::filesystem::path folder =
      m_ShaderFileFolder.empty() ? m_RunContext.Source.parent_path() : m_ShaderFileFolder;
  std::string fileName =
      save ? HashText(shader.BytecodeHash) + SourceExtension(draft.Base->Kind, shader.BytecodeType)
           : std::string();
  std::error_code error;
  const auto remembered = m_ShaderFiles.find(target.File);
  if (remembered != m_ShaderFiles.end() && std::filesystem::exists(remembered->second, error)) {
    folder = remembered->second.parent_path();
    fileName = remembered->second.filename().string();
  }

  // Paths go to the dialog and come back as narrow strings, not UTF-8, as they
  // do for Studio's own dialogs.
  IGFD::FileDialogConfig config;
  config.path = folder.string();
  config.fileName = std::move(fileName);
  config.flags = save ? ImGuiFileDialogFlags_Modal | ImGuiFileDialogFlags_ConfirmOverwrite
                      : ImGuiFileDialogFlags_Modal;
  ImGuiFileDialog::Instance()->OpenDialog(
      SOURCE_FILE_DIALOG, save ? LB::SAVE_DIALOG_TITLE : LB::LOAD_DIALOG_TITLE,
      SourceFilter(draft.Base->Kind, shader.BytecodeType), config);
  m_FileTarget = std::move(target);
}

void RtsrShaderPanel::RenderShaderFileDialog() {
  auto* dialog = ImGuiFileDialog::Instance();
  const ImVec2 viewport = ImGui::GetMainViewport()->Size;
  if (!dialog->Display(SOURCE_FILE_DIALOG, ImGuiWindowFlags_NoCollapse,
                       ImVec2(viewport.x * 0.5f, viewport.y * 0.5f), viewport)) {
    return;
  }

  if (dialog->IsOk() && m_FileTarget.has_value()) {
    const ShaderFileTarget& target = *m_FileTarget;
    const bool save = target.Action == ShaderFileAction::Save;
    // A name typed without an extension gets the filter's when saving, and is
    // taken as typed when loading.
    const std::filesystem::path path = dialog->GetFilePathName(
        save ? IGFD_ResultMode_AddIfNoFileExt : IGFD_ResultMode_KeepInputFile);
    const auto draft = m_Drafts.find(target.Draft);
    if (draft == m_Drafts.end() || draft->second.Base != target.Base) {
      LOG_WARNING << LB::FILE_SHADER_GONE;
    } else if (save) {
      SaveShaderFile(target, draft->second, path);
    } else {
      LoadShaderFile(target, draft->second, path);
    }
  }
  dialog->Close();
  m_FileTarget.reset();
}

void RtsrShaderPanel::LoadShaderFile(const ShaderFileTarget& target,
                                     ShaderDraft& draft,
                                     const std::filesystem::path& path) {
  ShaderFileText file = ReadShaderText(path);
  if (!file.Error.empty()) {
    draft.Diagnostic = std::string(LB::FILE_NOT_LOADED) + " " + PathText(path) + ": " + file.Error;
    return;
  }

  draft.Text = std::move(file.Text);
  draft.Dirty = draft.Text != draft.Base->Text;
  draft.Diagnostic = std::string(LB::FILE_LOADED) + " " + PathText(path);
  if (m_EditorKey == target.Draft) {
    // Makes RenderShader hand the draft's text to the editor again.
    m_DisplayedSource.reset();
  }
  m_ShaderFiles[target.File] = path;
  m_ShaderFileFolder = path.parent_path();
}

void RtsrShaderPanel::SaveShaderFile(const ShaderFileTarget& target,
                                     ShaderDraft& draft,
                                     const std::filesystem::path& path) {
  if (!WriteFile(path, draft.Text)) {
    draft.Diagnostic = std::string(LB::FILE_NOT_SAVED) + " " + PathText(path);
    return;
  }
  draft.Diagnostic = std::string(LB::FILE_SAVED) + " " + PathText(path);
  m_ShaderFiles[target.File] = path;
  m_ShaderFileFolder = path.parent_path();
}

void RtsrShaderPanel::RenderShader(const rtsr::PipelineRecord& pipeline,
                                   const rtsr::ShaderSummary& shader) {
  ImGui::Text("%s: %s | %s: %s", LB::COLUMN_HASH, HashText(shader.BytecodeHash).c_str(),
              LB::COLUMN_ENTRYPOINT, shader.EntrypointName.c_str());
  ImGui::Text("%s: %s | %s: %s | %s: %zu", LB::COLUMN_BYTECODE,
              BytecodeTypeText(shader.BytecodeType), LB::COLUMN_MODEL,
              ShaderModelText(shader.D3DShaderVersion).c_str(), LB::COLUMN_BYTES,
              shader.BytecodeSize);

  // The source the shader was compiled from is asked for first: whether the
  // shader carries it decides which views there are.
  using SourceState = RtsrShaderSourceCache::State;
  RtsrShaderSourceCache::Entry original{SourceState::Absent, nullptr};
  if (MayCarrySource(shader.BytecodeType)) {
    original =
        m_SourceCache.Request(shader.BytecodeHash, shader.EntrypointName, SourceView::Original);
  }
  const bool originalReady = original.State == SourceState::Ready;
  // A source that is there and could not be read is a view as well, which says
  // why.
  const bool originalListed = originalReady || original.State == SourceState::Failed;
  const rtsr::SourceKind originalKind =
      originalListed ? original.Source->Kind : rtsr::SourceKind::Text;

  const auto views = SourceViewsFor(shader.BytecodeType, originalListed);
  SourceView chosen = views.front();
  const auto chosenView = m_SourceViews.find(shader.BytecodeType);
  if (chosenView != m_SourceViews.end()) {
    chosen = chosenView->second;
  }
  // The original source stands in for the reconstructed one while it is
  // preferred, and the reconstructed one for it on a shader without it. A
  // stage whose reconstruction has a draft, or text of an import that waits
  // to become one, shows the reconstruction instead: that text is what was
  // edited there, and it can be what the stage runs. Only picking the
  // original source on that very stage shows it there.
  const ShaderDraftKey reconstruction{*m_Selected, shader.Stage, SourceView::Reconstructed};
  const ShaderDraftKey originalKey{*m_Selected, shader.Stage, SourceView::Original};
  const bool keepsReconstruction =
      (m_Drafts.contains(reconstruction) || m_ImportedTexts.contains(reconstruction)) &&
      m_OriginalPicked != originalKey;
  SourceView view = chosen;
  if (chosen == SourceView::Reconstructed && m_PreferOriginal && originalReady &&
      !keepsReconstruction) {
    view = SourceView::Original;
  } else if (chosen == SourceView::Original && (!originalListed || keepsReconstruction)) {
    view = SourceView::Reconstructed;
  }
  if (std::find(views.begin(), views.end(), view) == views.end()) {
    view = views.front();
  }

  // A view is marked while its own draft differs from the text it started
  // with, and while text that an import applied waits to become its draft.
  const auto edited = [this, &shader](SourceView item) {
    const ShaderDraftKey view{*m_Selected, shader.Stage, item};
    const auto draft = m_Drafts.find(view);
    return (draft != m_Drafts.end() && draft->second.Dirty) ||
           m_ImportedTexts.find(view) != m_ImportedTexts.end();
  };
  // The ### ids keep each item's ImGui id stable while the edited marker comes
  // and goes.
  const auto viewText = [&shader, originalKind](SourceView item, bool marked) {
    std::string text = SourceViewText(shader.BytecodeType, item, originalKind);
    if (marked) {
      text += LB::SOURCE_VIEW_EDITED;
    }
    return text;
  };
  float viewWidth = 0.0f;
  for (const SourceView item : views) {
    viewWidth = std::max(viewWidth,
                         ImGuiHelper::WidthOf(ImGuiHelper::Widgets::Combo, viewText(item, true)));
  }
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(LB::SOURCE_VIEW);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(viewWidth);
  if (ImGui::BeginCombo("##RtsrSourceView", viewText(view, edited(view)).c_str())) {
    for (const SourceView item : views) {
      const std::string label =
          viewText(item, edited(item)) + "###" + std::to_string(static_cast<int>(item));
      if (ImGui::Selectable(label.c_str(), item == view)) {
        m_SourceViews[shader.BytecodeType] = item;
        // Which of the two sources is picked on a shader that has both is what
        // the next such shader shows.
        if (item == SourceView::Original) {
          m_PreferOriginal = true;
          m_OriginalPicked = originalKey;
        } else {
          m_OriginalPicked.reset();
          if (item == SourceView::Reconstructed && originalReady) {
            m_PreferOriginal = false;
          }
        }
        chosen = item;
        view = item;
      }
    }
    ImGui::EndCombo();
  }
  gits::ImGuiHelper::AddTooltip(LB::SOURCE_VIEW_HINT);

  // The other views of a shader that carries its source say so.
  const auto originalNotice = [&view, originalReady] {
    if (originalReady && view != SourceView::Original) {
      ImGui::TextWrapped("%s", LB::SOURCE_ORIGINAL_AVAILABLE);
    }
  };

  // Until it is known whether the shader carries its source, no reconstruction
  // is started that the original source may be about to stand in for.
  const bool awaitsOriginal = original.State == SourceState::Pending &&
                              view == SourceView::Reconstructed && !keepsReconstruction &&
                              (chosen == SourceView::Original || m_PreferOriginal);

  const ShaderDraftKey key{*m_Selected, shader.Stage, view};
  const auto entry = awaitsOriginal || view == SourceView::Original
                         ? original
                         : m_SourceCache.Request(shader.BytecodeHash, shader.EntrypointName, view);
  if (entry.State == SourceState::Pending) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGuiHelper::Colors::CRITICAL);
    ImGui::TextUnformatted(LB::SOURCE_PENDING);
    ImGui::PopStyleColor();
    originalNotice();
    return;
  }
  if (entry.State == SourceState::Failed) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGuiHelper::Colors::FAILURE);
    ImGui::TextUnformatted(LB::SOURCE_FAILED);
    ImGui::TextWrapped("%s", entry.Source->Diagnostic.c_str());
    ImGui::PopStyleColor();
    originalNotice();
    return;
  }

  const bool reconstructed = view == SourceView::Reconstructed;
  const bool disassembly = view == SourceView::Disassembly;
  const bool hlsl = entry.Source->Kind == rtsr::SourceKind::Hlsl;
  const bool glsl = entry.Source->Kind == rtsr::SourceKind::Glsl;
  const bool dxil = shader.BytecodeType == rtsr::RTSR_BYTECODE_TYPE_DXIL;
  const bool spirv = shader.BytecodeType == rtsr::RTSR_BYTECODE_TYPE_SPIRV;
  const bool vulkan =
      m_UsedApi >= rtsr::RTSR_API_VULKAN_1_0 && m_UsedApi <= rtsr::RTSR_API_VULKAN_1_3;
  // The views that keep a draft: reconstructed source, which is compiled back
  // into bytecode, and the disassembly of DXIL and SPIR-V, which is assembled
  // back.
  const bool draftView = reconstructed || (disassembly && (dxil || spirv));
  const bool compiles = reconstructed && ((hlsl && dxil && shader.D3DShaderVersion != 0) ||
                                          (glsl && spirv && vulkan));
  const bool assembles = disassembly && (dxil || (spirv && vulkan));
  const bool canEdit =
      (compiles || assembles) && m_State == SessionState::Open && pipeline.ReplacementEligible;
  ImGui::SameLine();
  ImGui::TextColored(canEdit ? ImGuiHelper::Colors::SUCCESS : ImGuiHelper::Colors::CRITICAL, "%s",
                     canEdit ? LB::SOURCE_EDITABLE : LB::SOURCE_READ_ONLY);
  if (!pipeline.ReplacementEligible && !pipeline.ReplacementDiagnostic.empty()) {
    ImGui::TextWrapped("Replacement unavailable: %s", pipeline.ReplacementDiagnostic.c_str());
  }
  if (!entry.Source->Diagnostic.empty()) {
    ImGui::TextWrapped("%s", entry.Source->Diagnostic.c_str());
  }
  originalNotice();

  // The draft of the stage's other view may have been applied from there, and
  // its result changes what the one on screen can do.
  for (const SourceView item : views) {
    const auto stageDraft = m_Drafts.find(ShaderDraftKey{*m_Selected, shader.Stage, item});
    if (stageDraft != m_Drafts.end()) {
      ProcessApplyResult(stageDraft->first, stageDraft->second);
    }
  }
  ProcessResetResult(*m_Selected);

  // Text that an import applied to this view of the stage becomes its draft,
  // now that the text the draft starts from is at hand. It is what the stage
  // runs, unless something else was applied to the stage since.
  const auto imported = m_ImportedTexts.find(key);
  if (imported != m_ImportedTexts.end()) {
    ShaderDraft& taken = DraftFor(key, entry.Source);
    taken.Text = *imported->second.Text;
    taken.Dirty = taken.Text != taken.Base->Text;
    taken.AppliedText = imported->second.Applied ? taken.Text : std::string();
    taken.Diagnostic = *imported->second.Notice;
    m_ImportedTexts.erase(imported);
    // Makes the editor take the draft's text below.
    m_DisplayedSource.reset();
  }

  // Null until the view is edited, loaded into, saved or imported into.
  const auto existingDraft = m_Drafts.find(key);
  ShaderDraft* draft = existingDraft != m_Drafts.end() ? &existingDraft->second : nullptr;

  const bool pipelineBusy = m_Module.Replacements().HasPendingOperation(*m_Selected);
  const bool replacementActive = m_Module.Replacements().HasActiveReplacement(*m_Selected);
  const bool stageReplacementActive =
      m_Module.Replacements().HasActiveReplacement(*m_Selected, shader.Stage);
  const bool editorEditable = canEdit && !pipelineBusy;
  if (m_EditorKey != key || m_DisplayedSource != entry.Source) {
    m_EditorKey = key;
    m_DisplayedSource = entry.Source;
    if (glsl) {
      m_SourceViewer.GetEditor().SetLanguageDefinition(TextEditor::LanguageDefinition::GLSL());
    } else if (hlsl) {
      m_SourceViewer.GetEditor().SetLanguageDefinition(TextEditor::LanguageDefinition::HLSL());
    }
    m_SourceViewer.GetEditor().SetColorizerEnable(hlsl || glsl);
    m_SourceViewer.SetText(draft != nullptr ? draft->Text : entry.Source->Text);
    m_SourceViewer.GetEditor().SetCursorPosition(TextEditor::Coordinates(0, 0));
  }
  const bool shouldBeReadOnly = !editorEditable;
  if (m_SourceViewer.GetEditor().IsReadOnly() != shouldBeReadOnly) {
    m_SourceViewer.GetEditor().SetReadOnly(shouldBeReadOnly);
  }

  const bool canApply = editorEditable && draft != nullptr && draft->Dirty &&
                        (!stageReplacementActive || draft->Text != draft->AppliedText);
  ImGui::BeginDisabled(!canApply);
  if (ImGui::Button(disassembly ? LB::ASSEMBLE_AND_APPLY : LB::COMPILE_AND_APPLY)) {
    RtsrReplacementService::ApplyRequest request;
    request.PipelineId = *m_Selected;
    request.Stage = shader.Stage;
    request.OriginalShaderHash = shader.BytecodeHash;
    request.D3DShaderVersion = shader.D3DShaderVersion;
    // Assembled bytecode keeps the entry point the pipeline binds. Compiled
    // source has the one the reconstruction gave it.
    request.EntrypointName = disassembly ? shader.EntrypointName : entry.Source->EntrypointName;
    request.Source = draft->Text;
    request.Assembly = disassembly;
    request.PlayerPath = BaseContext::GetBaseInstance().GetGITSPlayerPath();
    draft->SubmittedText = draft->Text;
    draft->Operation = m_Module.Replacements().Apply(std::move(request));
    draft->Diagnostic.clear();
    m_PipelineNotices.erase(*m_Selected);
  }
  ImGui::EndDisabled();
  gits::ImGuiHelper::AddTooltip(disassembly ? LB::ASSEMBLE_AND_APPLY_HINT
                                            : LB::COMPILE_AND_APPLY_HINT);

  ImGui::SameLine();
  ImGui::BeginDisabled(!editorEditable);
  if (ImGui::Button(LB::LOAD_FROM_FILE)) {
    draft = &DraftFor(key, entry.Source);
    OpenShaderFileDialog(ShaderFileAction::Load, key, *draft, shader);
  }
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered()) {
    if (disassembly) {
      ImGui::SetTooltip("%s", LB::LOAD_ASSEMBLY_HINT);
    } else {
      // AddTooltip would read the entry point's name as part of a format string.
      ImGui::SetTooltip(LB::LOAD_FROM_FILE_HINT, entry.Source->EntrypointName.c_str());
    }
  }

  ImGui::SameLine();
  ImGui::BeginDisabled(!draftView);
  if (ImGui::Button(LB::SAVE_TO_FILE)) {
    draft = &DraftFor(key, entry.Source);
    OpenShaderFileDialog(ShaderFileAction::Save, key, *draft, shader);
  }
  ImGui::EndDisabled();
  gits::ImGuiHelper::AddTooltip(LB::SAVE_TO_FILE_HINT);

  ImGui::SameLine();
  ImGui::BeginDisabled(!editorEditable || draft == nullptr || !draft->Dirty);
  if (ImGui::Button(LB::DISCARD_EDITS)) {
    draft->Text = draft->Base->Text;
    draft->Dirty = false;
    draft->Diagnostic.clear();
    m_SourceViewer.SetText(draft->Text);
    m_SourceViewer.GetEditor().SetCursorPosition(TextEditor::Coordinates(0, 0));
  }
  ImGui::EndDisabled();
  gits::ImGuiHelper::AddTooltip(LB::DISCARD_EDITS_HINT);

  ImGui::SameLine();
  ImGui::BeginDisabled(m_State != SessionState::Open || pipelineBusy || !replacementActive);
  if (ImGui::Button(LB::RESTORE_PIPELINE)) {
    m_ResetOperations[*m_Selected] = m_Module.Replacements().ResetPipeline(*m_Selected);
    m_PipelineNotices[*m_Selected] = LB::RESET_PENDING;
    for (auto& [draftKey, pipelineDraft] : m_Drafts) {
      if (draftKey.Pipeline == *m_Selected) {
        pipelineDraft.Diagnostic.clear();
      }
    }
  }
  ImGui::EndDisabled();
  gits::ImGuiHelper::AddTooltip(LB::RESTORE_PIPELINE_HINT);

  // The shader in every pipeline that binds it at this stage: how many they
  // are, and what can be done in all of them at once.
  const std::set<rtsr::RTSR_ID>* users = PipelinesUsing(shader);
  ImGui::AlignTextToFramePadding();
  if (users != nullptr && users->size() > 1) {
    ImGui::Text(LB::SHADER_USED_BY, users->size());
  } else {
    ImGui::TextUnformatted(LB::SHADER_USED_BY_ONE);
  }
  ImGui::SameLine();
  if (ImGui::Button(LB::LIST_PIPELINES)) {
    std::snprintf(m_Filter, sizeof(m_Filter), "%s", HashText(shader.BytecodeHash).c_str());
    m_VisibleRowsDirty = true;
  }
  gits::ImGuiHelper::AddTooltip(LB::LIST_PIPELINES_HINT);

  // One at a time: an edit that is being built, waits to be confirmed or is
  // being applied, a restore, and an import that replaces.
  const bool replacingMany =
      (m_BatchJob.IsRunning() && m_BatchJob.CurrentStep() != RtsrShaderBatchJob::Step::Prepare) ||
      (m_ImportJob.IsRunning() && m_ImportJob.IsApplying());
  const bool batchBusy = m_BatchJob.IsRunning() || m_Confirmation.has_value() || replacingMany;
  ImGui::SameLine();
  // What an apply to this pipeline needs, but for the stage running the text
  // already: the other pipelines may not.
  ImGui::BeginDisabled(!editorEditable || draft == nullptr || !draft->Dirty || batchBusy);
  if (ImGui::Button(LB::APPLY_TO_ALL)) {
    StartBatch(key, *draft, shader,
               disassembly ? shader.EntrypointName : entry.Source->EntrypointName, disassembly);
    draft->Diagnostic.clear();
  }
  ImGui::EndDisabled();
  gits::ImGuiHelper::AddTooltip(LB::APPLY_TO_ALL_HINT);

  // Whether one of those pipelines runs a replacement at the stage, whatever
  // made it.
  const bool shaderReplaced =
      users != nullptr && std::any_of(users->begin(), users->end(), [&](rtsr::RTSR_ID id) {
        const auto replaced = m_Replaced.find(id);
        return replaced != m_Replaced.end() && replaced->second.contains(shader.Stage);
      });
  ImGui::SameLine();
  ImGui::BeginDisabled(m_State != SessionState::Open || batchBusy || !shaderReplaced);
  if (ImGui::Button(LB::RESTORE_SHADER)) {
    StartShaderRestore(shader);
  }
  ImGui::EndDisabled();
  gits::ImGuiHelper::AddTooltip(LB::RESTORE_SHADER_HINT);

  if (pipelineBusy) {
    const bool resetPending = m_ResetOperations.find(*m_Selected) != m_ResetOperations.end();
    ImGui::TextUnformatted(resetPending ? LB::RESET_PENDING : LB::APPLY_PENDING);
  } else if (replacementActive) {
    ImGui::TextUnformatted(LB::REPLACEMENT_ACTIVE);
  }
  if (replacingMany) {
    ImGui::TextWrapped("%s", LB::BATCH_BUSY_NOTE);
  }
  const auto pipelineNotice = m_PipelineNotices.find(*m_Selected);
  if (pipelineNotice != m_PipelineNotices.end() && !pipelineNotice->second.empty()) {
    ImGui::TextWrapped("%s", pipelineNotice->second.c_str());
  }
  if (draft != nullptr && !draft->Diagnostic.empty()) {
    ImGui::TextWrapped("%s", draft->Diagnostic.c_str());
  }

  m_SourceViewer.Render(ImVec2(0.0f, 0.0f));
  if (editorEditable && m_SourceViewer.GetEditor().IsTextChanged()) {
    std::string text = m_SourceViewer.GetText();
    // The first edit that changes the text is what starts the view's draft.
    if (draft == nullptr && text != entry.Source->Text) {
      draft = &DraftFor(key, entry.Source);
    }
    if (draft != nullptr) {
      draft->Text = std::move(text);
      draft->Dirty = draft->Text != draft->Base->Text;
      draft->Diagnostic.clear();
    }
  }
}

} // namespace gits::gui

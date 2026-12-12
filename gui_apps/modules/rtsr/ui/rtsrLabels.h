// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "baseLabels.h"

namespace gits::gui {

// Text shown by this module's panel. It lives in the module rather than in the
// host application's labels.h, so that adding a module does not mean editing the
// launcher.
struct RtsrLabels {
  static constexpr const char* ENABLE_CHECKBOX = "Enable real-time shader replacement module";
  static constexpr const char* DISABLED_HINT =
      "Enable the module to attach to the next stream playback or launched target. Only DirectX "
      "12 and Vulkan runs are supported.";
  static constexpr const char* PORTS_TAKEN =
      "The RTSR ports are already in use. Close the other RTSR server, RTSREditor or a second "
      "GITS GUI, and enable the module again.";

  static constexpr const char* WAITING_FOR_CLIENT =
      "Listening. Load a DirectX 12 or Vulkan stream, or launch such a target, and RTSR attaches "
      "to it.";
  static constexpr const char* SESSION_ENDED =
      "The run has ended. Its harvested data is kept until the next run starts.";
  static constexpr const char* SESSION_ATTACHED_ELSEWHERE =
      "RTSR is still attached to a process started in the other mode. A run launched in this "
      "mode cannot be instrumented until that process exits.";
  static constexpr const char* SESSION_APPLICATION = "Application";
  static constexpr const char* SESSION_PATH = "Path";
  static constexpr const char* SESSION_API = "API";
  static constexpr const char* SESSION_CONTENTS = "Harvested";

  static constexpr const char* FILTER_HINT = "Filter by name, id or shader hash";
  static constexpr const char* FILTER_TOOLTIP =
      "Lists the pipelines whose name or id contains the text, and the pipelines that bind a\n"
      "shader whose bytecode hash begins with it, from eight digits on.";
  static constexpr const char* UNNAMED_PIPELINE = "(unnamed)";
  // Marks a pipeline of the list that runs a replacement.
  static constexpr const char* PIPELINE_REPLACED = ICON_MDI_PENCIL;
  static constexpr const char* PIPELINE_REPLACED_HINT = "This pipeline runs a replacement.";
  static constexpr const char* NO_SELECTION = "Select a pipeline to see its shaders.";

  static constexpr const char* COLUMN_ID = "Id";
  static constexpr const char* COLUMN_NAME = "Name";
  static constexpr const char* COLUMN_TYPE = "Type";
  static constexpr const char* COLUMN_STAGES = "Stages";

  static constexpr const char* COLUMN_STAGE = "Stage";
  static constexpr const char* COLUMN_HASH = "Bytecode hash";
  static constexpr const char* COLUMN_ENTRYPOINT = "Entrypoint";
  static constexpr const char* COLUMN_BYTECODE = "Bytecode";
  static constexpr const char* COLUMN_MODEL = "Model";
  static constexpr const char* COLUMN_BYTES = "Bytes";

  static constexpr const char* STATE_HASH = "State hash";
  static constexpr const char* UNKNOWN = "Unknown";
  static constexpr const char* NOT_AVAILABLE = "-";

  static constexpr const char* PIPELINES_FILTER_GFX = "Gfx";
  static constexpr const char* PIPELINES_FILTER_GFX_HINT = "Filter Graphics Pipelines";
  static constexpr const char* PIPELINES_FILTER_CMP = "Cmp";
  static constexpr const char* PIPELINES_FILTER_CMP_HINT = "Filter Compute Pipelines";

  // Tabs.
  static constexpr const char* TAB_PIPELINES = ICON_MDI_PIPE " Pipelines";
  static constexpr const char* TAB_PERFORMANCE = ICON_MDI_SPEEDOMETER " Performance";
  static constexpr const char* TAB_PIPELINE_STATE = ICON_MDI_PIPE_VALVE " Pipeline state";
  static constexpr const char* SOURCE_PENDING = "Preparing shader source...";
  static constexpr const char* SOURCE_FAILED = "Shader source is unavailable.";
  static constexpr const char* SOURCE_VIEW = "Show";
  static constexpr const char* SOURCE_VIEW_HINT =
      "Disassembly and raw bytes show the bytecode as the application passed it.\n"
      "Reconstructed source is decompiled from it.\n"
      "Original source is what the shader was compiled from. It is listed for a shader that\n"
      "carries it as debug information, and cannot be edited. It is shown in place of the\n"
      "reconstructed source until that is edited.\n"
      "The reconstructed source and the disassembly of DXIL and SPIR-V can be edited. Each\n"
      "keeps its own edits, and the one applied last is what the pipeline runs.";
  static constexpr const char* SOURCE_VIEW_DXIL = "DXIL (disassembly)";
  static constexpr const char* SOURCE_VIEW_SPIRV = "SPIR-V (disassembly)";
  static constexpr const char* SOURCE_VIEW_DXBC = "DXBC (disassembly)";
  static constexpr const char* SOURCE_VIEW_HLSL = "HLSL (reconstructed)";
  static constexpr const char* SOURCE_VIEW_GLSL = "GLSL (reconstructed)";
  static constexpr const char* SOURCE_VIEW_HEX = "Raw bytes (hex)";
  // The original source by its language; the last one is for a language the
  // editor does not highlight.
  static constexpr const char* SOURCE_VIEW_HLSL_ORIGINAL = "HLSL (original)";
  static constexpr const char* SOURCE_VIEW_GLSL_ORIGINAL = "GLSL (original)";
  static constexpr const char* SOURCE_VIEW_ORIGINAL = "Source (original)";
  // Shown in the other views of a shader that carries its source.
  static constexpr const char* SOURCE_ORIGINAL_AVAILABLE =
      "This shader carries the source it was compiled from: see its original view.";
  // What the original view says of its text. The first is followed by the name
  // of the file, the second takes the number of files, the third is followed
  // by what the shader records of its compilation, and the last takes the
  // number of records that are left out.
  static constexpr const char* SOURCE_ORIGINAL_FILE = "File:";
  static constexpr const char* SOURCE_ORIGINAL_FILES =
      "Files: %zu, each after a comment line that names it.";
  static constexpr const char* SOURCE_ORIGINAL_OPTIONS = "Compiled with:";
  static constexpr const char* SOURCE_ORIGINAL_OPTIONS_MORE = "... and %zu more";
  static constexpr const char* SOURCE_VIEW_EDITED = " (edited)";
  static constexpr const char* SOURCE_EDITABLE = "Editable";
  static constexpr const char* SOURCE_READ_ONLY = "Read-only";
  static constexpr const char* COMPILE_AND_APPLY = "Compile and apply";
  static constexpr const char* COMPILE_AND_APPLY_HINT =
      "Compile this draft and replace the selected stage in the current pipeline";
  static constexpr const char* ASSEMBLE_AND_APPLY = "Assemble and apply";
  static constexpr const char* ASSEMBLE_AND_APPLY_HINT =
      "Assemble this draft and replace the selected stage in the current pipeline";
  static constexpr const char* LOAD_FROM_FILE = "Load from file...";
  // Takes the entry point the loaded text has to define.
  static constexpr const char* LOAD_FROM_FILE_HINT =
      "Replace the text in the editor with a source file. Its entry point must be %s.";
  // The same button over a disassembly.
  static constexpr const char* LOAD_ASSEMBLY_HINT =
      "Replace the text in the editor with an assembly file. It must keep the entry point and\n"
      "the interface of this shader.";
  static constexpr const char* SAVE_TO_FILE = "Save to file...";
  static constexpr const char* SAVE_TO_FILE_HINT = "Write the text in the editor to a file";
  static constexpr const char* LOAD_DIALOG_TITLE = "Load shader text";
  static constexpr const char* SAVE_DIALOG_TITLE = "Save shader text";
  // File dialog filters: a named group of extensions, then every file.
  static constexpr const char* SOURCE_FILTER_HLSL = "HLSL (*.hlsl){.hlsl},.*";
  static constexpr const char* SOURCE_FILTER_GLSL = "GLSL (*.glsl){.glsl},.*";
  static constexpr const char* SOURCE_FILTER_DXIL = "DXIL assembly (*.dxil.asm){.dxil.asm},.*";
  static constexpr const char* SOURCE_FILTER_SPIRV = "SPIR-V assembly (*.spv.asm){.spv.asm},.*";
  // Each is followed by the path of the file, and FILE_NOT_LOADED by the reason too.
  static constexpr const char* FILE_LOADED = "Loaded";
  static constexpr const char* FILE_NOT_LOADED = "Could not load";
  static constexpr const char* FILE_SAVED = "Saved";
  static constexpr const char* FILE_NOT_SAVED = "Could not save";
  static constexpr const char* FILE_SHADER_GONE =
      "The shader the file dialog was opened for is gone; nothing was loaded or saved.";
  static constexpr const char* DISCARD_EDITS = "Discard edits";
  static constexpr const char* DISCARD_EDITS_HINT =
      "Restore the original text of this view in the editor; this does not change the running "
      "pipeline";
  static constexpr const char* RESTORE_PIPELINE = "Restore original pipeline";
  static constexpr const char* RESTORE_PIPELINE_HINT =
      "Remove every replacement currently installed for this pipeline";
  static constexpr const char* APPLY_PENDING = "Building and applying the replacement...";
  static constexpr const char* APPLY_SUCCEEDED = "Replacement applied.";
  static constexpr const char* APPLY_FAILED = "Replacement failed.";
  static constexpr const char* RESET_PENDING = "Restoring the original pipeline...";
  static constexpr const char* RESET_SUCCEEDED = "Original pipeline restored.";
  static constexpr const char* RESET_FAILED = "The original pipeline could not be restored.";
  static constexpr const char* OPERATION_CANCELLED = "The operation was cancelled.";
  static constexpr const char* REPLACEMENT_ACTIVE = "A replacement is active for this pipeline.";

  // A shader in every pipeline that uses it, under the buttons of a stage.
  // How many pipelines bind the shader at the stage; the second takes their
  // number.
  static constexpr const char* SHADER_USED_BY_ONE = "Used by this pipeline only.";
  static constexpr const char* SHADER_USED_BY = "Used by %zu pipelines.";
  static constexpr const char* LIST_PIPELINES = "List them";
  static constexpr const char* LIST_PIPELINES_HINT =
      "Filter the pipeline list by the bytecode hash of this shader";
  static constexpr const char* APPLY_TO_ALL = "Apply to all pipelines...";
  static constexpr const char* APPLY_TO_ALL_HINT =
      "Build this draft once and replace the shader in every pipeline of the run that binds it\n"
      "at this stage. The counts are shown before anything is replaced. Pipelines created\n"
      "afterwards are not replaced: apply again to reach them.";
  static constexpr const char* RESTORE_SHADER = "Restore this shader in all pipelines";
  static constexpr const char* RESTORE_SHADER_HINT =
      "Give this shader back to every pipeline that runs a replacement of it at this stage,\n"
      "whatever made the replacement. The other stages of those pipelines keep theirs.";
  static constexpr const char* BATCH_BUSY_NOTE =
      "Many pipelines are being replaced or restored. A replacement made here waits for its "
      "turn.";
  static constexpr const char* BATCH_BUILDING = "Building the shader for all its pipelines...";
  static constexpr const char* BATCH_RESTORE_PROGRESS = "Restoring %zu of %zu pipelines";

  // The confirmation before a shader is replaced in every pipeline that uses
  // it. The counts each take a number, and all but the first are shown when
  // it is not zero.
  static constexpr const char* BATCH_CONFIRM_TITLE = "Apply to all pipelines";
  static constexpr const char* BATCH_CONFIRM_REPLACE = "Pipelines to replace: %zu";
  static constexpr const char* BATCH_CONFIRM_OVERWRITE =
      "Of them, running another replacement there, which is overwritten: %zu";
  static constexpr const char* BATCH_CONFIRM_ALREADY = "Pipelines that run this already: %zu";
  static constexpr const char* BATCH_CONFIRM_NOT_REPLACEABLE =
      "Pipelines that take no replacement: %zu";
  static constexpr const char* BATCH_CONFIRM_OTHER_STAGES =
      "Bindings at another stage, left alone: %zu";
  static constexpr const char* BATCH_CONFIRM_NOTHING = "No pipeline is left to replace.";
  static constexpr const char* BATCH_CONFIRM_TOOLCHAIN = "The toolchain also said:";
  static constexpr const char* BATCH_CONFIRM_APPLY = ICON_MDI_CHECK " Apply";
  // What the confirmation of an import is about. The folder follows it, and
  // then the number of its shaders that are ready to apply.
  static constexpr const char* BATCH_CONFIRM_IMPORT = "The edited shaders of";

  // What came of an edit that was to be applied to all its pipelines. The
  // shader follows each.
  static constexpr const char* BATCH_APPLIED = "Applied to all pipelines:";
  static constexpr const char* BATCH_APPLY_STOPPED = "Apply to all pipelines stopped:";
  static constexpr const char* BATCH_APPLY_CANCELLED = "Apply to all pipelines cancelled:";
  static constexpr const char* BATCH_NOT_APPLIED = "Nothing was applied:";
  // Follows the shader when the edit did not build.
  static constexpr const char* BATCH_NOT_BUILT =
      "The edit could not be built. The editor of the stage says why.";
  // Follows the counts when a part of the pipelines runs the edit and a part
  // does not.
  static constexpr const char* BATCH_OFFER_RESTORE =
      "Restore this shader in all pipelines gives the shader back where it was replaced.";
  // What came of a shader that was to be restored in all its pipelines. The
  // shader follows each.
  static constexpr const char* BATCH_RESTORED = "Shader restored in all pipelines:";
  static constexpr const char* BATCH_RESTORE_STOPPED = "Restore in all pipelines stopped:";
  static constexpr const char* BATCH_RESTORE_CANCELLED = "Restore in all pipelines cancelled:";
  static constexpr const char* BATCH_NOT_RESTORED = "Nothing was restored:";
  // Takes the numbers of pipelines that were reset and that were built again.
  static constexpr const char* BATCH_RESTORE_SUMMARY =
      "%zu pipelines reset, %zu built again with the replacements of their other stages.";
  // Introduces the counts of the pipelines that still run the replacement.
  static constexpr const char* BATCH_NOT_RESTORED_COUNTS = "Not restored:";
  static constexpr const char* BATCH_COUNT_NOT_REPLACEABLE = "%zu take no replacement.";
  // Takes the time of day a step ended, and the seconds it took.
  static constexpr const char* BATCH_ENDED = "Ended at %s, after %.1f s.";
  // Takes the number of replacements, for an application that keeps them.
  static constexpr const char* BATCH_SUPERSEDED =
      "The application keeps the replacements it has put aside until the run ends: at least "
      "%zu so far.";
  static constexpr const char* BATCH_DETAILS_HINT =
      "Show the report: what was and was not done in each pipeline, and why";
  static constexpr const char* BATCH_REPORT_TITLE = "Shader replacement report";
  // The notice of a draft that holds text applied from another pipeline. The
  // id of that pipeline follows it.
  static constexpr const char* BATCH_DRAFT_NOTICE = "Applied to all pipelines from pipeline";

  // Plots.
  static constexpr const char* MOUSE_NAVIGATION = "Mouse navigation";
  static constexpr const char* MOUSE_NAVIGATION_HINT =
      "Pan and zoom freely. Turns off automatic scaling and selection by click.";

  // Performance tab, toolbar.
  static constexpr const char* COLLECT_START = ICON_MDI_RECORD_CIRCLE " Start Live Data Collection";
  static constexpr const char* COLLECT_END = ICON_MDI_PAUSE " Pause Live Data Collection";
  static constexpr const char* COLLECT_DISABLED =
      ICON_MDI_CIRCLE_OFF_OUTLINE " Live data collection unavailable";
  static constexpr const char* COLLECT_HINT =
      "Ask the connected client to time every pipeline it binds";
  static constexpr const char* COLLECT_REFUSED =
      "The client did not accept the request. Pipeline timing is not implemented in the plugin "
      "yet.";
  static constexpr const char* COLLECT_BUSY =
      "The client is busy replacing a shader, and is not asked meanwhile. Try again when the "
      "replacement is done.";
  static constexpr const char* RESET_VIEW = ICON_MDI_REFRESH " Reset view";
  static constexpr const char* RESET_VIEW_HINT =
      "Drop the selection and return both plots to automatic scaling";
  static constexpr const char* PERF_EMPTY =
      "No timings yet. Enable live data collection, then run a stream.";
  static constexpr const char* PERF_NO_FRAME = "Select a frame in the plot above.";

  // Performance tab, frame plot.
  static constexpr const char* FRAME_PLOT = "Frame present-to-present times";
  static constexpr const char* FRAME_AXIS_X = "Frame";
  static constexpr const char* FRAME_AXIS_Y = "Present to present [ms]";
  static constexpr const char* AUTOSCALE_X = "Autoscale X";
  static constexpr const char* AUTOSCALE_X_HINT = "Fit the X axis to the frames received";
  static constexpr const char* FRAME_WINDOW = "# Frames";
  static constexpr const char* FRAME_WINDOW_HINT = "How many of the most recent frames to show";
  static constexpr const char* AUTOSCALE_Y = "Autoscale Y";
  static constexpr const char* AUTOSCALE_Y_HINT = "Fit the Y axis to the longest frame";
  static constexpr const char* AXIS_Y_MAX = "Max [ms]";
  static constexpr const char* AXIS_Y_MAX_HINT =
      "Fixed upper limit, so frames stay comparable as data scrolls";
  static constexpr const char* FRAME_SELECTION = "Frame selection";
  static constexpr const char* FRAME_SELECTION_HINT =
      "Pick a frame, or a run of frames, to break down below";
  static constexpr const char* SELECTION_LENGTH = "Length";
  static constexpr const char* SELECTION_LENGTH_HINT = "How many frames the selection covers";
  static constexpr const char* STICKY_SELECTION = "Sticky selection";
  static constexpr const char* STICKY_SELECTION_HINT =
      "Follow the selected frame as data scrolls, instead of holding the position";
  static constexpr const char* PREVIOUS = "<";
  static constexpr const char* NEXT = ">";
  static constexpr const char* PREVIOUS_FRAME_HINT = "Select the previous frame";
  static constexpr const char* NEXT_FRAME_HINT = "Select the next frame";

  // Performance tab, pipelines plot.
  static constexpr const char* PIPELINE_AXIS_X = "Pipeline";
  static constexpr const char* ACCUMULATE = "Accumulate";
  static constexpr const char* ACCUMULATE_HINT =
      "Sum the bars left to right, to see how few pipelines account for the frame";
  static constexpr const char* SELECTED_PIPELINE = "Selected pipeline";
  static constexpr const char* PREVIOUS_PIPELINE_HINT = "Select the pipeline to the left";
  static constexpr const char* NEXT_PIPELINE_HINT = "Select the pipeline to the right";
  static constexpr const char* PIPELINE_PROPERTY = "Property";
  static constexpr const char* PIPELINE_PROPERTY_HINT = "Which metric the bars show and sort by";
  static constexpr const char* SORT = "Sort";
  static constexpr const char* FIELD_TOTAL_DURATION = "Total duration";
  static constexpr const char* FIELD_MIN_DURATION = "Min duration";
  static constexpr const char* FIELD_MAX_DURATION = "Max duration";
  static constexpr const char* FIELD_OCCURRENCES = "Occurrences";
  static constexpr const char* SORT_DESCENDING = "Descending";
  static constexpr const char* SORT_ASCENDING = "Ascending";

  // Performance tab, details.
  static constexpr const char* DETAILS_SELECTION = "Selection";
  static constexpr const char* DETAILS_PIPELINE = "Selected pipeline";
  static constexpr const char* DETAILS_EXTREMES = "Across selection";
  static constexpr const char* DETAILS_VALUE = "Value";
  static constexpr const char* ROW_FRAMES = "Frames";
  static constexpr const char* ROW_DURATION_CPU = "Duration CPU";
  static constexpr const char* ROW_DURATION_GPU = "Duration GPU";
  static constexpr const char* ROW_PIPELINES = "Pipelines";
  static constexpr const char* ROW_ID = "Id";
  static constexpr const char* ROW_OCCURRENCES = "Occurrences";
  static constexpr const char* ROW_DURATION = "Duration";
  static constexpr const char* ROW_SHARE = "Share of GPU time";
  static constexpr const char* ROW_MIN_DURATION = "Min duration";
  static constexpr const char* ROW_MAX_DURATION = "Max duration";
  static constexpr const char* GO_TO_PIPELINE = ICON_MDI_FORWARD " Go to pipeline";
  static constexpr const char* GO_TO_PIPELINE_HINT = "Show this pipeline on the Shaders tab";

  // Shader export.
  static constexpr const char* EXPORT_SHADERS = ICON_MDI_EXPORT " Export shaders...";
  static constexpr const char* EXPORT_SHADERS_HINT =
      "Write the harvested shaders of this run to a folder on disk";
  static constexpr const char* EXPORT_TITLE = "Export shaders";
  static constexpr const char* EXPORT_STAGES = "Stages";
  static constexpr const char* EXPORT_PIPELINES = "Pipelines";
  static constexpr const char* EXPORT_PIPELINES_ALL = "All pipelines in this session";
  static constexpr const char* EXPORT_PIPELINES_FILTERED = "Pipelines currently listed";
  static constexpr const char* EXPORT_FOLDER = "Folder";
  static constexpr const char* EXPORT_FOLDER_HINT = "Pick the folder to export into";
  static constexpr const char* EXPORT_SOURCES = "Also reconstruct source (HLSL, GLSL)";
  static constexpr const char* EXPORT_SOURCES_HINT =
      "The bytecode of every shader is always written, and so is the source a shader was\n"
      "compiled from, for a shader that carries it. Tick to also decompile each shader to\n"
      "HLSL or GLSL. Decompiling is the slow part of an export, and DXBC cannot be decompiled.";
  static constexpr const char* EXPORT_DISASSEMBLY = "Also write disassembly";
  static constexpr const char* EXPORT_DISASSEMBLY_HINT =
      "Tick to also write the disassembly of each shader's bytecode. It is the shader itself as\n"
      "text, and for DXIL and SPIR-V it can be edited like the reconstructed source.";
  static constexpr const char* EXPORT_CONTEXT = "Context";
  static constexpr const char* EXPORT_PIPELINE_DATA = "Pipeline data";
  static constexpr const char* EXPORT_PIPELINE_DATA_HINT =
      "Write the serialized pipeline states, one file per pipeline that has state";
  static constexpr const char* EXPORT_PERFORMANCE = "Performance and usage data";
  static constexpr const char* EXPORT_PERFORMANCE_HINT =
      "Write the timings of the frames kept on the Performance tab, per pipeline and per shader";
  static constexpr const char* EXPORT_PERFORMANCE_NONE =
      "No frames were collected. Start live data collection on the Performance tab first.";
  static constexpr const char* EXPORT_METADATA = "Metadata";
  static constexpr const char* EXPORT_METADATA_HINT =
      "Write where the run came from and the hardware and system the stream was recorded on";
  static constexpr const char* BROWSE = "Browse";
  static constexpr const char* EXPORT = ICON_MDI_CHECK " Export";
  static constexpr const char* CANCEL = ICON_MDI_CLOSE " Cancel";
  // What the status bar says until the export ends.
  static constexpr const char* EXPORT_STARTED = "Exporting shaders...";
  static constexpr const char* EXPORT_PROGRESS = "Exporting %zu of %zu files";
  static constexpr const char* EXPORT_SUMMARY = "%zu pipelines: %zu shaders exported, %zu failed.";
  static constexpr const char* EXPORT_SUMMARY_ORIGINALS =
      "%zu original sources written, %zu failed.";
  static constexpr const char* EXPORT_SUMMARY_DISASSEMBLY = "%zu disassembled, %zu failed.";
  static constexpr const char* EXPORT_SUMMARY_SOURCES = "%zu sources reconstructed, %zu failed.";
  static constexpr const char* EXPORT_SUCCEEDED = "Export finished.";
  static constexpr const char* EXPORT_CANCELLED =
      "Export cancelled; the manifest is marked incomplete.";
  static constexpr const char* EXPORT_FAILED = "Export failed.";
  static constexpr const char* EXPORT_NOTHING = "No shaders match the chosen stages and pipelines.";

  // Shader import.
  static constexpr const char* IMPORT_SHADERS = ICON_MDI_IMPORT " Import shaders...";
  static constexpr const char* IMPORT_SHADERS_HINT =
      "Check an exported folder for edited shaders, to apply them to a live run";
  static constexpr const char* IMPORT_FOLDER_HINT = "Pick the exported folder to import";
  // The folder that was picked follows it.
  static constexpr const char* IMPORT_NO_MANIFEST =
      "Not a folder that an export created, because it has no manifest.json:";
  // What the status bar says until a check or an Apply ends. Each is followed
  // by the name of the folder, then by "...".
  static constexpr const char* IMPORT_CHECK_STARTED = "Checking the folder";
  static constexpr const char* IMPORT_APPLY_STARTED = "Applying the edited shaders of";
  static constexpr const char* IMPORT_CHECK_PROGRESS = "Checking %zu of %zu shaders";
  static constexpr const char* IMPORT_APPLY_PROGRESS = "Replacing %zu of %zu pipelines";
  static constexpr const char* IMPORT_CHECKED = "Folder checked.";
  static constexpr const char* IMPORT_CHECK_SUMMARY =
      "%zu shaders: %zu unchanged, %zu ready to apply, %zu with a problem.";
  static constexpr const char* IMPORT_REFUSED = "The folder cannot be imported.";
  static constexpr const char* IMPORT_CHECK_CANCELLED = "Check cancelled.";
  static constexpr const char* IMPORT_REPORT_NOT_WRITTEN =
      "The report could not be written into the folder.";
  static constexpr const char* IMPORT_APPLY = ICON_MDI_CHECK " Apply";
  static constexpr const char* IMPORT_APPLY_HINT =
      "Replace the edited shaders in the pipelines of this run that the export lists for them";
  static constexpr const char* IMPORT_APPLY_RUN_HINT =
      "Replace the edited shaders in every pipeline of this run that uses them. The counts are "
      "shown before anything is replaced.";
  static constexpr const char* IMPORT_APPLY_NO_RUN = "Applying needs a live run.";
  static constexpr const char* IMPORT_APPLY_NOTHING =
      "The folder has no edited shader that is ready to apply.";
  static constexpr const char* IMPORT_APPLY_BUSY =
      "An edit of the editor is being applied to all its pipelines, or a shader restored in "
      "them.";
  static constexpr const char* IMPORT_SCOPE_RUN =
      "Apply to every pipeline that uses an edited shader";
  static constexpr const char* IMPORT_SCOPE_RUN_HINT =
      "Unticked, Apply replaces an edited shader in the pipelines the export lists for it.\n"
      "Ticked, in every pipeline of this run that binds it at such a stage, whether the export\n"
      "lists that pipeline or not.";
  static constexpr const char* IMPORT_CHECK_AGAIN = ICON_MDI_REFRESH " Check again";
  static constexpr const char* IMPORT_CHECK_AGAIN_HINT =
      "Read the folder again, after its files were edited";
  static constexpr const char* IMPORT_DETAILS = "Details";
  static constexpr const char* IMPORT_DETAILS_HINT =
      "Show the report: every shader with a problem and why, and what was and was not applied";
  static constexpr const char* IMPORT_DISCARD = "Discard";
  static constexpr const char* IMPORT_DISCARD_HINT =
      "Forget the checked folder. Shaders that were applied stay applied.";
  static constexpr const char* IMPORT_REPORT_TITLE = "Shader import report";
  // Takes the name of the report file.
  static constexpr const char* IMPORT_REPORT_NOTE = "Also written into the folder as %s.";
  static constexpr const char* IMPORT_APPLIED = "Import applied.";
  static constexpr const char* IMPORT_APPLY_STOPPED = "Import stopped.";
  static constexpr const char* IMPORT_APPLY_CANCELLED = "Import cancelled.";
  static constexpr const char* IMPORT_NOT_APPLIED = "Nothing was applied.";
  // The counts from here to the one of the pipelines not reached also follow
  // an edit of the editor that was applied to all its pipelines.
  static constexpr const char* IMPORT_APPLY_SUMMARY =
      "%zu pipelines replaced, %zu already applied.";
  // Introduces the counts below it, of which only those above zero are shown.
  static constexpr const char* IMPORT_NOT_REPLACED = "Not replaced:";
  static constexpr const char* IMPORT_COUNT_REFUSED = "%zu refused by the application";
  static constexpr const char* IMPORT_COUNT_GONE = "%zu gone or changed";
  static constexpr const char* IMPORT_COUNT_LEFT_OUT = "%zu left out at the Vulkan limit";
  static constexpr const char* IMPORT_COUNT_NOT_REACHED = "%zu not reached";
  static constexpr const char* IMPORT_COUNT_UNMATCHED =
      "%zu bindings of the export are not in this run.";
  // Takes the time of day an Apply to every pipeline ended.
  static constexpr const char* IMPORT_ENDED = "Ended at %s.";
  // The notice of a draft that holds imported text. The folder follows it.
  static constexpr const char* IMPORT_DRAFT_NOTICE = "Imported from";
};

} // namespace gits::gui

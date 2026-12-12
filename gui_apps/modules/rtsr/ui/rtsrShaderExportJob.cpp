// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "rtsr/ui/rtsrShaderExportJob.h"
#include "rtsr/shared/rtsrCommon.h"
#include "rtsr/toolchain/rtsrShaderToolchain.h"
#include "rtsr/ui/rtsrEvents.h"
#include "rtsr/ui/rtsrShaderFile.h"
#include "rtsr/ui/rtsrText.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <map>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

namespace gits::gui {

namespace {

// Ordered, so the manifest reads top-down the way it is described.
using Json = nlohmann::ordered_json;
using ShaderKey = std::pair<rtsr::RTSR_HASH, std::string>;

struct Binding {
  rtsr::RTSR_ID Pipeline{};
  rtsr::RTSR_SHADER_STAGE Stage{rtsr::RTSR_SHADER_STAGE_UNKNOWN};
};

// A shader whose bytecode was written, and its row of the manifest. The
// pointers are into the request and the map of bindings, which outlive it.
struct ExportedShader {
  const ShaderKey* Key;
  const std::vector<Binding>* Bindings;
  const rtsr::SessionStore::ShaderBlob* Blob;
  Json Row;
};

constexpr const char* CONTEXT_FILE = "CONTEXT.md";
constexpr const char* PERFORMANCE_FILE = "performance.json";
constexpr const char* METADATA_FILE = "metadata.json";
constexpr const char* SHADER_FOLDER = "shaders";
constexpr const char* PIPELINE_FOLDER = "pipelines";

constexpr const char* NOT_REQUESTED = "Not requested.";
constexpr const char* NOT_WRITTEN = "The file could not be written.";

// Why an export holds no original source.
constexpr const char* NO_ORIGINAL = "No exported shader carries the source it was compiled from.";
constexpr const char* ORIGINAL_FAILED =
    "The source that shaders of this export carry was not written. Their rows say why in "
    "`originalFailure`.";
constexpr const char* ORIGINAL_NOT_REACHED =
    "The export was cancelled before every shader was looked at for it.";

// How many pipelines and shaders CONTEXT.md lists by time; the rest is in
// performance.json.
constexpr size_t TOP_ROWS = 20;

// An optional part of the export: its key in the manifest's context object,
// its name, and the lines that describe its files.
struct ContextPart {
  const char* Key;
  const char* Name;
  const char* Layout;
};

constexpr ContextPart CONTEXT_PARTS[] = {
    {"originalSources", "Original sources",
     "- `shaders/<HASH>.original.hlsl`, `.original.glsl` or `.original.txt` - the source a\n"
     "  shader was compiled from, for a shader that carries it. One file per bytecode. The\n"
     "  manifest's `original.file` names it.\n"},
    {"sources", "Reconstructed sources",
     "- `shaders/<HASH>.hlsl` - HLSL reconstructed from DXIL.\n"
     "- `shaders/<HASH>.glsl` - GLSL 450 reconstructed from SPIR-V.\n"
     "- `shaders/<HASH>_<entry>.<ext>` - the name of a source when its bytecode is bound with\n"
     "  more than one entry point. Always take the name from the manifest's `file` field.\n"},
    {"disassembly", "Disassembly",
     "- `shaders/<HASH>.dxil.asm`, `.spv.asm` or `.dxbc.asm` - the disassembly of a shader's\n"
     "  bytecode, one file per bytecode. The manifest's `disassembly.file` names it.\n"},
    {"pipelineData", "Pipeline states",
     "- `pipelines/<id>.json` - the serialized state a pipeline was created with, one file per\n"
     "  pipeline that has state. The manifest's `stateFile` names it; `stateNote` explains a\n"
     "  state that could not be written, or was written as received because it is not valid\n"
     "  JSON.\n"},
    {"performance", "Performance data",
     "- `performance.json` - how long the pipelines took in the frames that were measured.\n"},
    {"metadata", "Metadata",
     "- `metadata.json` - where the run came from and, for a stream, the machine it was recorded\n"
     "  on.\n"}};

constexpr const char* CONTEXT_INTRO = R"(# RTSR shader export

Shaders harvested by the GITS Studio RTSR module from one run of an application, with what is
known about that run. An import reads `manifest.json` and the shader files it names; the rest is
context.
)";

constexpr const char* CONTEXT_LAYOUT = R"(
## Layout

- `manifest.json` - machine-readable description of this export: the session, every exported
  file, every shader that failed, and every pipeline with its stage bindings.
- `shaders/<HASH>.dxil`, `.dxbc` or `.spv` - the bytecode of a shader, exactly the bytes the
  application passed to the graphics API; `.bin` when its type is not known. One file per
  bytecode. The manifest's `bytecode.file` names it.
)";

constexpr const char* CONTEXT_IDENTITY = R"(
`<HASH>` is the XXH64 of the original bytecode in uppercase hexadecimal, as shown in GITS Studio.
A shader is one row of the manifest's `shaders`, identified by that hash and the entry point of
the binding (`bindingEntrypoint`). The stage belongs to the binding: see `boundAt` and
`pipelines[].stages`. Stages have their Direct3D names for Vulkan runs too: Hull is tessellation
control, Domain is tessellation evaluation, Pixel is fragment.

`bytecode.contentHash` is the XXH64 of the bytecode file, so it equals `hash` for a file that was
not modified. A bytecode bound with more than one entry point has one row per entry point and a
single bytecode file, which all of those rows name.
)";

constexpr const char* CONTEXT_BYTECODE_ONLY = R"(
## Bytecode only

Neither reconstructed source nor disassembly was written for this export. A shader is edited as
one of those texts, so none of these shaders can be edited and built back; export again with one
of them for that.
)";

constexpr const char* CONTEXT_ORIGINALS = R"(
## What the original sources are

A shader can carry the source it was compiled from, as debug information. A row whose shader
does has `original`, and `original.file` is that source: the text as it was written, with its
names, comments and macros. The rows of one bytecode share the file.

- `original.language` is the language the shader names for it.
- A source of several files is one text, in which each file follows a comment line that names it.
- `original.contentHash` is the XXH64 of the file as written (UTF-8, LF line endings).
- A row whose source is there and was not written has `originalFailure` with the reason
  instead.

The original source is for reading: it says what the code of a shader means. It is not built
back into a shader. Change a shader in its reconstructed source or in its disassembly. An import
reports an edited original source as a problem, and applies nothing for that shader.
)";

constexpr const char* CONTEXT_SOURCES = R"(
## What the reconstructed sources are

The text is reconstructed from bytecode. It is not the original shader source: names, comments,
macros and structure are gone. A row's `contentHash` is the XXH64 of its source file as written
(UTF-8, LF line endings), so an edited file can be told from an untouched one. A row whose
source could not be reconstructed has no `file` and gives the reason in `sourceFailure`.
)";

constexpr const char* CONTEXT_DISASSEMBLY = R"(
## What the disassembly is

The bytecode as text: DXC's disassembly of DXIL and DXBC, SPIRV-Tools' of SPIR-V. It is the
shader itself rather than a reconstruction of it. The rows of one bytecode share its file.
`disassembly.contentHash` is the XXH64 of that file as written (UTF-8, LF line endings). A row
whose bytecode could not be disassembled has no `disassembly` and gives the reason in
`disassemblyFailure`.
)";

// The rules are listed for the text forms the export holds.
constexpr const char* CONTEXT_RULES = R"(
## Editing rules

Only a file with `"importable": true` can be built back into a shader. A pipeline with
`"replacementEligible": false` takes no replacement, even when its shader is importable.
)";

constexpr const char* CONTEXT_SOURCE_RULES = R"(
- HLSL (DXIL): use `sourceEntrypoint` as the entry point of the text. Keep the input, output and
  patch-constant signatures, the entry point name and the shader model. Resource bindings are
  checked only when the pipeline is created.
- GLSL (SPIR-V): keep the execution model and modes, the compute workgroup size, the outputs and
  the output built-ins. Add nothing. Inputs, descriptors, push constants and specialization
  constants may be removed. The entry point is `main`. Use nothing that makes the compiled
  shader declare a SPIR-V capability or extension which the original does not, such as `double`
  in a shader without `OpCapability Float64`: only what the original declares is known to be
  enabled on the device. The capabilities every Vulkan device has are exempt, so the image
  queries (`textureSize` and the like) and `dFdxFine`, `dFdxCoarse` and their like can be used.
  The source of some shaders declares more than the original even unedited. The diagnostic then
  says that the unedited source fails too, and such a shader is edited as disassembly.
)";

constexpr const char* CONTEXT_DISASSEMBLY_RULES = R"(
- DXIL disassembly: keep the entry point, the input, output and patch-constant signatures, the
  kind of shader and its shader model. DXC assembles and validates the text. If it refuses even
  the unedited text of a shader, no edit of that text can be built; the diagnostic says so.
- SPIR-V disassembly: keep the name of the entry point the binding uses (`bindingEntrypoint`),
  its execution model and modes, the compute workgroup size, the outputs and the output
  built-ins. Add nothing to the interface. Inputs, descriptors, push constants and
  specialization constants may be removed. Add no `OpCapability` and no `OpExtension`: only
  what the original declares is known to be enabled on the device. The capabilities every
  Vulkan device has may be added: `Matrix`, `Shader`, `InputAttachment`, `Sampled1D`,
  `Image1D`, `SampledBuffer`, `ImageBuffer`, `ImageQuery`, `DerivativeControl` and
  `StorageImageExtendedFormats`. The text is assembled as the SPIR-V version of the original
  shader, whatever its `; Version` comment says.
- DXBC disassembly is for reference only.
)";

// The name of the report is RtsrShaderImportJob::REPORT_FILE.
constexpr const char* CONTEXT_IMPORTING = R"(
## Importing

*Import shaders...* in GITS Studio reads this folder back and replaces the shaders that were
edited in it, in a live run of the same application.

- Edit the files in place, and of one shader only one: its source or its disassembly. A shader
  with two edited files is not applied.
- Do not rename, add or delete files, and do not edit `manifest.json`. The import reads the
  manifest and the files it names, tells an edited file from an untouched one by its
  `contentHash`, and refuses the folder when the manifest is not one that an export wrote.
- An edited shader replaces the original in the pipelines its row lists in `boundAt`, where the
  run has them with the state and the bindings the manifest gives.
- With *Apply to every pipeline that uses an edited shader* ticked, it replaces the original in
  every pipeline of the run that binds it at a stage `boundAt` lists it for, whether this export
  lists that pipeline or not.
- The import writes `import-report.md` into this folder. It names every shader that could not
  be built, with what the compiler or the assembler said, and every binding that was not
  applied, with the reason.

A single file can also be loaded into the shader editor of GITS Studio, with *Load from
file...*.
)";

constexpr const char* NO_DXBC_SOURCE = "Source cannot be reconstructed from DXBC.";

// Why the source a shader carries is not written when it is larger than the
// text an import reads.
std::string OriginalTooLarge() {
  return "The source is larger than " + std::to_string(MAX_SHADER_TEXT_BYTES / (1024u * 1024u)) +
         " MB, the largest text an import reads.";
}

std::string FileNameText(std::string text) {
  std::replace_if(
      text.begin(), text.end(), [](unsigned char c) { return !std::isalnum(c) && c != '_'; }, '_');
  return text;
}

const char* ScopeText(RtsrShaderExportJob::Scope scope) {
  return scope == RtsrShaderExportJob::Scope::Listed ? "listed" : "all";
}

const char* BytecodeExtension(rtsr::RTSR_BYTECODE_TYPE type) {
  switch (type) {
  case rtsr::RTSR_BYTECODE_TYPE_DXIL:
    return ".dxil";
  case rtsr::RTSR_BYTECODE_TYPE_DXBC:
    return ".dxbc";
  case rtsr::RTSR_BYTECODE_TYPE_SPIRV:
    return ".spv";
  default:
    return ".bin";
  }
}

const char* LanguageOf(rtsr::SourceKind kind) {
  switch (kind) {
  case rtsr::SourceKind::Hlsl:
    return "hlsl";
  case rtsr::SourceKind::Glsl:
    return "glsl";
  default:
    return "disassembly";
  }
}

const char* StudioModeText(GitsAction action) {
  return action == GitsAction::PLAYBACK ? "Stream" : "Live";
}

// Names and paths come from the application and need not be valid UTF-8.
std::string Dump(const Json& json) {
  return json.dump(2, ' ', false, Json::error_handler_t::replace);
}

std::string Text(const Json& value) {
  return value.is_string() ? value.get<std::string>() : value.dump();
}

// Four decimals: the timings are single precision, and written out in full
// they are mostly noise.
double Rounded(float value) {
  return std::round(static_cast<double>(value) * 1.0e4) / 1.0e4;
}

// How the manifest's context object describes an optional part of the export.
Json Written(const char* file) {
  return Json{{"included", true}, {"file", file}};
}

Json Absent(const char* reason) {
  return Json{{"included", false}, {"reason", reason}};
}

// The state indented and in the order the client serialized it. Empty when it
// is not JSON.
std::string PrettyState(const std::string& state) {
  const Json json = Json::parse(state, nullptr, false);
  return json.is_discarded() ? std::string() : Dump(json);
}

// The timings of the pipelines being exported and, derived from them, of the
// shaders that were written. `shaders` is the manifest's array of them.
Json PerformanceJson(const RtsrShaderExportJob::Request& request, const Json& shaders) {
  const WindowAggregate& window = request.Timings->Window;

  // The window can also hold pipelines that are outside the selection or were
  // released since; those are counted, not listed.
  std::vector<std::pair<rtsr::RTSR_ID, const PipelineTimeStats*>> timed;
  for (const rtsr::PipelineRecord& pipeline : request.Snapshot.Pipelines) {
    const auto stats = window.Pipelines.find(pipeline.Id);
    if (stats != window.Pipelines.end()) {
      timed.emplace_back(pipeline.Id, &stats->second);
    }
  }
  std::stable_sort(timed.begin(), timed.end(), [](const auto& a, const auto& b) {
    return a.second->TotalDuration > b.second->TotalDuration;
  });

  Json pipelines = Json::array();
  for (const auto& [id, stats] : timed) {
    const float perOccurrence = stats->Occurrences != 0
                                    ? stats->TotalDuration / static_cast<float>(stats->Occurrences)
                                    : 0.0f;
    pipelines.push_back(Json{{"id", id},
                             {"occurrences", stats->Occurrences},
                             {"totalDuration", Rounded(stats->TotalDuration)},
                             {"minDuration", Rounded(stats->MinDuration)},
                             {"maxDuration", Rounded(stats->MaxDuration)},
                             {"averagePerOccurrence", Rounded(perOccurrence)},
                             {"averagePerFrame", Rounded(stats->AverageDuration)},
                             {"shareOfAttributedGpuTime", Rounded(stats->ShareOfFrame)}});
  }

  struct ShaderTime {
    const Json* Row;
    size_t Pipelines{};
    size_t Occurrences{};
    float TotalDuration{};
  };
  std::vector<ShaderTime> shaderTimes;
  for (const Json& row : shaders) {
    ShaderTime time{&row};
    // One bytecode can be bound at two stages of one pipeline.
    std::set<rtsr::RTSR_ID> counted;
    for (const Json& binding : row.at("boundAt")) {
      const auto id = binding.at("pipeline").get<rtsr::RTSR_ID>();
      const auto stats = window.Pipelines.find(id);
      if (stats == window.Pipelines.end() || !counted.insert(id).second) {
        continue;
      }
      ++time.Pipelines;
      time.Occurrences += stats->second.Occurrences;
      time.TotalDuration += stats->second.TotalDuration;
    }
    if (time.Pipelines != 0) {
      shaderTimes.push_back(time);
    }
  }
  std::stable_sort(
      shaderTimes.begin(), shaderTimes.end(),
      [](const ShaderTime& a, const ShaderTime& b) { return a.TotalDuration > b.TotalDuration; });

  Json derivedShaders = Json::array();
  for (const ShaderTime& time : shaderTimes) {
    const float share =
        window.GpuDuration > 0.0f ? 100.0f * time.TotalDuration / window.GpuDuration : 0.0f;
    // The source when there is one, the bytecode otherwise.
    const Json& row = *time.Row;
    const Json& file = row.contains("file") ? row.at("file") : row.at("bytecode").at("file");
    derivedShaders.push_back(Json{{"file", file},
                                  {"hash", row.at("hash")},
                                  {"bindingEntrypoint", row.at("bindingEntrypoint")},
                                  {"timedPipelines", time.Pipelines},
                                  {"occurrences", time.Occurrences},
                                  {"totalDuration", Rounded(time.TotalDuration)},
                                  {"shareOfAttributedGpuTime", Rounded(share)}});
  }

  Json notes = Json::array();
  notes.push_back("Durations are in milliseconds.");
  notes.push_back("The frames are a rolling window of at most " + std::to_string(FRAME_HISTORY) +
                  ", kept while live data collection was on. Frame numbers have gaps where it "
                  "was paused.");
  notes.push_back("attributedGpuTime is the sum of the time measured for pipelines, not a "
                  "measured frame time. Shares are percentages of it.");
  notes.push_back("averagePerFrame is the mean, over every frame of the window, of the "
                  "pipeline's average duration within a frame; a frame without the pipeline "
                  "counts as zero.");
  notes.push_back("derivedShaders are computed from the pipelines that bind a shader. A "
                  "pipeline's time counts for every shader it binds, so they do not add up to "
                  "the totals.");
  notes.push_back("The timings can include periods in which a replacement shader was active.");

  return Json{{"units", "milliseconds"},
              {"window",
               {{"frames", window.FrameCount},
                {"firstFrame", request.Timings->FirstFrame},
                {"lastFrame", request.Timings->LastFrame}}},
              {"totals",
               {{"presentToPresent", Rounded(window.CpuDuration)},
                {"attributedGpuTime", Rounded(window.GpuDuration)}}},
              {"notes", std::move(notes)},
              {"pipelines", std::move(pipelines)},
              {"timedPipelinesNotInThisExport", window.Pipelines.size() - timed.size()},
              {"derivedShaders", std::move(derivedShaders)}};
}

Json MetadataJson(const RtsrRunContext& run) {
  Json metadata{{"studioMode", StudioModeText(run.Action)}};
  Json notes = Json::array();
  if (run.Action != GitsAction::PLAYBACK) {
    metadata["captureTarget"] = PathText(run.Source);
    notes.push_back("The run was a live application, so there is no stream metadata.");
  } else {
    Json stream{{"path", PathText(run.Source)}};
    if (run.RecorderVersion.empty()) {
      notes.push_back("GITS Studio could not read the header of the stream.");
    } else {
      stream["recorderGitsVersion"] = run.RecorderVersion;
      stream["api"] = run.StreamApi;
      stream["compression"] = run.Compression;
    }
    metadata["stream"] = std::move(stream);
    if (run.Environment.is_null()) {
      notes.push_back("The stream carries no description of the machine it was recorded on.");
    } else {
      metadata["environment"] = run.Environment;
      notes.push_back("The environment describes the machine the stream was recorded on, not "
                      "the machine it was replayed on.");
      notes.push_back("Only one graphics adapter is recorded. On a machine with several, it "
                      "need not be the one the application used.");
    }
  }
  metadata["notes"] = std::move(notes);
  return metadata;
}

// One Markdown bullet per value, with the keys of nested objects joined by
// dots. Array items become bullets of their own.
void AppendBullets(const Json& json, const std::string& prefix, std::string& text) {
  for (auto item = json.begin(); item != json.end(); ++item) {
    const std::string name = prefix.empty() ? item.key() : prefix + "." + item.key();
    if (item->is_object()) {
      AppendBullets(*item, name, text);
    } else if (item->is_array()) {
      for (const Json& element : *item) {
        text += "- " + Text(element) + "\n";
      }
    } else {
      text += "- " + name + ": " + Text(*item) + "\n";
    }
  }
}

// The first rows of one of the arrays of performance.json, as a Markdown table.
std::string TimeTable(const char* title, const Json& rows, const char* key) {
  std::string text =
      std::string("\n| ") + title + " | Total ms | Share % | Occurrences |\n|---|---|---|---|\n";
  for (size_t i = 0; i < rows.size() && i < TOP_ROWS; ++i) {
    const Json& row = rows[i];
    text += "| " + Text(row.at(key)) + " | " + row.at("totalDuration").dump() + " | " +
            row.at("shareOfAttributedGpuTime").dump() + " | " + row.at("occurrences").dump() +
            " |\n";
  }
  return text;
}

// CONTEXT.md, describing what this export holds and what it does not.
// `context` is the manifest's context object; `performance` and `metadata` are
// what was written to their files, when they were.
std::string ContextText(const Json& context,
                        const Json& performance,
                        const Json& metadata,
                        bool cancelled) {
  const auto included = [&context](const ContextPart& part) {
    return context.at(part.Key).at("included").get<bool>();
  };

  std::string text = CONTEXT_INTRO;
  if (cancelled) {
    text += "\n**This export was cancelled.** Only the files the manifest lists were written.\n";
  }
  text += CONTEXT_LAYOUT;
  for (const ContextPart& part : CONTEXT_PARTS) {
    if (included(part)) {
      text += part.Layout;
    }
  }
  text += CONTEXT_IDENTITY;

  // What the text forms are, then the rules for editing them.
  const bool originals = context.at("originalSources").at("included").get<bool>();
  const bool sources = context.at("sources").at("included").get<bool>();
  const bool disassembly = context.at("disassembly").at("included").get<bool>();
  if (originals) {
    text += CONTEXT_ORIGINALS;
  }
  if (sources) {
    text += CONTEXT_SOURCES;
  }
  if (disassembly) {
    text += CONTEXT_DISASSEMBLY;
  }
  if (!sources && !disassembly) {
    text += CONTEXT_BYTECODE_ONLY;
  } else {
    text += CONTEXT_RULES;
    if (sources) {
      text += CONTEXT_SOURCE_RULES;
    }
    if (disassembly) {
      text += CONTEXT_DISASSEMBLY_RULES;
    }
    text += CONTEXT_IMPORTING;
  }

  if (context.at("performance").at("included").get<bool>()) {
    const Json& window = performance.at("window");
    text += "\n## Performance\n\n`performance.json` covers " + window.at("frames").dump() +
            " frames, numbered " + window.at("firstFrame").dump() + " to " +
            window.at("lastFrame").dump() + ".\n\n";
    for (const Json& note : performance.at("notes")) {
      text += "- " + Text(note) + "\n";
    }
    text += "\nThe pipelines and the shaders that took the most time:\n";
    text += TimeTable("Pipeline", performance.at("pipelines"), "id");
    text += TimeTable("Shader file (derived)", performance.at("derivedShaders"), "file");
  }

  if (context.at("metadata").at("included").get<bool>()) {
    text += "\n## Where the run came from\n\n";
    AppendBullets(metadata, {}, text);
  }

  text += "\n## Not in this export\n\n";
  // Without any original source, the parts below say why there is none.
  if (originals) {
    text += "- The original source of the shaders that do not carry it.\n";
  }
  text += "- The graphics adapter and driver of the machine the run was replayed on.\n"
          "- Ray tracing shaders.\n"
          "- The GITS Studio version.\n";
  for (const ContextPart& part : CONTEXT_PARTS) {
    if (!included(part)) {
      text += std::string("- ") + part.Name + ": " + Text(context.at(part.Key).at("reason")) + "\n";
    }
  }
  return text;
}

// Tells the panel, on the UI thread, that the result waits to be taken.
void PublishFinished() {
  RtsrEvent event;
  event.EventType = RtsrEvent::Type::JobFinished;
  EventBus::GetInstance().publish<RtsrEvent>(event);
}

} // namespace

RtsrShaderExportJob::~RtsrShaderExportJob() {
  Cancel();
  if (m_Worker.joinable()) {
    m_Worker.join();
  }
}

void RtsrShaderExportJob::Start(Request request) {
  if (m_Running.exchange(true)) {
    return;
  }
  // The previous worker has finished its work and is at most returning.
  if (m_Worker.joinable()) {
    m_Worker.join();
  }
  m_Cancel = false;
  m_Done = 0;
  m_Total = 0;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Result.reset();
  }
  try {
    m_Worker = std::thread([this, request = std::move(request)] { Run(request); });
  } catch (const std::system_error& error) {
    {
      std::lock_guard<std::mutex> lock(m_Mutex);
      m_Result = Result{.Error = error.what()};
    }
    m_Running = false;
    PublishFinished();
  }
}

void RtsrShaderExportJob::Cancel() {
  m_Cancel = true;
}

bool RtsrShaderExportJob::IsRunning() const {
  return m_Running;
}

RtsrShaderExportJob::Counts RtsrShaderExportJob::Progress() const {
  return {m_Done, m_Total};
}

std::optional<RtsrShaderExportJob::Result> RtsrShaderExportJob::TakeResult() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  return std::exchange(m_Result, std::nullopt);
}

void RtsrShaderExportJob::Run(const Request& request) {
  Result result;
  try {
    Export(request, result);
  } catch (const std::exception& error) {
    result.Error = error.what();
  } catch (...) {
    result.Error = "Unknown shader export failure.";
  }
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Result = std::move(result);
  }
  m_Running = false;
  PublishFinished();
}

void RtsrShaderExportJob::Export(const Request& request, Result& result) {
  const auto& snapshot = request.Snapshot;

  // One shader per bound (hash, entry point) at the chosen stages, with every
  // binding that led to it.
  Json pipelines = Json::array();
  std::map<ShaderKey, std::vector<Binding>> units;
  for (const rtsr::PipelineRecord& pipeline : snapshot.Pipelines) {
    Json stages = Json::array();
    for (const rtsr::PipelineStage& stage : pipeline.Stages) {
      stages.push_back(Json{{"stage", StageText(stage.Stage)},
                            {"hash", HashText(stage.BytecodeHash)},
                            {"entrypoint", stage.EntrypointName}});
      if (request.Stages.contains(stage.Stage)) {
        units[{stage.BytecodeHash, stage.EntrypointName}].push_back({pipeline.Id, stage.Stage});
      }
    }
    pipelines.push_back(Json{{"id", pipeline.Id},
                             {"name", pipeline.Name},
                             {"type", PipelineTypeText(pipeline.Type)},
                             {"stateHash", HashText(pipeline.StateHash)},
                             {"replacementEligible", pipeline.ReplacementEligible},
                             {"replacementDiagnostic", pipeline.ReplacementDiagnostic},
                             {"stages", std::move(stages)}});
    ++result.Pipelines;
  }

  if (units.empty()) {
    return;
  }

  // A fresh subfolder, so an export the user has already edited is never
  // overwritten.
  const std::time_t now = std::time(nullptr);
  const std::string application =
      FileNameText(std::filesystem::path(snapshot.Session.ApplicationName).stem().string());
  const std::string folder =
      (application.empty() ? "export" : application) + "_" + TimeText(now, "%Y%m%d-%H%M%S", false);
  std::filesystem::create_directories(request.Folder);
  result.OutputFolder = request.Folder / folder;
  // Taken by an export started within the same second.
  for (int suffix = 2; !std::filesystem::create_directory(result.OutputFolder); ++suffix) {
    result.OutputFolder = request.Folder / (folder + "_" + std::to_string(suffix));
  }
  std::filesystem::create_directory(result.OutputFolder / SHADER_FOLDER);

  // One bytecode file per hash, whatever the entry points it is bound with.
  std::set<rtsr::RTSR_HASH> hashes;
  for (const auto& unit : units) {
    hashes.insert(unit.first.first);
  }
  const auto stateCount =
      std::count_if(snapshot.Pipelines.begin(), snapshot.Pipelines.end(),
                    [](const rtsr::PipelineRecord& pipeline) { return !pipeline.State.empty(); });
  // Every bytecode is two steps: it is written, and it is looked at for the
  // source it may carry.
  m_Total = hashes.size() * 2 + (request.Disassembly ? hashes.size() : 0) +
            (request.Sources ? units.size() : 0) +
            (request.PipelineData ? static_cast<size_t>(stateCount) : 0);

  // The bytecode comes first and is written for every shader. It is quick, so
  // an export cancelled while sources are reconstructed still holds all of it.
  Json failedShaders = Json::array();
  std::map<rtsr::RTSR_HASH, Json> bytecodes;
  // A hash is one step of the progress, whatever happened to its bytecode.
  std::set<rtsr::RTSR_HASH> countedHashes;
  std::vector<ExportedShader> exported;
  for (const auto& [key, bindings] : units) {
    if (m_Cancel) {
      result.Cancelled = true;
      break;
    }

    Json row{{"hash", HashText(key.first)}, {"bindingEntrypoint", key.second}};
    const auto shader = snapshot.Shaders.find(key);
    if (shader == snapshot.Shaders.end() || shader->second.Bytecode.empty()) {
      row["reason"] = "The shader bytecode is not in this session.";
      failedShaders.push_back(std::move(row));
      ++result.Failed;
      if (countedHashes.insert(key.first).second) {
        ++m_Done;
      }
      continue;
    }
    const rtsr::SessionStore::ShaderBlob& blob = shader->second;
    row["bytecodeType"] = BytecodeTypeText(blob.BytecodeType);

    // How the manifest describes the file. Null when it could not be written.
    const auto [bytecode, inserted] = bytecodes.try_emplace(key.first);
    if (inserted) {
      const std::string name = HashText(key.first) + BytecodeExtension(blob.BytecodeType);
      if (WriteFile(result.OutputFolder / SHADER_FOLDER / name, blob.Bytecode.data(),
                    blob.Bytecode.size())) {
        const rtsr::RTSR_HASH content =
            rtsr::ComputeBytecodeHash(blob.Bytecode.data(), blob.Bytecode.size());
        bytecode->second = Json{{"file", std::string(SHADER_FOLDER) + "/" + name},
                                {"size", blob.Bytecode.size()},
                                {"contentHash", HashText(content)}};
      }
      if (countedHashes.insert(key.first).second) {
        ++m_Done;
      }
    }
    if (bytecode->second.is_null()) {
      row["reason"] = NOT_WRITTEN;
      failedShaders.push_back(std::move(row));
      ++result.Failed;
      continue;
    }

    row["shaderModel"] =
        blob.D3DShaderVersion != 0 ? Json(ShaderModelText(blob.D3DShaderVersion)) : Json(nullptr);
    row["bytecode"] = bytecode->second;
    exported.push_back({&key, &bindings, &blob, std::move(row)});
    ++result.Exported;
  }

  // Nothing is made from a bytecode that was not written, but the totals of
  // the steps below count it.
  const size_t unwritten =
      hashes.size() -
      static_cast<size_t>(std::count_if(bytecodes.begin(), bytecodes.end(),
                                        [](const auto& entry) { return !entry.second.is_null(); }));

  // The source a shader was compiled from, for a shader that carries it. It is
  // written without being asked for, like the bytecode: no other text says as
  // much of a shader, and for a shader without it there is nothing to do. One
  // file per bytecode, which the rows of its entry points share.
  bool originalsLooked = true;
  {
    m_Done += unwritten;
    // How the manifest describes the file, a string that says why the source
    // was not written, or null for a shader without source.
    std::map<rtsr::RTSR_HASH, Json> originals;
    for (ExportedShader& shader : exported) {
      const rtsr::RTSR_HASH hash = shader.Key->first;
      auto original = originals.find(hash);
      if (original == originals.end()) {
        // Only between bytecodes, so the rows that share one say the same of it.
        if (m_Cancel) {
          result.Cancelled = true;
          originalsLooked = false;
          break;
        }
        Json entry;
        const std::optional<rtsr::OriginalSource> source =
            rtsr::ReadOriginalSource(*shader.Blob, request.PlayerPath);
        if (source.has_value()) {
          const std::string text = NormalizeShaderText(source->Source.Text);
          const std::string file = HashText(hash) + OriginalSourceExtension(source->Source.Kind);
          if (text.empty()) {
            entry = source->Source.Diagnostic;
            ++result.OriginalFailures;
          } else if (text.size() > MAX_SHADER_TEXT_BYTES) {
            // An import reads no text above this size, and takes a file it
            // cannot read for a problem of the shader, whose other forms it
            // then leaves alone as well.
            entry = OriginalTooLarge();
            ++result.OriginalFailures;
          } else if (!WriteFile(result.OutputFolder / SHADER_FOLDER / file, text)) {
            entry = NOT_WRITTEN;
            ++result.OriginalFailures;
          } else {
            // Nothing here builds it back into a shader.
            const rtsr::RTSR_HASH content = rtsr::ComputeBytecodeHash(text.data(), text.size());
            entry = Json{{"file", std::string(SHADER_FOLDER) + "/" + file},
                         {"importable", false},
                         {"contentHash", HashText(content)},
                         {"language", source->Language},
                         {"diagnostic", source->Source.Diagnostic}};
            ++result.Originals;
          }
        }
        original = originals.emplace(hash, std::move(entry)).first;
        ++m_Done;
      }
      if (!original->second.is_null()) {
        shader.Row[original->second.is_object() ? "original" : "originalFailure"] =
            original->second;
      }
    }
  }

  // One disassembly per bytecode, which the rows of its entry points share like
  // the bytecode file. It comes before the sources because it is the quicker
  // of the two.
  if (request.Disassembly) {
    m_Done += unwritten;

    // How the manifest describes the file, or a string that says why there is
    // none.
    std::map<rtsr::RTSR_HASH, Json> disassemblies;
    for (ExportedShader& shader : exported) {
      const rtsr::RTSR_HASH hash = shader.Key->first;
      auto disassembly = disassemblies.find(hash);
      if (disassembly == disassemblies.end()) {
        // Only between bytecodes, so the rows that share one say the same of it.
        if (m_Cancel) {
          result.Cancelled = true;
          break;
        }
        const rtsr::SessionStore::ShaderBlob& blob = *shader.Blob;
        const rtsr::ShaderSource source = rtsr::Disassemble(blob, request.PlayerPath);
        const std::string text = NormalizeShaderText(source.Text);
        const std::string file =
            HashText(hash) + SourceExtension(rtsr::SourceKind::Disassembly, blob.BytecodeType);

        Json entry;
        if (text.empty()) {
          entry = source.Diagnostic;
          ++result.DisassemblyFailures;
        } else if (!WriteFile(result.OutputFolder / SHADER_FOLDER / file, text)) {
          entry = NOT_WRITTEN;
          ++result.DisassemblyFailures;
        } else {
          // Nothing here assembles DXBC, so its disassembly is for reading only.
          const bool importable = blob.BytecodeType == rtsr::RTSR_BYTECODE_TYPE_DXIL ||
                                  blob.BytecodeType == rtsr::RTSR_BYTECODE_TYPE_SPIRV;
          const rtsr::RTSR_HASH content = rtsr::ComputeBytecodeHash(text.data(), text.size());
          entry = Json{{"file", std::string(SHADER_FOLDER) + "/" + file},
                       {"importable", importable},
                       {"contentHash", HashText(content)}};
          ++result.Disassemblies;
        }
        disassembly = disassemblies.emplace(hash, std::move(entry)).first;
        ++m_Done;
      }
      shader.Row[disassembly->second.is_object() ? "disassembly" : "disassemblyFailure"] =
          disassembly->second;
    }
  }

  // One source file per bound (hash, entry point): what is reconstructed
  // depends on the entry point.
  if (request.Sources) {
    // Shaders that failed above have no bytecode to reconstruct from, but the
    // total counts them.
    m_Done += result.Failed;
    std::set<std::string> usedFiles;
    for (ExportedShader& shader : exported) {
      if (m_Cancel) {
        result.Cancelled = true;
        break;
      }
      const ShaderKey& key = *shader.Key;
      const rtsr::SessionStore::ShaderBlob& blob = *shader.Blob;
      Json& row = shader.Row;

      // DXBC has no reconstruction. Its text form is the disassembly.
      if (blob.BytecodeType == rtsr::RTSR_BYTECODE_TYPE_DXBC) {
        row["sourceFailure"] = NO_DXBC_SOURCE;
        ++result.SourceFailures;
        ++m_Done;
        continue;
      }

      const rtsr::ShaderSource source = rtsr::Decompile(blob, request.PlayerPath);
      // The form a reader normalizes a file to, so content hashes compare.
      const std::string text = NormalizeShaderText(source.Text);

      // Decided over the whole run, so a file keeps its name whatever the
      // selection.
      std::string stem = HashText(key.first);
      if (snapshot.MultiEntryHashes.contains(key.first)) {
        stem += "_" + FileNameText(key.second);
      }
      const char* extension = SourceExtension(source.Kind, blob.BytecodeType);
      std::string file = stem + extension;
      // Two entry points can sanitize to one name, and NTFS compares file names
      // case-insensitively.
      for (int suffix = 2; !usedFiles.insert(ToLower(file)).second; ++suffix) {
        file = stem + "_" + std::to_string(suffix) + extension;
      }

      if (text.empty()) {
        row["sourceFailure"] = source.Diagnostic;
        ++result.SourceFailures;
      } else if (!WriteFile(result.OutputFolder / SHADER_FOLDER / file, text)) {
        row["sourceFailure"] = NOT_WRITTEN;
        ++result.SourceFailures;
      } else {
        // The shader half of the editor's rule; the pipeline must be eligible too.
        const bool importable =
            source.Kind == rtsr::SourceKind::Glsl ||
            (source.Kind == rtsr::SourceKind::Hlsl && blob.D3DShaderVersion != 0);

        row["file"] = std::string(SHADER_FOLDER) + "/" + file;
        row["sourceEntrypoint"] = source.EntrypointName;
        row["language"] = LanguageOf(source.Kind);
        row["importable"] = importable;
        row["contentHash"] = HashText(rtsr::ComputeBytecodeHash(text.data(), text.size()));
        row["diagnostic"] = source.Diagnostic;
        ++result.Sources;
      }
      ++m_Done;
    }
  }

  // The bindings go last in a row, after whatever was said of its source.
  Json shaders = Json::array();
  for (ExportedShader& shader : exported) {
    Json boundAt = Json::array();
    for (const Binding& binding : *shader.Bindings) {
      boundAt.push_back(Json{{"pipeline", binding.Pipeline}, {"stage", StageText(binding.Stage)}});
    }
    shader.Row["boundAt"] = std::move(boundAt);
    shaders.push_back(std::move(shader.Row));
  }

  // One file per pipeline. The manifest's pipeline rows are in snapshot order.
  size_t stateFiles = 0;
  if (request.PipelineData && !m_Cancel) {
    std::filesystem::create_directory(result.OutputFolder / PIPELINE_FOLDER);
  }
  for (size_t i = 0; request.PipelineData && i < snapshot.Pipelines.size(); ++i) {
    const rtsr::PipelineRecord& pipeline = snapshot.Pipelines[i];
    if (pipeline.State.empty()) {
      continue;
    }
    if (m_Cancel) {
      result.Cancelled = true;
      break;
    }

    const std::string name = std::to_string(pipeline.Id) + ".json";
    const std::string state = PrettyState(pipeline.State);
    Json& row = pipelines[i];
    if (!WriteFile(result.OutputFolder / PIPELINE_FOLDER / name,
                   state.empty() ? pipeline.State : state)) {
      row["stateNote"] = "The state file could not be written.";
    } else {
      row["stateFile"] = std::string(PIPELINE_FOLDER) + "/" + name;
      if (state.empty()) {
        row["stateNote"] = "The state is not valid JSON and was written as received.";
      }
      ++stateFiles;
    }
    ++m_Done;
  }

  // Small, and already owned, so they are written after a cancel too. They
  // describe only what was written.
  Json context{{"file", CONTEXT_FILE}};
  context["originalSources"] =
      result.Originals != 0
          ? Json{{"included", true}, {"folder", SHADER_FOLDER}, {"files", result.Originals}}
          : Absent(result.OriginalFailures != 0 ? ORIGINAL_FAILED
                   : !originalsLooked           ? ORIGINAL_NOT_REACHED
                                                : NO_ORIGINAL);
  context["sources"] =
      request.Sources
          ? Json{{"included", true}, {"folder", SHADER_FOLDER}, {"files", result.Sources}}
          : Absent(NOT_REQUESTED);
  context["disassembly"] =
      request.Disassembly
          ? Json{{"included", true}, {"folder", SHADER_FOLDER}, {"files", result.Disassemblies}}
          : Absent(NOT_REQUESTED);
  context["pipelineData"] =
      request.PipelineData
          ? Json{{"included", true}, {"folder", PIPELINE_FOLDER}, {"files", stateFiles}}
          : Absent(NOT_REQUESTED);

  Json performance;
  context["performance"] =
      Absent(request.Performance ? "No frames were collected." : NOT_REQUESTED);
  if (request.Timings.has_value()) {
    performance = PerformanceJson(request, shaders);
    context["performance"] = WriteFile(result.OutputFolder / PERFORMANCE_FILE, Dump(performance))
                                 ? Written(PERFORMANCE_FILE)
                                 : Absent(NOT_WRITTEN);
  }

  Json metadata;
  context["metadata"] = Absent(NOT_REQUESTED);
  if (request.Metadata) {
    metadata = MetadataJson(request.Run);
    context["metadata"] = WriteFile(result.OutputFolder / METADATA_FILE, Dump(metadata))
                              ? Written(METADATA_FILE)
                              : Absent(NOT_WRITTEN);
  }

  if (!WriteFile(result.OutputFolder / CONTEXT_FILE,
                 ContextText(context, performance, metadata, result.Cancelled))) {
    throw std::runtime_error("CONTEXT.md could not be written.");
  }

  Json stageNames = Json::array();
  for (const rtsr::RTSR_SHADER_STAGE stage : request.Stages) {
    stageNames.push_back(StageText(stage));
  }

  const Json manifest = {
      {"format", SHADER_MANIFEST_FORMAT},
      {"version", SHADER_MANIFEST_VERSION},
      {"complete", !result.Cancelled},
      {"exportedAt", TimeText(now, "%Y-%m-%dT%H:%M:%SZ", true)},
      {"session",
       {{"application", snapshot.Session.ApplicationName},
        {"applicationPath", snapshot.Session.ApplicationPath},
        {"api", ApiText(snapshot.Session.UsedApi)},
        {"studioMode", StudioModeText(request.Run.Action)},
        {"sessionOpen", snapshot.SessionOpen},
        {"pipelineCount", snapshot.PipelineCount},
        {"shaderCount", snapshot.ShaderCount}}},
      {"selection",
       {{"stages", std::move(stageNames)}, {"pipelines", ScopeText(request.PipelineScope)}}},
      {"context", std::move(context)},
      {"shaders", std::move(shaders)},
      {"failedShaders", std::move(failedShaders)},
      // Always empty: the bytecode of every selected shader is exported. The
      // key stays because this version of the format has it.
      {"skippedShaders", Json::array()},
      {"pipelines", std::move(pipelines)}};

  // Last, so a folder without a manifest is recognisably unfinished.
  if (!WriteFile(result.OutputFolder / SHADER_MANIFEST_FILE, Dump(manifest))) {
    throw std::runtime_error("The manifest could not be written.");
  }
}

} // namespace gits::gui

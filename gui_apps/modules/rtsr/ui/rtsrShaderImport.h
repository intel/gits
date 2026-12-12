// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "rtsr/shared/server/rtsrSessionStore.h"

#include <compare>
#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// An exported folder as an import reads it. Everything here is a function of
// the folder's content and, for the matching, of a copy of the run: no thread,
// no widget, nothing kept between calls. RtsrShaderImportJob reads, builds and
// replaces with it.

namespace gits::gui {

// The forms a shader has in an export.
enum class ShaderForm {
  Source,
  Disassembly,
  Bytecode,
  // The source the shader was compiled from. It is there for reading: an
  // import builds nothing from it.
  Original
};

// A file that a row of the manifest names, and what the manifest says of it.
struct ImportedFile {
  // As the manifest spells it, relative to the folder.
  std::string Name;
  std::filesystem::path Path;
  // The hash the export gave the file: of its bytes for bytecode, of its
  // normalized text for the other forms.
  rtsr::RTSR_HASH ContentHash{};
  // Whether the export says the text can be built back into a shader.
  bool Importable{false};
};

// A binding the manifest lists for a shader.
struct ImportedBinding {
  rtsr::RTSR_ID Pipeline{};
  rtsr::RTSR_SHADER_STAGE Stage{rtsr::RTSR_SHADER_STAGE_UNKNOWN};

  auto operator<=>(const ImportedBinding&) const = default;
};

// One row of the manifest's shaders: a bytecode and the entry point it is bound
// with.
struct ImportedShader {
  rtsr::RTSR_HASH Hash{};
  std::string BindingEntrypoint;
  rtsr::RTSR_BYTECODE_TYPE BytecodeType{rtsr::RTSR_BYTECODE_TYPE_UNKNOWN};
  // Zero when the export did not know it.
  size_t D3DShaderVersion{};
  ImportedFile Bytecode;
  // Empty when the export has no such file for the shader. The last is the
  // source the shader was compiled from, which few shaders carry.
  std::optional<ImportedFile> Source;
  std::optional<ImportedFile> Disassembly;
  std::optional<ImportedFile> Original;
  // The entry point inside the source text, and the language the manifest
  // gives the text. Both empty without a source.
  std::string SourceEntrypoint;
  std::string Language;
  // In order, each once.
  std::vector<ImportedBinding> BoundAt;
};

// One row of the manifest's pipelines, as far as matching needs it.
struct ImportedPipeline {
  rtsr::RTSR_PIPELINE_TYPE Type{rtsr::RTSR_PIPELINE_TYPE_UNKNOWN};
  rtsr::RTSR_HASH StateHash{};
  std::vector<rtsr::PipelineStage> Stages;
};

struct ImportManifest {
  std::string Application;
  rtsr::RTSR_API Api{rtsr::RTSR_API_UNKNOWN};
  std::string ExportedAt;
  // False for an export that was cancelled. It lists only what was written.
  bool Complete{true};
  // Ordered by hash, then by entry point, whatever the order in the file.
  std::vector<ImportedShader> Shaders;
  std::map<rtsr::RTSR_ID, ImportedPipeline> Pipelines;
};

struct ImportManifestResult {
  ImportManifest Manifest;
  // Why the folder is refused, naming the place in the manifest. Empty when
  // Manifest holds it.
  std::string Error;
};

// Reads the manifest of an exported folder. The folder is refused as a whole
// unless the manifest is one that an export writes: its format and version,
// every field an import uses, each shader and each pipeline once, bindings
// that its own pipeline table confirms, and files inside the folder that no
// two shaders share, other than the bytecode, the original source and the
// disassembly that the rows of one bytecode have in common.
ImportManifestResult ReadImportManifest(const std::filesystem::path& folder);

// A file of the folder, compared with what the export wrote.
struct ImportedFileState {
  enum class Kind {
    // It hashes to what the manifest says.
    Unchanged,
    Changed,
    // Missing, unreadable or too large. Error says which.
    Unusable
  };

  Kind State{Kind::Unusable};
  // The bytes of a bytecode file, changed or not, and the normalized text of a
  // changed text file. An unchanged text is not kept.
  std::string Content;
  std::string Error;
};

ImportedFileState ReadImportedBytecode(const ImportedFile& file);
// An editor that added a byte order mark or changed the line endings has not
// changed the file: the text is compared in the form the export wrote it in.
ImportedFileState ReadImportedText(const ImportedFile& file);

// What the files of one row say is to be done with it.
struct ShaderEdit {
  enum class Kind {
    // No file of the shader differs from the export.
    Unchanged,
    // One text form was edited, and its text can be built.
    Edited,
    // Nothing of the shader is applied. Reason says why.
    Problem
  };

  Kind State{Kind::Unchanged};
  // The form that was edited. With a problem, the form it is about.
  ShaderForm Form{ShaderForm::Source};
  // The edited text, normalized.
  std::shared_ptr<const std::string> Text;
  // The file that was edited or has the problem, as the manifest names it.
  // Empty when the problem is about several files.
  std::string File;
  std::string Reason;
  // The text files that differ from the export, whatever came of the shader.
  bool SourceChanged{false};
  bool DisassemblyChanged{false};
};

// Decides from the state of a row's files, in this order: a file that cannot
// be used is a problem; no changed file leaves the shader alone; more than one
// is a conflict; a single one is the edit, unless it is the bytecode or the
// original source, a text the export marks as not importable, or not text at
// all. The states of the original source, the disassembly and the source are
// null when the row names no such file.
ShaderEdit ClassifyShader(const ImportedShader& shader,
                          const ImportedFileState& bytecode,
                          const ImportedFileState* original,
                          const ImportedFileState* disassembly,
                          const ImportedFileState* source);

// What a binding of the manifest is in a run.
enum class BindingMatch {
  // The run's pipeline of that id is the manifest's, binds the shader at that
  // stage, and takes replacements.
  Target,
  // The run has no pipeline of that id.
  NotInRun,
  // The id belongs to a pipeline of another type or state, or to one that
  // binds something else at that stage.
  OtherPipeline,
  // The pipeline is the manifest's, and cannot be replaced.
  NotReplaceable
};

// Nothing is matched by hash alone or by name: the id, the type, the state
// hash, the stage, the bytecode hash and the entry point all have to agree.
// The run is a SessionStore::Snapshot, whose pipelines are ordered by id.
BindingMatch MatchBinding(const ImportManifest& manifest,
                          const ImportedShader& shader,
                          const ImportedBinding& binding,
                          const rtsr::SessionStore::SessionSnapshot& run);

} // namespace gits::gui

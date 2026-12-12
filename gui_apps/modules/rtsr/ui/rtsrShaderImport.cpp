// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "rtsr/ui/rtsrShaderImport.h"
#include "rtsr/shared/rtsrCommon.h"
#include "rtsr/ui/rtsrShaderExportJob.h"
#include "rtsr/ui/rtsrShaderFile.h"
#include "rtsr/ui/rtsrText.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <set>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>

namespace gits::gui {

namespace {

using Json = nlohmann::json;

// A manifest lists every pipeline of a run with its bindings, which takes
// about a megabyte for a thousand pipelines.
constexpr std::uintmax_t MAX_MANIFEST_BYTES = 64u * 1024u * 1024u;
// Far above any shader. It keeps a file that took a shader's place by mistake
// from being read whole.
constexpr std::uintmax_t MAX_BYTECODE_BYTES = 64u * 1024u * 1024u;

// Refuses the manifest because of the value at this place in it.
[[noreturn]] void Refuse(const std::string& where, const std::string& what) {
  throw std::runtime_error("`" + where + "` " + what);
}

// A value of the manifest with its place in it, so that a refusal says where.
class Value {
public:
  Value(const Json& json, std::string where) : m_Json(json), m_Where(std::move(where)) {}

  const std::string& Where() const {
    return m_Where;
  }

  bool Has(const char* key) const {
    return Object().contains(key);
  }

  // A member of an object, which has to be there.
  Value operator[](const char* key) const {
    const Json& object = Object();
    const auto member = object.find(key);
    if (member == object.end()) {
      Refuse(Member(key), "is missing.");
    }
    return {*member, Member(key)};
  }

  bool IsNull() const {
    return m_Json.is_null();
  }

  std::string Text() const {
    if (!m_Json.is_string()) {
      Refuse(m_Where, "is not a string.");
    }
    return m_Json.get<std::string>();
  }

  bool Flag() const {
    if (!m_Json.is_boolean()) {
      Refuse(m_Where, "is neither true nor false.");
    }
    return m_Json.get<bool>();
  }

  uint64_t Number() const {
    if (!m_Json.is_number_unsigned()) {
      Refuse(m_Where, "is not a whole number of zero or more.");
    }
    return m_Json.get<uint64_t>();
  }

  // The elements of an array, in its order.
  std::vector<Value> Elements() const {
    if (!m_Json.is_array()) {
      Refuse(m_Where, "is not an array.");
    }
    std::vector<Value> elements;
    elements.reserve(m_Json.size());
    for (size_t i = 0; i < m_Json.size(); ++i) {
      elements.emplace_back(m_Json[i], m_Where + "[" + std::to_string(i) + "]");
    }
    return elements;
  }

  // What read makes of the text, which has to be one that an export writes.
  template <typename Result>
  Result Read(std::optional<Result> (*read)(std::string_view), const char* what) const {
    const std::string text = Text();
    const std::optional<Result> result = read(text);
    if (!result.has_value()) {
      Refuse(m_Where, std::string("is not ") + what + ": \"" + text + "\".");
    }
    return *result;
  }

private:
  const Json& Object() const {
    if (!m_Json.is_object()) {
      Refuse(m_Where, "is not an object.");
    }
    return m_Json;
  }

  std::string Member(const char* key) const {
    return m_Where.empty() ? key : m_Where + "." + key;
  }

  const Json& m_Json;
  std::string m_Where;
};

// Whether a file has a name that an export writes: relative to the folder,
// with a slash after a folder, and otherwise only ASCII letters, digits, '_',
// '-' and '.', no part of it beginning or ending with a dot. Such a name
// cannot lead out of the folder, and a file has no second one apart from the
// case of its letters.
bool IsExportedName(std::string_view name) {
  const auto allowed = [](char c) {
    const bool alphanumeric =
        (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    return alphanumeric || c == '_' || c == '-' || c == '.';
  };
  for (size_t begin = 0;;) {
    const size_t end = std::min(name.find('/', begin), name.size());
    const std::string_view part = name.substr(begin, end - begin);
    if (part.empty() || part.front() == '.' || part.back() == '.' ||
        !std::all_of(part.begin(), part.end(), allowed)) {
      return false;
    }
    if (end == name.size()) {
      return true;
    }
    begin = end + 1;
  }
}

// The file that a value of the manifest names.
ImportedFile FileOf(const Value& name, const std::filesystem::path& folder) {
  ImportedFile file;
  file.Name = name.Text();
  if (!IsExportedName(file.Name)) {
    Refuse(name.Where(), "is not a file name that an export writes: \"" + file.Name + "\".");
  }
  file.Path = folder / std::filesystem::path(file.Name);
  return file;
}

// The files the manifest has named so far. A file belongs to one shader, with
// one exception: the rows of one bytecode, which differ in the entry point,
// name the same bytecode file, the same original source and the same
// disassembly.
class NamedFiles {
public:
  // Takes note that the value at where names the file as this form of the
  // bytecode with this hash, and refuses a second claim that is not that
  // exception.
  void Claim(const ImportedFile& file,
             ShaderForm form,
             rtsr::RTSR_HASH hash,
             const std::string& where) {
    // File names differ in more than case, as they do for the file system.
    const std::string name = ToLower(file.Name);
    const auto [use, added] =
        m_Uses.try_emplace(name, Use{form, hash, file.ContentHash, file.Importable, where});
    if (!added) {
      const Use& first = use->second;
      if (form == ShaderForm::Source || first.Form != form || first.Hash != hash) {
        Refuse(where, "names \"" + file.Name + "\", which `" + first.Where + "` names as well.");
      }
      if (first.ContentHash != file.ContentHash || first.Importable != file.Importable) {
        Refuse(where,
               "says something else of \"" + file.Name + "\" than `" + first.Where + "` does.");
      }
      return;
    }
    if (form == ShaderForm::Source) {
      return;
    }
    const auto shared = m_Shared.try_emplace({hash, form}, name);
    if (!shared.second) {
      Refuse(where, "names another file for the bytecode than `" +
                        m_Uses.at(shared.first->second).Where + "` does.");
    }
  }

private:
  struct Use {
    ShaderForm Form{ShaderForm::Source};
    rtsr::RTSR_HASH Hash{};
    rtsr::RTSR_HASH ContentHash{};
    bool Importable{false};
    std::string Where;
  };

  // By name in lower case.
  std::map<std::string, Use> m_Uses;
  // The files that the rows of each bytecode share, by that name.
  std::map<std::pair<rtsr::RTSR_HASH, ShaderForm>, std::string> m_Shared;
};

std::pair<rtsr::RTSR_ID, ImportedPipeline> ReadPipeline(const Value& row) {
  ImportedPipeline pipeline;
  pipeline.Type = row["type"].Read(PipelineTypeFromText, "a pipeline type");
  pipeline.StateHash = row["stateHash"].Read(HashFromText, "a hash");
  for (const Value& stage : row["stages"].Elements()) {
    pipeline.Stages.push_back({stage["stage"].Read(StageFromText, "a shader stage"),
                               stage["hash"].Read(HashFromText, "a hash"),
                               stage["entrypoint"].Text()});
  }
  return {row["id"].Number(), std::move(pipeline)};
}

ImportedShader ReadShader(const Value& row,
                          const std::filesystem::path& folder,
                          const std::map<rtsr::RTSR_ID, ImportedPipeline>& pipelines,
                          NamedFiles& files) {
  ImportedShader shader;
  shader.Hash = row["hash"].Read(HashFromText, "a hash");
  shader.BindingEntrypoint = row["bindingEntrypoint"].Text();
  shader.BytecodeType = row["bytecodeType"].Read(BytecodeTypeFromText, "a bytecode type");
  // Null where the export did not know it.
  const Value model = row["shaderModel"];
  shader.D3DShaderVersion = model.IsNull() ? 0 : model.Read(ShaderModelFromText, "a shader model");

  const Value bytecode = row["bytecode"];
  const Value bytecodeHash = bytecode["contentHash"];
  shader.Bytecode = FileOf(bytecode["file"], folder);
  shader.Bytecode.ContentHash = bytecodeHash.Read(HashFromText, "a hash");
  // That is what lets the file stand in for the shader the run binds.
  if (shader.Bytecode.ContentHash != shader.Hash) {
    Refuse(bytecodeHash.Where(), "is not the `hash` of the shader, which it is in an export.");
  }
  files.Claim(shader.Bytecode, ShaderForm::Bytecode, shader.Hash, bytecode["file"].Where());

  // The source the shader was compiled from, where the export found it.
  if (row.Has("original")) {
    const Value original = row["original"];
    ImportedFile file = FileOf(original["file"], folder);
    file.ContentHash = original["contentHash"].Read(HashFromText, "a hash");
    file.Importable = original["importable"].Flag();
    files.Claim(file, ShaderForm::Original, shader.Hash, original["file"].Where());
    shader.Original = std::move(file);
  }

  if (row.Has("disassembly")) {
    const Value disassembly = row["disassembly"];
    ImportedFile file = FileOf(disassembly["file"], folder);
    file.ContentHash = disassembly["contentHash"].Read(HashFromText, "a hash");
    file.Importable = disassembly["importable"].Flag();
    files.Claim(file, ShaderForm::Disassembly, shader.Hash, disassembly["file"].Where());
    shader.Disassembly = std::move(file);
  }

  // The source is described by members of the row itself. They are there
  // together or not at all.
  if (row.Has("file")) {
    ImportedFile file = FileOf(row["file"], folder);
    file.ContentHash = row["contentHash"].Read(HashFromText, "a hash");
    file.Importable = row["importable"].Flag();
    files.Claim(file, ShaderForm::Source, shader.Hash, row["file"].Where());
    shader.Source = std::move(file);
    shader.SourceEntrypoint = row["sourceEntrypoint"].Text();
    shader.Language = row["language"].Text();
  }

  for (const Value& bound : row["boundAt"].Elements()) {
    const Value stage = bound["stage"];
    const ImportedBinding binding{bound["pipeline"].Number(),
                                  stage.Read(StageFromText, "a shader stage")};
    if (std::find(RtsrShaderExportJob::STAGES.begin(), RtsrShaderExportJob::STAGES.end(),
                  binding.Stage) == RtsrShaderExportJob::STAGES.end()) {
      Refuse(stage.Where(), "is not a stage that an export lists bindings for: \"" +
                                std::string(StageText(binding.Stage)) + "\".");
    }

    // The pipeline table has to say the same, or the manifest contradicts
    // itself about what the shader replaces.
    const auto pipeline = pipelines.find(binding.Pipeline);
    if (pipeline == pipelines.end()) {
      Refuse(bound.Where(), "names pipeline " + std::to_string(binding.Pipeline) +
                                ", which `pipelines` does not list.");
    }
    const auto& stages = pipeline->second.Stages;
    if (std::none_of(stages.begin(), stages.end(), [&](const rtsr::PipelineStage& listed) {
          return listed.Stage == binding.Stage && listed.BytecodeHash == shader.Hash &&
                 listed.EntrypointName == shader.BindingEntrypoint;
        })) {
      Refuse(bound.Where(), "is not a binding that `pipelines` lists for pipeline " +
                                std::to_string(binding.Pipeline) + ".");
    }
    shader.BoundAt.push_back(binding);
  }
  std::sort(shader.BoundAt.begin(), shader.BoundAt.end());
  shader.BoundAt.erase(std::unique(shader.BoundAt.begin(), shader.BoundAt.end()),
                       shader.BoundAt.end());
  return shader;
}

ImportManifest ReadManifest(const std::filesystem::path& folder) {
  FileBytes file = ReadFileBytes(folder / SHADER_MANIFEST_FILE, MAX_MANIFEST_BYTES);
  if (!file.Error.empty()) {
    throw std::runtime_error(file.Error);
  }

  // A key that an object has twice has no single meaning. The parser would
  // keep the last one; the manifest is refused instead.
  std::vector<std::set<std::string>> keys;
  std::string repeated;
  const Json::parser_callback_t noteKeys = [&keys, &repeated](int, Json::parse_event_t event,
                                                              Json& parsed) {
    if (event == Json::parse_event_t::object_start) {
      keys.emplace_back();
    } else if (event == Json::parse_event_t::object_end) {
      keys.pop_back();
    } else if (event == Json::parse_event_t::key && repeated.empty() &&
               !keys.back().insert(parsed.get<std::string>()).second) {
      repeated = parsed.get<std::string>();
    }
    return true;
  };
  const Json json = Json::parse(file.Bytes, noteKeys, false);
  if (json.is_discarded()) {
    throw std::runtime_error("The file is not valid JSON.");
  }
  if (!repeated.empty()) {
    throw std::runtime_error("An object has the key \"" + repeated + "\" twice.");
  }
  if (!json.is_object()) {
    throw std::runtime_error("The file does not hold a JSON object.");
  }

  const Value root(json, {});
  const Value format = root["format"];
  if (format.Text() != SHADER_MANIFEST_FORMAT) {
    Refuse(format.Where(), std::string("is not \"") + SHADER_MANIFEST_FORMAT +
                               "\", so this is not the manifest of a shader export.");
  }
  const Value version = root["version"];
  if (version.Number() != static_cast<uint64_t>(SHADER_MANIFEST_VERSION)) {
    Refuse(version.Where(), "is " + std::to_string(version.Number()) +
                                ", and this import reads version " +
                                std::to_string(SHADER_MANIFEST_VERSION) + ".");
  }

  ImportManifest manifest;
  manifest.Complete = root["complete"].Flag();
  manifest.ExportedAt = root["exportedAt"].Text();
  const Value session = root["session"];
  manifest.Application = session["application"].Text();
  manifest.Api = session["api"].Read(ApiFromText, "an API");

  // Before the shaders, whose bindings are checked against them.
  for (const Value& row : root["pipelines"].Elements()) {
    auto [id, pipeline] = ReadPipeline(row);
    if (!manifest.Pipelines.emplace(id, std::move(pipeline)).second) {
      Refuse(row.Where(), "is pipeline " + std::to_string(id) + " a second time.");
    }
  }

  NamedFiles files;
  std::map<std::pair<rtsr::RTSR_HASH, std::string>, std::string> rows;
  for (const Value& row : root["shaders"].Elements()) {
    ImportedShader shader = ReadShader(row, folder, manifest.Pipelines, files);
    const auto [first, added] =
        rows.try_emplace({shader.Hash, shader.BindingEntrypoint}, row.Where());
    if (!added) {
      Refuse(row.Where(), "has the hash and the entry point of `" + first->second + "`.");
    }
    manifest.Shaders.push_back(std::move(shader));
  }
  std::sort(manifest.Shaders.begin(), manifest.Shaders.end(),
            [](const ImportedShader& a, const ImportedShader& b) {
              return std::tie(a.Hash, a.BindingEntrypoint) < std::tie(b.Hash, b.BindingEntrypoint);
            });
  return manifest;
}

} // namespace

ImportManifestResult ReadImportManifest(const std::filesystem::path& folder) {
  ImportManifestResult result;
  try {
    result.Manifest = ReadManifest(folder);
  } catch (const std::exception& error) {
    result.Error = std::string(SHADER_MANIFEST_FILE) + ": " + error.what();
  }
  return result;
}

ImportedFileState ReadImportedBytecode(const ImportedFile& file) {
  using Kind = ImportedFileState::Kind;
  FileBytes read = ReadFileBytes(file.Path, MAX_BYTECODE_BYTES);
  if (!read.Error.empty()) {
    return {Kind::Unusable, {}, std::move(read.Error)};
  }
  const bool unchanged =
      rtsr::ComputeBytecodeHash(read.Bytes.data(), read.Bytes.size()) == file.ContentHash;
  return {unchanged ? Kind::Unchanged : Kind::Changed, std::move(read.Bytes), {}};
}

ImportedFileState ReadImportedText(const ImportedFile& file) {
  using Kind = ImportedFileState::Kind;
  FileBytes read = ReadFileBytes(file.Path, MAX_SHADER_TEXT_BYTES);
  if (!read.Error.empty()) {
    return {Kind::Unusable, {}, std::move(read.Error)};
  }
  std::string text = NormalizeShaderText(std::move(read.Bytes));
  if (rtsr::ComputeBytecodeHash(text.data(), text.size()) == file.ContentHash) {
    return {Kind::Unchanged, {}, {}};
  }
  return {Kind::Changed, std::move(text), {}};
}

ShaderEdit ClassifyShader(const ImportedShader& shader,
                          const ImportedFileState& bytecode,
                          const ImportedFileState* original,
                          const ImportedFileState* disassembly,
                          const ImportedFileState* source) {
  using Kind = ImportedFileState::Kind;
  struct FormFile {
    ShaderForm Form;
    const ImportedFile* File;
    const ImportedFileState* State;
  };
  // The order the forms are looked at and named in.
  const FormFile forms[] = {
      {ShaderForm::Bytecode, &shader.Bytecode, &bytecode},
      {ShaderForm::Original, shader.Original.has_value() ? &*shader.Original : nullptr, original},
      {ShaderForm::Disassembly, shader.Disassembly.has_value() ? &*shader.Disassembly : nullptr,
       disassembly},
      {ShaderForm::Source, shader.Source.has_value() ? &*shader.Source : nullptr, source}};

  ShaderEdit edit;
  edit.DisassemblyChanged = disassembly != nullptr && disassembly->State == Kind::Changed;
  edit.SourceChanged = source != nullptr && source->State == Kind::Changed;

  const FormFile* changed = nullptr;
  size_t changedCount = 0;
  std::string changedNames;
  for (const FormFile& form : forms) {
    if (form.File == nullptr || form.State == nullptr) {
      continue;
    }
    if (form.State->State == Kind::Unusable) {
      edit.State = ShaderEdit::Kind::Problem;
      edit.Form = form.Form;
      edit.File = form.File->Name;
      edit.Reason = form.State->Error;
      return edit;
    }
    if (form.State->State == Kind::Changed) {
      changed = &form;
      ++changedCount;
      changedNames += (changedNames.empty() ? "" : ", ") + form.File->Name;
    }
  }
  if (changedCount == 0) {
    return edit;
  }

  edit.State = ShaderEdit::Kind::Problem;
  if (changedCount > 1) {
    edit.Reason = "More than one file of the shader differs from the export: " + changedNames +
                  ". An import takes one edited form of a shader.";
    return edit;
  }
  edit.Form = changed->Form;
  edit.File = changed->File->Name;
  if (changed->Form == ShaderForm::Bytecode) {
    edit.Reason = "The bytecode file differs from the export. A shader is edited as its source "
                  "or its disassembly.";
    return edit;
  }
  // Whatever the manifest says of it: nothing here builds it back.
  if (changed->Form == ShaderForm::Original) {
    edit.Reason = "The original source differs from the export. It is there for reference only: "
                  "a shader is edited as its reconstructed source or its disassembly.";
    return edit;
  }
  if (!changed->File->Importable) {
    edit.Reason = "The export marks the file as not importable. It is there for reference only.";
    return edit;
  }
  ShaderFileText text = CheckShaderText(changed->State->Content);
  if (!text.Error.empty()) {
    edit.Reason = std::move(text.Error);
    return edit;
  }
  if (shader.BoundAt.empty()) {
    edit.Reason = "The manifest lists no pipeline that binds the shader.";
    return edit;
  }
  edit.State = ShaderEdit::Kind::Edited;
  edit.Text = std::make_shared<const std::string>(std::move(text.Text));
  return edit;
}

BindingMatch MatchBinding(const ImportManifest& manifest,
                          const ImportedShader& shader,
                          const ImportedBinding& binding,
                          const rtsr::SessionStore::SessionSnapshot& run) {
  const auto pipeline = std::lower_bound(
      run.Pipelines.begin(), run.Pipelines.end(), binding.Pipeline,
      [](const rtsr::PipelineRecord& record, rtsr::RTSR_ID id) { return record.Id < id; });
  if (pipeline == run.Pipelines.end() || pipeline->Id != binding.Pipeline) {
    return BindingMatch::NotInRun;
  }

  const auto exported = manifest.Pipelines.find(binding.Pipeline);
  if (exported == manifest.Pipelines.end() || exported->second.Type != pipeline->Type ||
      exported->second.StateHash != pipeline->StateHash) {
    return BindingMatch::OtherPipeline;
  }

  // The stage has to bind the shader and nothing besides it: a pipeline with
  // two shaders at one stage cannot be rebuilt.
  size_t bound = 0;
  bool binds = false;
  for (const rtsr::PipelineStage& stage : pipeline->Stages) {
    if (stage.Stage != binding.Stage) {
      continue;
    }
    ++bound;
    binds = binds ||
            (stage.BytecodeHash == shader.Hash && stage.EntrypointName == shader.BindingEntrypoint);
  }
  if (!binds) {
    return BindingMatch::OtherPipeline;
  }
  return bound == 1 && pipeline->ReplacementEligible ? BindingMatch::Target
                                                     : BindingMatch::NotReplaceable;
}

} // namespace gits::gui

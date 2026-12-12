// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "rtsr/shared/server/rtsrSessionStore.h"
#include "rtsr/ui/rtsrReplacementService.h"
#include "rtsr/ui/rtsrShaderBatch.h"
#include "rtsr/ui/rtsrShaderImport.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace gits::gui {

// Brings the shaders edited in an exported folder into a live run, in two
// steps. The check reads the folder against its manifest and builds every
// edited shader once. It needs no run, and nothing of it reaches the
// application. Apply then replaces those shaders with what the check built,
// in the pipelines the manifest lists for them or in every pipeline of the run
// that binds them: it reads nothing again, so what it does follows from the
// checked folder and the run alone. One step at a time, on its own thread,
// which touches neither Studio nor a widget.
class RtsrShaderImportJob {
public:
  // Written into the folder after each step, for whoever edited the shaders.
  // An import never reads it.
  static constexpr const char* REPORT_FILE = "import-report.md";

  // The pipelines Apply replaces an edited shader in.
  enum class Scope {
    // The bindings the manifest lists for the shader, where the run has the
    // pipeline the manifest describes. What can be applied is applied.
    Manifest,
    // Every pipeline of the run that binds the shader at a stage the manifest
    // binds it at, whether the manifest lists the pipeline or not. Every one
    // is meant: see BatchScope::Run for what that changes.
    Run
  };

  struct Counts {
    size_t Done{};
    size_t Total{};
  };

  // A text file of the folder that differs from the export, whatever came of
  // its shader. The editor is pointed at it, so a shader that does not build
  // can be put right there.
  struct EditedFile {
    rtsr::RTSR_HASH Hash{};
    std::string EntrypointName;
    ShaderForm Form{ShaderForm::Source};
    std::filesystem::path Path;
  };

  struct CheckResult {
    std::filesystem::path Folder;
    // Why the folder was refused as a whole. Empty when it was checked.
    std::string Error;
    bool Cancelled{false};
    // The shaders of the manifest, and how many of them are untouched, built
    // and ready to apply, or not applicable.
    size_t Shaders{};
    size_t Unchanged{};
    size_t Ready{};
    size_t Problems{};
    std::vector<EditedFile> EditedFiles;
    // Says what was found for every shader that is not untouched. Also written
    // into the folder; ReportWritten is false when that failed.
    std::string Report;
    bool ReportWritten{true};
  };

  // A stage that Apply replaced, and the text it now runs.
  struct AppliedStage {
    rtsr::RTSR_ID Pipeline{};
    rtsr::RTSR_SHADER_STAGE Stage{rtsr::RTSR_SHADER_STAGE_UNKNOWN};
    ShaderForm Form{ShaderForm::Source};
    std::shared_ptr<const std::string> Text;
    // The hash of the bytecode the text was built into. Apply reports when all
    // its pipelines are done, and by this the stage is known to run it still.
    rtsr::RTSR_HASH BytecodeHash{};
  };

  struct ApplyResult {
    Scope ApplyScope{Scope::Manifest};
    // Why nothing was applied, or why Apply stopped before its end. Empty when
    // every pipeline had its turn.
    std::string Error;
    bool Cancelled{false};
    // The pipelines Apply meant to replace, by what became of them: replaced;
    // already running exactly these shaders; refused by the application; gone
    // or changed before their turn; left out because of the Vulkan replacement
    // limit; not reached because Apply stopped.
    size_t Replaced{};
    size_t AlreadyApplied{};
    size_t Refused{};
    size_t Gone{};
    size_t LeftOut{};
    size_t NotReached{};
    // Under the scope of the manifest: bindings it lists that this run does
    // not have.
    size_t Unmatched{};
    // Under the scope of the run: pipelines that bind an edited shader and
    // take no replacement, and bindings of one at a stage it was not built
    // for.
    size_t NotReplaceable{};
    size_t OtherStages{};
    std::time_t Ended{};
    std::vector<AppliedStage> Applied;
    // The check's report with what Apply did added to it.
    std::string Report;
    bool ReportWritten{true};
  };

  RtsrShaderImportJob(const rtsr::SessionStore& store, RtsrReplacementService& replacements);
  ~RtsrShaderImportJob();

  RtsrShaderImportJob(const RtsrShaderImportJob&) = delete;
  RtsrShaderImportJob& operator=(const RtsrShaderImportJob&) = delete;

  // Both do nothing while a step is running. A check forgets the folder
  // checked before it.
  void Check(std::filesystem::path folder, std::filesystem::path playerPath);
  // Does nothing without a checked folder either. It replaces in the run that
  // is live when it is called, and in none that begins after.
  void Apply(Scope scope);
  // What an Apply to every pipeline of the run would do now, counted from a
  // copy of the run's bindings on the calling thread. Empty while a step is
  // running, without a checked folder, and for a run the folder cannot be
  // applied to, which Apply then says.
  std::optional<BatchPreview> Preview();
  // The running step stops before its next shader or pipeline.
  void Cancel();
  // Cancel, and forget the checked folder and every result not taken yet.
  void Discard();

  bool IsRunning() const;
  // Tells the two steps apart while one is running.
  bool IsApplying() const;
  Counts Progress() const;
  // The finished step's result, once.
  std::optional<CheckResult> TakeCheckResult();
  std::optional<ApplyResult> TakeApplyResult();

private:
  // What a check leaves for Apply.
  struct Checked;

  // Starts a step on a new worker. False when no thread could be started.
  bool Launch(std::function<void()> step);
  void RunCheck(const std::filesystem::path& folder, const std::filesystem::path& playerPath);
  // generation names the run Apply was called in.
  void RunApply(const Checked& checked, Scope scope, uint64_t generation);
  // The pipelines of the run with their bindings, without a shader's bytes.
  rtsr::SessionStore::SessionSnapshot Bindings() const;
  std::shared_ptr<const Checked> CheckFolder(const std::filesystem::path& folder,
                                             const std::filesystem::path& playerPath,
                                             CheckResult& result);

  const rtsr::SessionStore& m_Store;
  RtsrReplacementService& m_Replacements;

  std::atomic<bool> m_Running{false};
  std::atomic<bool> m_Applying{false};
  std::atomic<bool> m_Cancel{false};
  std::atomic<size_t> m_Done{0};
  std::atomic<size_t> m_Total{0};

  // Guards the four below.
  std::mutex m_Mutex;
  std::shared_ptr<const Checked> m_Checked;
  std::optional<CheckResult> m_CheckResult;
  std::optional<ApplyResult> m_ApplyResult;
  // Set by Discard: the running step leaves nothing behind.
  bool m_Discarded{false};
  // Started by Launch, joined by the next one and by the destructor.
  std::thread m_Worker;
};

} // namespace gits::gui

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

#include <atomic>
#include <chrono>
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

// Applies an edit of a shader to every pipeline of the live run that uses the
// shader, and gives a shader back to all of them. Applying takes two steps.
// Prepare builds the edit once and counts what applying it would do; nothing
// of it reaches the application. Apply then replaces the shader, with what
// Prepare built, in the pipelines that bind it when Apply is called. Restore
// is a step of its own. One step at a time, on its own thread, which touches
// neither Studio nor a widget.
class RtsrShaderBatchJob {
public:
  enum class Step {
    Prepare,
    Apply,
    Restore
  };

  struct Counts {
    size_t Done{};
    size_t Total{};
  };

  // An edit of a shader, as the editor holds it.
  struct Request {
    // The shader as the pipelines bind it, and the stage the edit is for.
    rtsr::RTSR_HASH ShaderHash{};
    std::string BindingEntrypoint;
    rtsr::RTSR_SHADER_STAGE Stage{rtsr::RTSR_SHADER_STAGE_UNKNOWN};
    size_t D3DShaderVersion{};
    // The entry point of the text: the binding's for a disassembly, and the
    // one its reconstruction gave it for source.
    std::string EntrypointName;
    std::shared_ptr<const std::string> Text;
    // Text is the disassembly of the shader, to be assembled, rather than
    // reconstructed source, to be compiled.
    bool Assembly{false};
    std::filesystem::path PlayerPath;
  };

  struct PrepareResult {
    // Why there is nothing to apply. Empty when the edit was built.
    std::string Error;
    // Error is what the toolchain said of an edit it could not build.
    bool BuildFailed{false};
    // What else the toolchain said of an edit it built.
    std::string Diagnostic;
    // What Apply would do in the run as it was when the edit was built.
    BatchPreview Preview;
  };

  struct ApplyResult {
    // Why nothing was applied, or why Apply stopped before its end. Empty when
    // every pipeline had its turn.
    std::string Error;
    bool Cancelled{false};
    // The pipelines that bind the shader at the stage and take replacements,
    // by what became of them.
    size_t Replaced{};
    size_t AlreadyApplied{};
    size_t Refused{};
    size_t Gone{};
    size_t LeftOut{};
    size_t NotReached{};
    // The pipelines that bind it there and take none, and the bindings of it
    // at another stage, which are another shader.
    size_t NotReplaceable{};
    size_t OtherStages{};
    // The pipelines whose stage was replaced.
    std::vector<rtsr::RTSR_ID> Applied;
    // The hash of the bytecode the edit was built into. Apply reports when all
    // its pipelines are done, and by this a stage is known to run it still.
    rtsr::RTSR_HASH BytecodeHash{};
    // What else the toolchain said of the edit when it was built.
    std::string Diagnostic;
    // Replacements of this run that something has taken the place of, by the
    // module's count. The application may still keep each.
    size_t Superseded{};
    std::time_t Ended{};
    std::chrono::milliseconds Took{};
    // What was and was not applied, and why.
    std::string Report;
  };

  struct RestoreResult {
    // Why nothing was restored, or why the restore stopped before its end.
    std::string Error;
    bool Cancelled{false};
    // The pipelines whose stage ran a replacement of the shader, by what
    // became of them.
    size_t Reset{};
    size_t Rebuilt{};
    size_t AlreadyRestored{};
    size_t Refused{};
    size_t Gone{};
    size_t NotReached{};
    // The pipelines whose stage runs the shader of the application again.
    std::vector<rtsr::RTSR_ID> Restored;
    size_t Superseded{};
    std::time_t Ended{};
    std::chrono::milliseconds Took{};
    std::string Report;
  };

  RtsrShaderBatchJob(const rtsr::SessionStore& store, RtsrReplacementService& replacements);
  ~RtsrShaderBatchJob();

  RtsrShaderBatchJob(const RtsrShaderBatchJob&) = delete;
  RtsrShaderBatchJob& operator=(const RtsrShaderBatchJob&) = delete;

  // Each does nothing while a step is running. They work in the run that is
  // live when they are called, and in none that begins after. Prepare and
  // Restore forget the edit prepared before them and every result not taken.
  void Prepare(Request request);
  // Does nothing without a prepared edit either, and uses it up.
  void Apply();
  // Gives the shader back to every stage that binds it, with that entry point
  // at that stage, and runs a replacement.
  void Restore(rtsr::RTSR_HASH shaderHash,
               std::string bindingEntrypoint,
               rtsr::RTSR_SHADER_STAGE stage);
  // The running step stops before its next pipeline. A build is not stopped.
  void Cancel();
  // Cancel, and forget the prepared edit and every result not taken yet.
  void Discard();

  bool IsRunning() const;
  // Which step is running, or ran last.
  Step CurrentStep() const;
  Counts Progress() const;
  // The finished step's result, once.
  std::optional<PrepareResult> TakePrepareResult();
  std::optional<ApplyResult> TakeApplyResult();
  std::optional<RestoreResult> TakeRestoreResult();

private:
  // What Prepare leaves for Apply.
  struct Prepared;

  // Starts a step on a new worker. False when no thread could be started.
  bool Launch(Step step, std::function<void()> work);
  // generation names the run the step was called in.
  void RunPrepare(const Request& request, uint64_t generation);
  void RunApply(const Prepared& prepared, uint64_t generation);
  void RunRestore(rtsr::RTSR_HASH shaderHash,
                  const std::string& bindingEntrypoint,
                  rtsr::RTSR_SHADER_STAGE stage,
                  uint64_t generation);
  // The pipelines of the run with their bindings, without a shader's bytes.
  rtsr::SessionStore::SessionSnapshot Bindings() const;

  const rtsr::SessionStore& m_Store;
  RtsrReplacementService& m_Replacements;

  std::atomic<bool> m_Running{false};
  std::atomic<Step> m_Step{Step::Prepare};
  std::atomic<bool> m_Cancel{false};
  std::atomic<size_t> m_Done{0};
  std::atomic<size_t> m_Total{0};

  // Guards the five below.
  std::mutex m_Mutex;
  std::shared_ptr<const Prepared> m_Prepared;
  std::optional<PrepareResult> m_PrepareResult;
  std::optional<ApplyResult> m_ApplyResult;
  std::optional<RestoreResult> m_RestoreResult;
  // Set by Discard: the running step leaves nothing behind.
  bool m_Discarded{false};
  // Started by Launch, joined by the next one and by the destructor.
  std::thread m_Worker;
};

} // namespace gits::gui

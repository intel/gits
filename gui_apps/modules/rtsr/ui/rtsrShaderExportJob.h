// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "rtsr/shared/server/rtsrSessionStore.h"
#include "rtsr/ui/rtsrPerformanceStats.h"
#include "rtsr/ui/rtsrRunContext.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>

namespace gits::gui {

// Writes the bytecode of a run's shaders to a folder and, when asked, its
// disassembly and the source reconstructed from it, with a manifest that
// describes every file and binding and, when asked, the run's pipeline states,
// timings and origin. The source a shader was compiled from is written with
// the bytecode of every shader that carries it. One export at a time, on its
// own thread, from owned copies: it outlives the session they were taken from
// and never touches the store, Studio or a widget.
class RtsrShaderExportJob {
public:
  enum class Scope {
    All,
    Listed
  };

  // Ray tracing shaders are not harvested, so they are not offered.
  static constexpr std::array STAGES{rtsr::RTSR_SHADER_STAGE_VERTEX,
                                     rtsr::RTSR_SHADER_STAGE_TESSELLATION_CONTROL,
                                     rtsr::RTSR_SHADER_STAGE_TESSELLATION_EVALUATION,
                                     rtsr::RTSR_SHADER_STAGE_GEOMETRY,
                                     rtsr::RTSR_SHADER_STAGE_FRAGMENT,
                                     rtsr::RTSR_SHADER_STAGE_COMPUTE};

  // The timings kept when the export was requested.
  struct TimingWindow {
    WindowAggregate Window;
    // The client's frame numbers of the oldest and the newest frame.
    size_t FirstFrame{};
    size_t LastFrame{};
  };

  struct Request {
    // Already limited to the pipelines to export. Holds their states when
    // PipelineData is set.
    rtsr::SessionStore::SessionSnapshot Snapshot;
    std::set<rtsr::RTSR_SHADER_STAGE> Stages;
    // How the pipelines were chosen, for the manifest.
    Scope PipelineScope{Scope::All};
    // The export goes into a new subfolder of this one.
    std::filesystem::path Folder;
    std::filesystem::path PlayerPath;
    RtsrRunContext Run;
    // Also reconstructs the source of every shader, HLSL or GLSL. DXBC has
    // none. The bytecode is written either way.
    bool Sources{false};
    // Also writes the disassembly of every bytecode.
    bool Disassembly{false};
    bool PipelineData{false};
    bool Metadata{false};
    bool Performance{false};
    // Empty when Performance is off or no frame was collected.
    std::optional<TimingWindow> Timings;
  };

  struct Result {
    std::filesystem::path OutputFolder;
    size_t Pipelines{};
    // Shaders whose bytecode was written, and those whose bytecode was not.
    size_t Exported{};
    size_t Failed{};
    // Files written with the source that shaders were compiled from, and
    // bytecodes whose source is there and was not written: it could not be
    // read or written, or it is larger than the text an import reads. Both
    // stay zero when no shader carries its source.
    size_t Originals{};
    size_t OriginalFailures{};
    // Source files written, and shaders whose source could not be
    // reconstructed. Both stay zero unless sources were asked for.
    size_t Sources{};
    size_t SourceFailures{};
    // Disassembly files written, and bytecodes that could not be disassembled.
    // Both stay zero unless the disassembly was asked for.
    size_t Disassemblies{};
    size_t DisassemblyFailures{};
    bool Cancelled{false};
    // Why the export as a whole stopped. Empty when it ran to its end, even if
    // single shaders failed.
    std::string Error;
  };

  struct Counts {
    size_t Done{};
    size_t Total{};
  };

  RtsrShaderExportJob() = default;
  ~RtsrShaderExportJob();

  RtsrShaderExportJob(const RtsrShaderExportJob&) = delete;
  RtsrShaderExportJob& operator=(const RtsrShaderExportJob&) = delete;

  // Does nothing while an export is running.
  void Start(Request request);
  // The worker stops before the next file and still writes the manifest,
  // marked incomplete.
  void Cancel();

  bool IsRunning() const;
  Counts Progress() const;
  // The finished export's result, once.
  std::optional<Result> TakeResult();

private:
  void Run(const Request& request);
  void Export(const Request& request, Result& result);

  std::atomic<bool> m_Running{false};
  std::atomic<bool> m_Cancel{false};
  std::atomic<size_t> m_Done{0};
  std::atomic<size_t> m_Total{0};
  std::mutex m_Mutex;
  std::optional<Result> m_Result;
  // Started by Start(), joined by the next Start() and by the destructor.
  std::thread m_Worker;
};

} // namespace gits::gui

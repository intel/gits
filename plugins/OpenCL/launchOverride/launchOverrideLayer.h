// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "bit_range.h"
#include "launchNumbering.h"
#include "layerAuto.h"
#include "pluginDriver.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace gits::opencl {

struct LaunchOverrideConfig {
  // The launches the player skips, by number (see BitRange and launchNumbering.h): "-" for
  // none, "+" for all.
  std::string SkipLaunches{"-"};
  // The launches whose work sizes GlobalWorkSize and LocalWorkSize change.
  std::string WorkSizeLaunches{"-"};
  // Empty to keep the recorded sizes; see ParseWorkSize.
  std::string GlobalWorkSize;
  std::string LocalWorkSize;
};

// A work size that takes the place of the recorded one of a launch.
struct WorkSizeOverride {
  bool Set{false};
  // NULL, which lets the driver choose a local work size.
  bool Null{false};
  // The sizes of the dimensions in order. One size applies to every dimension.
  std::vector<uint64_t> Sizes;
};

// "" for none, a size such as "64" for every dimension, sizes of the dimensions in order such as
// "256,4", or, if `allowNull`, "null". Throws std::invalid_argument for anything else and for a
// size of 0.
WorkSizeOverride ParseWorkSize(const std::string& text, bool allowNull);

// Applies `workSize` to the size of a launch of `dimensions`. Sizes after the dimensions of the
// launch are ignored, and the dimensions after the sizes keep their recorded sizes. Returns
// false, changing nothing, if the recorded size is NULL and the sizes do not cover every
// dimension.
bool ApplyWorkSize(const WorkSizeOverride& workSize,
                   uint32_t dimensions,
                   ArrayArgument<uint64_t>& size);

// Skips kernel launches, or changes their work sizes, in the player before the driver gets
// them, and logs each one. A skipped launch is replaced with a marker (Command::m_Skip), so that
// the commands that wait for its event still run. Launch N is the N-th clEnqueueNDRangeKernel,
// failed ones included; clEnqueueTask is not numbered. The stream keeps the recorded launches:
// a subcapture holds those.
class LaunchOverrideLayer : public Layer {
public:
  // `driver` names kernels in the log; it is not called if `execute` is false, when the layer
  // changes nothing.
  LaunchOverrideLayer(const LaunchOverrideConfig& config,
                      const PluginDriverFunctions& driver,
                      bool execute);

  void Pre(clEnqueueNDRangeKernelCommand& command) override;

private:
  std::string KernelName(cl_kernel kernel) const;

  const PluginDriverFunctions m_Driver;
  const bool m_Execute;
  const BitRange m_SkipLaunches;
  const BitRange m_WorkSizeLaunches;
  const WorkSizeOverride m_GlobalWorkSize;
  const WorkSizeOverride m_LocalWorkSize;
  std::mutex m_Mutex;
  LaunchCounter m_LaunchCounter;
};

} // namespace gits::opencl

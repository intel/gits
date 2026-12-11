// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "unsupportedCommandRunner.h"

#include "layerAuto.h"
#include "log.h"
#include "playerManager.h"

#include <string>
#include <unordered_set>

namespace gits::opencl {

void UnsupportedCommandRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }

  // The stream reader runs the commands one after another on one thread, so the names need
  // no lock here.
  static std::unordered_set<std::string> alreadyWarned;
  if (alreadyWarned.insert(command.m_Name).second) {
    LOG_WARNING << "Replay skipped unsupported OpenCL command (degraded fidelity): "
                << command.m_Name;
  }

  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

} // namespace gits::opencl

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "unsupportedCommandRunner.h"

#include "layerAuto.h"
#include "playerManager.h"

#include <stdexcept>
#include <string>

namespace gits::levelzero {

void UnsupportedCommandRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  // The stream has the command because the application called it, so replaying without it
  // would not reproduce the application.
  if (manager.ExecuteCommands()) {
    throw std::runtime_error("GITS can't execute the Level Zero command " + command.m_Name +
                             ", which the recorder could not record. To decode the stream "
                             "without a Level Zero driver, set Common.Player.Execute to false.");
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

} // namespace gits::levelzero

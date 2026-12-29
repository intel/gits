// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "memoryUpdateRunner.h"

#include "layerAuto.h"
#include "playerManager.h"

namespace gits::levelzero {

void MemoryUpdateRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    ThrowNotReplayed();
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

} // namespace gits::levelzero

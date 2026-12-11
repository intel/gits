// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "blockingCallReturnedRunner.h"

#include "layerAuto.h"
#include "playerManager.h"

namespace gits::opencl {

void BlockingCallReturnedRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  manager.GetBlockingCallService().Returned(command.m_ThreadId, command.m_CallKey);
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

} // namespace gits::opencl

// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "blockingCallReturnedRunner.h"

#include "blockingCallService.h"
#include "layerAuto.h"
#include "playerManager.h"

namespace gits::levelzero {

void BlockingCallReturnedRunner::Run() {
  CheckDecoded();
  BlockingCallService::Get().Returned(command.m_ThreadId, command.m_CallKey);
  auto& manager = PlayerManager::Get();
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

} // namespace gits::levelzero

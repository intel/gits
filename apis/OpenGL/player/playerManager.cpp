// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "playerManager.h"

#include "crossApiObjectResolvers.h"
#include "hdcVirtualizationService.h"
#include "messageBus.h"
#include "openGLCommandFactory.h"

namespace gits::opengl {

PlayerManager& PlayerManager::Get() {
  static PlayerManager instance;
  return instance;
}

void OpenGLCommandFactory::CreatePlayer() {
  PlayerManager::Get();
}

PlayerManager::PlayerManager() {
  m_LayerManager.LoadLayers();
  RegisterReplayedCrossApiObjects([](uint64_t recorded) {
    return reinterpret_cast<uint64_t>(
        HdcVirtualizationService::Get().Resolve(reinterpret_cast<HDC>(recorded)));
  });
  gits::MessageBus::get().subscribe({PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT},
                                    [this](Topic, const MessagePtr&) { Shutdown(); });
}

PlayerManager::~PlayerManager() {
  Shutdown();
}

void PlayerManager::Shutdown() {
  if (m_Shutdown) {
    return;
  }
  m_Shutdown = true;
  m_LayerManager.Shutdown();
}

} // namespace gits::opengl

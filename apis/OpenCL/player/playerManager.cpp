// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "playerManager.h"

#include "configurator.h"
#include "dynamic_linker.h"
#include "log.h"
#include "messageBus.h"
#include "openCLCommandFactory.h"
#include "realFunctions.h"

#include <windows.h>

#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>

namespace gits::opencl {

namespace {

// The OpenCL library of the system. It stays loaded for as long as the process runs.
dl::SharedObject g_RealLibrary = nullptr;

dl::SharedObject OpenRealLibrary() {
  // A library named without a directory is opened by its full path in the system directory,
  // as the interceptor opens it: the directory of the player comes first in the search for
  // a library by name, and an interceptor of GITS there would record the replay.
  std::filesystem::path path = Configurator::Get().common.player.libCL;
  if (!path.has_parent_path()) {
    char systemDirectory[MAX_PATH] = {};
    const UINT length = GetSystemDirectoryA(systemDirectory, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
      throw std::runtime_error("Could not locate the Windows system directory");
    }
    path = std::filesystem::path(systemDirectory) / path;
  }
  const std::string name = path.string();
  const dl::SharedObject library = dl::open_library(name.c_str());
  if (library == nullptr) {
    throw std::runtime_error(
        "Could not load the OpenCL library \"" + name + "\" (Common.Player.LibCL) " +
        "to execute the OpenCL commands of the stream: " + dl::last_error() +
        ". Install an OpenCL driver, set Common.Player.LibCL to an OpenCL library, or set "
        "Common.Player.Execute to false to decode the stream without one.");
  }
  LOG_INFO << "Executing the OpenCL commands of the stream with " << name;
  return library;
}

} // namespace

void* dispatch::GetRealFunction(const char* name) {
  return g_RealLibrary != nullptr ? dl::load_symbol(g_RealLibrary, name) : nullptr;
}

PlayerManager& PlayerManager::Get() {
  static PlayerManager instance;
  return instance;
}

void OpenCLCommandFactory::CreatePlayer() {
  PlayerManager::Get();
}

PlayerManager::PlayerManager() : m_ExecuteCommands(Configurator::Get().common.player.execute) {
  if (m_ExecuteCommands) {
    g_RealLibrary = OpenRealLibrary();
  }
  // The bus calls subscribers in the order they subscribed, and the plugins write what they
  // found when the player exits, so the calls the stream ends within finish before.
  m_Subscriptions.Add({PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT}, [this](Topic, const MessagePtr&) {
    if (!m_Shutdown) {
      m_BlockingCallService.FinishAll();
    }
  });
  m_LayerManager.LoadLayers(m_BlockingCallService);
  m_Subscriptions.Add({PUBLISHER_PLAYER, TOPIC_END},
                      [this](Topic, const MessagePtr&) { m_StreamEnded = true; });
  // The player publishes the exit after the end of the stream, where it catches what a
  // subscriber throws, logs it and exits with a failure, and once more where it does not
  // catch; the subscribers after this one run at the second.
  m_Subscriptions.Add({PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT}, [this](Topic, const MessagePtr&) {
    Shutdown();
    if (m_StreamEnded && m_ReplayFailures != 0 && !m_ReplayFailuresReported) {
      m_ReplayFailuresReported = true;
      throw std::runtime_error(std::to_string(m_ReplayFailures) +
                               " OpenCL command(s) failed in the replay; the player exits "
                               "with a failure");
    }
  });
}

PlayerManager::~PlayerManager() {
  Shutdown();
}

void PlayerManager::Shutdown() {
  if (m_Shutdown) {
    return;
  }
  m_Shutdown = true;
  m_BlockingCallService.FinishAll();
  m_ReplayFailures = m_LayerManager.Shutdown();
}

PlayerManager::Subscriptions::~Subscriptions() {
  for (const unsigned id : m_Ids) {
    MessageBus::get().unsubscribe(id);
  }
}

void PlayerManager::Subscriptions::Add(Topic topic, SubscriberCb callback) {
  m_Ids.push_back(MessageBus::get().subscribe(topic, std::move(callback)));
}

} // namespace gits::opencl

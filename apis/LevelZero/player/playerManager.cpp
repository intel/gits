// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "playerManager.h"

#include "allocationMapService.h"
#include "blockingCallService.h"
#include "configurator.h"
#include "dynamic_linker.h"
#include "levelZeroCommandFactory.h"
#include "log.h"
#include "logZeErrorLayer.h"
#include "makePluginDriver.h"
#include "pluginService.h"
#include "realFunctions.h"
#include "traceLayerAuto.h"
#include "traceLayerGroup.h"

#include <windows.h>

#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>

namespace gits::levelzero {

namespace {

// The Level Zero loader of the system. It stays loaded for as long as the process runs.
dl::SharedObject g_RealLibrary = nullptr;

// The commands a plugin gets hold the addresses of the stream in their pointers and kernel
// arguments, and the memory of the replay holds those of the replay.
PluginDriverFunctions MakePlayerPluginDriver() {
  PluginDriverFunctions functions = MakePluginDriverFunctions();
  // The pointers of commands are translated whether or not stored addresses are.
  functions.ReplayAddress = [](uint64_t recorded, bool orEnd) {
    const void* replay = AllocationMapService::Get().Find(recorded, orEnd);
    return replay != nullptr ? reinterpret_cast<uintptr_t>(replay) : recorded;
  };
  functions.StreamAddresses = [](uint8_t* data, size_t size, uint64_t source, size_t* ambiguous) {
    return AllocationMapService::Get().RecordedAddresses(data, size, source, ambiguous);
  };
  return functions;
}

std::filesystem::path SystemDirectory() {
  char systemDirectory[MAX_PATH] = {};
  const UINT length = GetSystemDirectoryA(systemDirectory, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    throw std::runtime_error("Could not locate the Windows system directory");
  }
  return systemDirectory;
}

dl::SharedObject OpenRealLibrary() {
  // A library named without a directory is opened by its full path in the system directory,
  // as the interceptor opens it: the directory of the player comes first in the search for
  // a library by name, and an interceptor of GITS there would record the replay.
  std::filesystem::path path = Configurator::Get().common.player.libL0;
  if (!path.has_parent_path()) {
    path = SystemDirectory() / path;
  }
  const std::string name = path.string();
  const dl::SharedObject library = dl::open_library(name.c_str());
  if (library == nullptr) {
    throw std::runtime_error(
        "Could not load the Level Zero loader \"" + name + "\" (Common.Player.LibL0) " +
        "to execute the Level Zero commands of the stream: " + dl::last_error() +
        ". Install a Level Zero driver, set Common.Player.LibL0 to a Level Zero loader, or "
        "set Common.Player.Execute to false to decode the stream without one.");
  }
  LOG_INFO << "Executing the Level Zero commands of the stream with " << name;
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

void LevelZeroCommandFactory::CreatePlayer() {
  PlayerManager::Get();
}

PlayerManager::PlayerManager() : m_ExecuteCommands(Configurator::Get().common.player.execute) {
  AllocationMapService::Get().SetTranslateStoredAddresses(
      Configurator::Get().levelZero.player.translateStoredAddresses);
  // Without the driver the commands keep the results of the recording.
  if (m_ExecuteCommands) {
    g_RealLibrary = OpenRealLibrary();
    m_LogZeErrorLayer = std::make_unique<LogZeErrorLayer>();
    m_PreLayers.push_back(m_LogZeErrorLayer.get());
    m_PostLayers.push_back(m_LogZeErrorLayer.get());
  }
  m_TraceLayerGroup = std::make_unique<TraceLayerGroup>();
  if (m_TraceLayerGroup->TracesPreCalls() || m_TraceLayerGroup->TracesPostCalls()) {
    m_TraceLayer = m_TraceLayerGroup->CreateLayer();
    if (m_TraceLayerGroup->TracesPreCalls()) {
      m_PreLayers.push_back(m_TraceLayer.get());
    }
    if (m_TraceLayerGroup->TracesPostCalls()) {
      m_PostLayers.push_back(m_TraceLayer.get());
    }
  }
  m_PluginService = std::make_unique<PluginService>();
  // Never destroyed, as the plugins keep it.
  static const PluginDriverFunctions pluginDriver = MakePlayerPluginDriver();
  m_PluginService->LoadPlugins(&pluginDriver);
  for (const auto& plugin : m_PluginService->GetPlugins()) {
    if (Layer* layer = static_cast<Layer*>(plugin.Impl->getImpl())) {
      m_PreLayers.push_back(layer);
      m_PostLayers.push_back(layer);
    }
  }
  m_Subscriptions.Add({PUBLISHER_PLAYER, TOPIC_END}, [this](Topic, const MessagePtr&) {
    // Timed-out calls never reach the error layer's Post hook.
    m_ReplayFailures += BlockingCallService::Get().FinishAll();
    m_StreamEnded = true;
  });
  // The player publishes the exit after the end of the stream, where it catches what a
  // subscriber throws, logs it and exits with a failure, and once more where it does not
  // catch; the subscribers after this one run at the second.
  m_Subscriptions.Add({PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT}, [this](Topic, const MessagePtr&) {
    Shutdown();
    if (m_StreamEnded && m_ReplayFailures != 0 && !m_ReplayFailuresReported) {
      m_ReplayFailuresReported = true;
      throw std::runtime_error(std::to_string(m_ReplayFailures) +
                               " Level Zero command(s) failed in the replay; the player exits "
                               "with a failure");
    }
  });
}

PlayerManager::~PlayerManager() {
  Shutdown();
  // Destroyed during process exit, after the plugin libraries were detached and destroyed
  // their plugins, so unloading them here would destroy them twice.
  (void)m_PluginService.release();
}

void PlayerManager::Shutdown() {
  if (m_Shutdown) {
    return;
  }
  m_Shutdown = true;
  if (m_LogZeErrorLayer != nullptr) {
    m_LogZeErrorLayer->LogSummary();
    m_ReplayFailures += m_LogZeErrorLayer->FailureCount();
  }
  // The lists point to the layers.
  m_PreLayers.clear();
  m_PostLayers.clear();
  m_LogZeErrorLayer.reset();
  m_TraceLayer.reset();
  if (m_TraceLayerGroup != nullptr) {
    m_TraceLayerGroup->Flush();
    m_TraceLayerGroup.reset();
  }
}

PlayerManager::Subscriptions::~Subscriptions() {
  for (const unsigned id : m_Ids) {
    MessageBus::get().unsubscribe(id);
  }
}

void PlayerManager::Subscriptions::Add(Topic topic, SubscriberCb callback) {
  m_Ids.push_back(MessageBus::get().subscribe(topic, std::move(callback)));
}

} // namespace gits::levelzero

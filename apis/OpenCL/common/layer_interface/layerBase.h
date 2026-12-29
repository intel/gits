// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "command.h"

#include <string>
#include <utility>

namespace gits::opencl {

// Base of the generated Layer (layerAuto.h): the hooks that run for every command, whatever
// its type. Layer adds a pair of hooks per command type, which call these by default.
class LayerBase {
public:
  explicit LayerBase(std::string name) : m_Name(std::move(name)) {}
  virtual ~LayerBase() = default;

  const std::string& GetName() const {
    return m_Name;
  }

  // Runs before the driver is called.
  virtual void Pre(Command& /*command*/) {}
  // Runs after the driver returned, when the command holds what the driver wrote.
  virtual void Post(Command& /*command*/) {}

  // Whether the layer reads the keys of the objects among the arguments of a command, or what
  // the recorder derives from them, such as what the value of a kernel argument holds. Unless a
  // layer does or a stream is recorded, the recorder gives most objects no key (see
  // CaptureManager::MapsHandles).
  virtual bool UsesHandleKeys() const {
    return true;
  }

  // Whether the layer waits for commands (clWaitForEvents of PluginDriverFunctions). Only then,
  // or while a stream is recorded, the recorder follows the callbacks of the application, where
  // OpenCL leaves a wait undefined (see FollowsApplicationCallbacks and InApplicationCallback).
  virtual bool WaitsForCommands() const {
    return false;
  }

private:
  std::string m_Name;
};

} // namespace gits::opencl

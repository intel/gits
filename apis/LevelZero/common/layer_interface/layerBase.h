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

namespace gits::levelzero {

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

  // Whether the layer reads the arguments of commands, including the keys of their objects, or
  // only their identifier, name, key, thread and result. Asked once, when it is loaded. While no
  // stream is recorded and no layer reads them, the commands have no arguments.
  virtual bool UsesCommandArguments() const {
    return true;
  }
  // Whether the layer reads the keys of commands. Asked once, when it is loaded. While no stream
  // is recorded and no layer reads them, the command keys are 0.
  virtual bool UsesCommandKeys() const {
    return true;
  }

private:
  std::string m_Name;
};

} // namespace gits::levelzero

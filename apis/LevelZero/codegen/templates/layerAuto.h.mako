// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// A layer sees the commands of the application on their way to the driver and back. Layer
// has a pair of hooks for every command enabled for capture and for the commands written
// by hand (commandsCustom.h). A layer overrides the hooks of the commands it handles; the
// others arrive at the hooks of LayerBase, which take any command.

#pragma once

#include "commandsAuto.h"
#include "commandsCustom.h"
#include "layerBase.h"

namespace gits::levelzero {

class Layer : public LayerBase {
public:
  using LayerBase::LayerBase;

  using LayerBase::Post;
  using LayerBase::Pre;

% for cmd in commands:
  virtual void Pre(${cmd.name}Command& command) {
    static_cast<LayerBase&>(*this).Pre(static_cast<Command&>(command));
  }
  virtual void Post(${cmd.name}Command& command) {
    static_cast<LayerBase&>(*this).Post(static_cast<Command&>(command));
  }
% endfor
% for name in custom_commands:

  virtual void Pre(${name}& command) {
    static_cast<LayerBase&>(*this).Pre(static_cast<Command&>(command));
  }
  virtual void Post(${name}& command) {
    static_cast<LayerBase&>(*this).Post(static_cast<Command&>(command));
  }
% endfor
};

} // namespace gits::levelzero

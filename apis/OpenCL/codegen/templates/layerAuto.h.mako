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

namespace gits::opencl {

class Layer : public LayerBase {
public:
  using LayerBase::LayerBase;

  using LayerBase::Post;
  using LayerBase::Pre;

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
  virtual void Pre(${cmd.name}Command& command) {
    static_cast<LayerBase&>(*this).Pre(static_cast<Command&>(command));
  }
  virtual void Post(${cmd.name}Command& command) {
    static_cast<LayerBase&>(*this).Post(static_cast<Command&>(command));
  }
% endfor
% if guard:
#endif
% endif
% endfor

  virtual void Pre(UnsupportedCommand& command) {
    static_cast<LayerBase&>(*this).Pre(static_cast<Command&>(command));
  }
  virtual void Post(UnsupportedCommand& command) {
    static_cast<LayerBase&>(*this).Post(static_cast<Command&>(command));
  }
  virtual void Pre(BlockingCallReturnedCommand& command) {
    static_cast<LayerBase&>(*this).Pre(static_cast<Command&>(command));
  }
  virtual void Post(BlockingCallReturnedCommand& command) {
    static_cast<LayerBase&>(*this).Post(static_cast<Command&>(command));
  }
  virtual void Pre(UsmMemoryUpdateCommand& command) {
    static_cast<LayerBase&>(*this).Pre(static_cast<Command&>(command));
  }
  virtual void Post(UsmMemoryUpdateCommand& command) {
    static_cast<LayerBase&>(*this).Post(static_cast<Command&>(command));
  }
  virtual void Pre(UsmWriterEventCommand& command) {
    static_cast<LayerBase&>(*this).Pre(static_cast<Command&>(command));
  }
  virtual void Post(UsmWriterEventCommand& command) {
    static_cast<LayerBase&>(*this).Post(static_cast<Command&>(command));
  }
  virtual void Pre(BufferContentsCommand& command) {
    static_cast<LayerBase&>(*this).Pre(static_cast<Command&>(command));
  }
  virtual void Post(BufferContentsCommand& command) {
    static_cast<LayerBase&>(*this).Post(static_cast<Command&>(command));
  }
};

} // namespace gits::opencl

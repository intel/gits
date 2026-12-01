// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${header}

#pragma once

#include "layerAuto.h"

#include <functional>

namespace gits {
namespace DirectX {

// Calls a function with the key and the interface of every object a command creates. The interface
// is null if the creation failed, was skipped or completes later (shaders compiled in background
// threads).
class ObjectCreationLayer : public Layer {
public:
  using Callback = std::function<void(ObjectKey, IUnknown*)>;

  explicit ObjectCreationLayer(Callback onObjectCreated)
      : Layer("ObjectCreation"), m_OnObjectCreated(std::move(onObjectCreated)) {}

  void Post(IUnknownQueryInterfaceCommand& c) override;
  %for function in functions:
  %if is_interface_creation(function):
  void Post(${function.name}Command& c) override;
  %endif
  %endfor
  %for interface in interfaces:
  %for function in interface.functions:
  %if is_interface_creation(function):
  void Post(${interface.name}${function.name}Command& c) override;
  %endif
  %endfor
  %endfor

private:
  template <typename Command, typename Argument>
  void OnCreated(Command& c, Argument& arg, bool succeeded) {
    if (!arg.Key) {
      return;
    }
    const bool created = succeeded && !c.Skip && arg.Value && *arg.Value;
    m_OnObjectCreated(arg.Key, created ? static_cast<IUnknown*>(*arg.Value) : nullptr);
  }

  Callback m_OnObjectCreated;
};

} // namespace DirectX
} // namespace gits

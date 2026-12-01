// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${header}

#include "objectCreationLayerAuto.h"

namespace gits {
namespace DirectX {

void ObjectCreationLayer::Post(IUnknownQueryInterfaceCommand& c) {
  // The player adds the interface only for a new key.
  if (c.m_ppvObject.Key != c.m_Object.Key) {
    OnCreated(c, c.m_ppvObject, c.m_Result.Value == S_OK);
  }
}

<%def name="post_body(function)">\
  %for param in function.params:
  %if param.is_interface_creation:
  %if is_xess_function(function) or is_xell_function(function) or is_xefg_function(function):
  OnCreated(c, c.m_${param.name}, c.m_Result.Value == ${get_success_return_value(function)});
  %else:
  OnCreated(c, c.m_${param.name}, c.m_Result.Value == S_OK);
  %endif
  %endif
  %endfor
</%def>\
%for function in functions:
%if is_interface_creation(function):
void ObjectCreationLayer::Post(${function.name}Command& c) {
${post_body(function)}\
}

%endif
%endfor
%for interface in interfaces:
%for function in interface.functions:
%if is_interface_creation(function):
void ObjectCreationLayer::Post(${interface.name}${function.name}Command& c) {
${post_body(function)}\
}

%endif
%endfor
%endfor
} // namespace DirectX
} // namespace gits

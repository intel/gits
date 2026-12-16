// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${header}

#include "printUnionsAuto.h"
#include "printStructuresAuto.h"
#include "printCustom.h"
#include "printGeneric.h"

namespace gits {
namespace vulkan {

<%
union_selector_types = get_union_selector_types(structures, unions)
%>\
%for union in unions:
<% define = get_define(union.platform) %>\
<% seltype = union_selector_types.get(union.name) %>\
% if define:
#ifdef ${define}
% endif

% if seltype:
// Print only the arm selected for this call (same as argumentCoders).
FastOStream& Print${union.name}(FastOStream& stream, const ${union.name}& value, ${seltype} selector) {
  PrintText(stream, "${union.name}{");
  switch (selector) {
${print_union_selected_switch(union, bitmasks)}\
  }
  PrintText(stream, "}");
  return stream;
}

FastOStream& Print${union.name}(FastOStream& stream, const ${union.name}* value, ${seltype} selector) {
  if (value) {
    return Print${union.name}(stream, *value, selector);
  }
  return PrintText(stream, "nullptr");
}

// Opaque: Argument<< cannot pass a selector.
FastOStream& operator<<(FastOStream& stream, const ${union.name}& value) {
  (void)value;
  return PrintText(stream, "${union.name}{...}");
}

% else:
// No vk.xml selector: dump every arm. Pointer arms print as addresses only.
FastOStream& Print${union.name}(FastOStream& stream, const ${union.name}& value) {
${print_union_all_arms(union, bitmasks)}\
  return stream;
}

FastOStream& Print${union.name}(FastOStream& stream, const ${union.name}* value) {
  if (value) {
    return Print${union.name}(stream, *value);
  }
  return PrintText(stream, "nullptr");
}

FastOStream& operator<<(FastOStream& stream, const ${union.name}& value) {
  return Print${union.name}(stream, value);
}

% endif
FastOStream& operator<<(FastOStream& stream, const ${union.name}* value) {
  if (value) {
    return stream << *value;
  }
  return PrintText(stream, "nullptr");
}

% if define:
#endif
% endif
%endfor

} // namespace vulkan
} // namespace gits

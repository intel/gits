// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${header}

#pragma once

#include "fastOStream.h"
#include "vulkanHeader2.h"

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
FastOStream& Print${union.name}(FastOStream& stream, const ${union.name}& value, ${seltype} selector);
FastOStream& Print${union.name}(FastOStream& stream, const ${union.name}* value, ${seltype} selector);
% else:
FastOStream& Print${union.name}(FastOStream& stream, const ${union.name}& value);
FastOStream& Print${union.name}(FastOStream& stream, const ${union.name}* value);
% endif
FastOStream& operator<<(FastOStream& stream, const ${union.name}& value);
FastOStream& operator<<(FastOStream& stream, const ${union.name}* value);

% if define:
#endif
% endif
%endfor

} // namespace vulkan
} // namespace gits

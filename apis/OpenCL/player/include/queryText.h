// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace gits::opencl {

// How a text a query returns ends.
enum class QueryTextEnd {
  // At the first null.
  CutAtNul,
  // Before the null and the white space it ends with.
  TrimWhitespace,
};

// A text a query returns, such as the name of a device or a build log, ended as `end` says;
// empty if the query failed. `function` is called as `function(object, arguments..., size,
// value, sizeRet)`.
template <typename Function, typename Object, typename... Arguments>
std::string QueryText(QueryTextEnd end, Function function, Object object, Arguments... arguments) {
  size_t size = 0;
  if (function(object, arguments..., 0, nullptr, &size) != CL_SUCCESS || size == 0) {
    return {};
  }
  std::string text(size, '\0');
  if (function(object, arguments..., size, text.data(), nullptr) != CL_SUCCESS) {
    return {};
  }
  if (end == QueryTextEnd::CutAtNul) {
    text.resize(std::char_traits<char>::length(text.c_str()));
  } else {
    const size_t last = text.find_last_not_of(std::string_view("\0 \t\r\n", 5));
    text.resize(last == std::string::npos ? 0 : last + 1);
  }
  return text;
}

} // namespace gits::opencl

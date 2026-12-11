// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The names the registry gives values, which the trace prints values by (see layers/trace and
// codegen/generator_trace.py), and the types of the values of property lists and of
// information queries that have names (codegen/trace_metadata.py).

#pragma once

#include "clTypes.h"

#include <cstdint>
#include <span>
#include <type_traits>

namespace gits::opencl {

// A value of a type of the registry with its name.
struct EnumName {
  int64_t Value;
  const char* Name;
};

// The value of the property Property of a property list: printed by Values, as one value or,
// if IsList, as a list of values that ends with ListEnd, printed as ListEndName.
struct PropertyNames {
  int64_t Property;
  std::span<const EnumName> Values;
  bool Flags;
  bool IsList;
  int64_t ListEnd;
  const char* ListEndName;
};

// The names of the properties of a list and how their values are printed.
struct PropertyListNames {
  std::span<const EnumName> Properties;
  std::span<const PropertyNames> Values;
};

enum class InfoResultKind : uint8_t {
  Enum,
  Flags,
  PropertyList,
  ImageFormat,
};

// What an information query returns for the property Param: elements of ElementSize bytes,
// printed by Names (Enum, Flags) or as a property list of List, or a cl_image_format.
struct InfoResultNames {
  int64_t Param;
  InfoResultKind Kind;
  std::span<const EnumName> Names;
  const PropertyListNames* List;
  uint8_t ElementSize;
  bool Signed;
};

% for table in enum_tables:
inline constexpr EnumName ${table.constant}[] = {
% for number, name in table.values:
    {${cpp_number(number)}, "${name}"},
% endfor
};

% endfor
% for table in property_lists:
inline constexpr EnumName ${table.constant}_NAMES[] = {
% for number, name in table.names:
    {${cpp_number(number)}, "${name}"},
% endfor
};

% if table.values:
inline constexpr PropertyNames ${table.constant}_VALUES[] = {
% for value in table.values:
<%
    flags = 'true' if value.flags else 'false'
    is_list = 'true' if value.list_end else 'false'
    list_end = cpp_number(value.list_end[0]) if value.list_end else '0'
    list_end_name = f'"{value.list_end[1]}"' if value.list_end else 'nullptr'
%>\
    {${cpp_number(value.number)}, ${value.names or '{}'}, ${flags}, ${is_list}, ${list_end}, \
${list_end_name}},
% endfor
};

inline constexpr PropertyListNames ${table.constant}{${table.constant}_NAMES, \
${table.constant}_VALUES};
% else:
inline constexpr PropertyListNames ${table.constant}{${table.constant}_NAMES, {}};
% endif

% endfor
% for table in info_results:
inline constexpr InfoResultNames ${table.constant}[] = {
% for result in table.results:
<%
    property_list = '&' + result.property_list if result.property_list else 'nullptr'
    signed = ('false' if result.kind == 'ImageFormat' else
              f'std::is_signed_v<{result.element_type}>')
%>\
    {${cpp_number(result.number)}, InfoResultKind::${result.kind}, ${result.names or '{}'}, \
${property_list}, sizeof(${result.element_type}), ${signed}},
% endfor
};

% endfor
} // namespace gits::opencl

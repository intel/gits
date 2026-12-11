// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "command.h"
#include "fastOStream.h"
#include "printArguments.h"

#include <mutex>
#include <span>
#include <string_view>

namespace gits::opencl {

// Prints one command as a line of a trace: its key, the thread that made the call, its
// name, its arguments and its return value. Holds the lock of the trace files while it
// exists.
class CommandPrinter {
public:
  CommandPrinter(FastOStream& stream, std::mutex& mutex, const Command& command, const char* name);

  template <typename T>
  void Add(const T& value) {
    Separate();
    PrintArgument(m_Stream, value);
  }

  // For the value of a pointer, which has the type of a number.
  void AddPointer(const PointerArgument& value) {
    Separate();
    PrintPointer(m_Stream, value.Value);
  }

  void AddText(std::string_view text) {
    Separate();
    PrintText(m_Stream, text);
  }

  void AddNumber(uint64_t value) {
    Separate();
    PrintNumber(m_Stream, value);
  }

  // For a value the registry names, and for the error codes a command writes.
  template <typename T>
  void AddEnum(const Argument<T>& value, std::span<const EnumName> names) {
    Separate();
    PrintEnum(m_Stream, value.Value, names);
  }

  template <typename T>
  void AddEnum(const ArrayArgument<T>& value, std::span<const EnumName> names) {
    Separate();
    if (!value.HasValue) {
      m_Stream << "nullptr";
      return;
    }
    PrintList(m_Stream, value.Data.size(),
              [&](size_t index) { PrintEnum(m_Stream, value.Data[index], names); });
  }

  template <typename T>
  void AddFlags(const Argument<T>& value, std::span<const EnumName> names) {
    Separate();
    PrintFlags(m_Stream, value.Value, names);
  }

  template <typename T>
  void AddFlags(const ArrayArgument<T>& value, std::span<const EnumName> names) {
    Separate();
    if (!value.HasValue) {
      m_Stream << "nullptr";
      return;
    }
    PrintList(m_Stream, value.Data.size(),
              [&](size_t index) { PrintFlags(m_Stream, value.Data[index], names); });
  }

  // For a property list, whose properties and some of whose values have names.
  template <typename T>
  void AddProperties(const T& value, const PropertyListNames& names) {
    Separate();
    PrintProperties(m_Stream, value, names);
  }

  // For the value of an information query, the property of which is `param`.
  template <typename T>
  void AddInfo(const InfoQueryArgument& value,
               const Argument<T>& param,
               std::span<const InfoResultNames> results) {
    Separate();
    PrintInfo(m_Stream, value, static_cast<int64_t>(param.Value), results);
  }

  // For an argument `print` prints to the stream it is given.
  template <typename Print>
  void AddPrinted(Print print) {
    Separate();
    print(m_Stream);
  }

  template <typename T>
  void Result(const T& value) {
    m_Stream << ") = ";
    PrintArgument(m_Stream, value);
    m_HasResult = true;
  }

  template <typename T>
  void ResultEnum(const Argument<T>& value, std::span<const EnumName> names) {
    m_Stream << ") = ";
    PrintEnum(m_Stream, value.Value, names);
    m_HasResult = true;
  }

  void ResultPointer(const PointerArgument& value) {
    m_Stream << ") = ";
    PrintPointer(m_Stream, value.Value);
    m_HasResult = true;
  }

  void Finish(bool flush);

private:
  void Separate() {
    if (m_HasArgument) {
      m_Stream << ", ";
    }
    m_HasArgument = true;
  }

  FastOStream& m_Stream;
  std::unique_lock<std::mutex> m_Lock;
  bool m_HasArgument{};
  bool m_HasResult{};
};

} // namespace gits::opencl

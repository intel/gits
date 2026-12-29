// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandRunnerBase.h"

#include "argumentCoders.h"

#include <exception>
#include <limits>
#include <stdexcept>

namespace gits::levelzero {

void CommandRunnerBase::DecodeCommand() {
  try {
    DecodeCursor data(m_Data, m_DataSize);
    DecodeFrom(data);
  } catch (const std::exception& error) {
    m_DecodeError = error.what();
    if (m_DecodeError.empty()) {
      m_DecodeError = "unknown error";
    }
    if (m_DecodeError.back() != '.') {
      m_DecodeError += '.';
    }
  }
}

void CommandRunnerBase::CheckDecoded() const {
  if (!m_DecodeError.empty()) {
    throw std::runtime_error(std::string("The stream is damaged or was recorded by another "
                                         "version of GITS. The command ") +
                             m_Name + " cannot be decoded: " + m_DecodeError);
  }
  s_CurrentData = {m_Data, m_DataSize};
}

void CommandRunnerBase::ThrowNotReplayed() const {
  throw std::runtime_error(std::string("GITS can't execute the Level Zero command ") + m_Name +
                           " yet. To decode the stream without a Level Zero driver, set "
                           "Common.Player.Execute to false.");
}

uint64_t CommandRunnerBase::WaitTimeout(ze_result_t recorded, uint64_t timeout) {
  if (recorded == ZE_RESULT_SUCCESS) {
    return std::numeric_limits<uint64_t>::max();
  }
  if (recorded == ZE_RESULT_NOT_READY) {
    return 0;
  }
  return timeout;
}

} // namespace gits::levelzero

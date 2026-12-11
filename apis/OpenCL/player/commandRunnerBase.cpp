// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandRunnerBase.h"

#include "playerManager.h"

#include <exception>
#include <stdexcept>

namespace gits::opencl {

void CommandRunnerBase::DecodeCommand() {
  try {
    DecodeFrom(m_Data);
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
  PlayerManager::Get().GetBlockingCallService().LaunchDeferred(ReturnedCall());
  if (!m_DecodeError.empty()) {
    throw std::runtime_error(std::string("The stream is damaged or was recorded by another "
                                         "version of GITS. The command ") +
                             m_Name + " cannot be decoded: " + m_DecodeError);
  }
}

void CommandRunnerBase::ThrowNotReplayed() const {
  throw std::runtime_error(std::string("GITS can't execute the OpenCL command ") + m_Name +
                           " yet. To decode the stream without an OpenCL driver, set "
                           "Common.Player.Execute to false.");
}

} // namespace gits::opencl

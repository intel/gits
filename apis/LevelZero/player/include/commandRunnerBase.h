// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandRunner.h"
#include "zeTypes.h"

#include <cstdint>
#include <string>
#include <utility>

namespace gits::levelzero {

class DecodeCursor;

// Base of the runners of the Level Zero commands. The stream reader has the commands
// decoded by threads of its own, ahead of the thread that runs them, and an exception
// cannot be reported from there. A runner therefore keeps what a decoder refused its
// command for (see argumentCoders.h) and reports it when the command is run.
class CommandRunnerBase : public stream::CommandRunner {
public:
  // The bytes of the command that runs, for a layer that writes it to another stream.
  static std::pair<const char*, uint64_t> CurrentData() {
    return s_CurrentData;
  }

protected:
  explicit CommandRunnerBase(const char* name) : m_Name(name) {}

  // Decodes the command from `data`, the bytes the stream holds of it.
  virtual void DecodeFrom(DecodeCursor& data) = 0;

  // Throws if the command was not decoded. Run() calls it first.
  void CheckDecoded() const;

  // For a command the player cannot give to a driver yet (see NOT_REPLAYED_COMMANDS in
  // codegen/generator_player.py).
  [[noreturn]] void ThrowNotReplayed() const;

  // The timeout of a wait that returned `recorded` when the stream was recorded with the
  // timeout `timeout`: none for one that succeeded, as the work may take longer in the
  // replay, and 0 for one that returned ZE_RESULT_NOT_READY, which queries once.
  static uint64_t WaitTimeout(ze_result_t recorded, uint64_t timeout);

private:
  void DecodeCommand() final;

  static inline std::pair<const char*, uint64_t> s_CurrentData{};

  const char* m_Name;
  std::string m_DecodeError;
};

} // namespace gits::levelzero

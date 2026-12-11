// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <cstdint>

namespace gits {
namespace stream {

class CommandRunner {
public:
  virtual ~CommandRunner() {}

  // `size` is the number of bytes the stream holds of the command, 0 where the reader does not
  // know it.
  void DecodeData(char* data, uint64_t size = 0) {
    m_Data = data;
    m_DataSize = size;
    DecodeCommand();
  }
  virtual void Run() = 0;

protected:
  virtual void DecodeCommand() {}

protected:
  char* m_Data{};
  uint64_t m_DataSize{};
};

} // namespace stream
} // namespace gits

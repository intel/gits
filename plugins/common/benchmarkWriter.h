// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "messageBus.h"

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>

namespace gits {

// Writes the benchmark file of one API. The benchmark plugins of the APIs in one process share
// their files through the message bus:
// - The tables of frames have the same rows, as the player counts the frames of the stream, so a
//   file is written once: a writer does not write a file that the writer of another API wrote
//   earlier in the process with at least as many frames, so a writer without frames does not
//   replace one with frames.
// - A table of launches has other columns and numbers the launches of its API only, so it goes
//   to `<stem>_<api><extension>` when a writer of another API in the process, of frames or of
//   launches, writes the same file. A file left by an earlier process is still overwritten.
class BenchmarkWriter {
public:
  using Table = BenchmarkFileMessage::Table;

  // `path` is the file the plugin writes, as configured.
  BenchmarkWriter(std::string api, Table table, std::string path, MessageBus& msgBus);
  ~BenchmarkWriter();
  BenchmarkWriter(const BenchmarkWriter&) = delete;
  BenchmarkWriter& operator=(const BenchmarkWriter&) = delete;

  // Writes `csv`, a header and `rows` rows, and returns the file that holds the table, which the
  // writer of another API may have written. Returns an empty string if the file cannot be
  // written, which it logs.
  std::string Write(const std::string& csv, size_t rows);

private:
  void Received(const MessagePtr& message);
  void Publish(BenchmarkFileMessage::Event event, const std::string& path, size_t rows);

  const std::string m_Api;
  const Table m_Table;
  const std::string m_Path;
  const std::string m_NormalizedPath;
  MessageBus& m_MsgBus;
  unsigned m_SubscriptionId{};
  std::mutex m_Mutex;
  // The files the writers of other APIs write, by table and normalized path.
  std::set<std::pair<Table, std::string>> m_FilesOfOtherApis;
  // By normalized path: the API that wrote the most frames there, and how many.
  std::map<std::string, std::pair<std::string, size_t>> m_FramesWrittenByOtherApis;
};

} // namespace gits

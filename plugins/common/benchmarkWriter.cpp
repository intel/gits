// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "benchmarkWriter.h"

#include "log.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <system_error>

namespace gits {

namespace {

std::string NormalizedPath(const std::string& path) {
  return std::filesystem::absolute(path).lexically_normal().string();
}

} // namespace

BenchmarkWriter::BenchmarkWriter(std::string api, Table table, std::string path, MessageBus& msgBus)
    : m_Api(std::move(api)),
      m_Table(table),
      m_Path(std::move(path)),
      m_NormalizedPath(NormalizedPath(m_Path)),
      m_MsgBus(msgBus) {
  m_SubscriptionId =
      m_MsgBus.subscribe({PUBLISHER_PLUGIN, TOPIC_BENCHMARK_FILE},
                         [this](Topic, const MessagePtr& message) { Received(message); });
  Publish(BenchmarkFileMessage::Event::Created, m_NormalizedPath, 0);
}

BenchmarkWriter::~BenchmarkWriter() {
  m_MsgBus.unsubscribe(m_SubscriptionId);
}

void BenchmarkWriter::Received(const MessagePtr& message) {
  const auto file = std::dynamic_pointer_cast<BenchmarkFileMessage>(message);
  if (!file || file->getApi() == m_Api) {
    return;
  }
  {
    const std::lock_guard<std::mutex> lock(m_Mutex);
    if (file->getEvent() != BenchmarkFileMessage::Event::Written) {
      m_FilesOfOtherApis.emplace(file->getTable(), file->getPath());
    } else if (file->getTable() == Table::Frames) {
      auto [written, added] =
          m_FramesWrittenByOtherApis.try_emplace(file->getPath(), file->getApi(), file->getRows());
      if (!added && written->second.second < file->getRows()) {
        written->second = {file->getApi(), file->getRows()};
      }
    }
  }
  if (file->getEvent() == BenchmarkFileMessage::Event::Created) {
    Publish(BenchmarkFileMessage::Event::Existing, m_NormalizedPath, 0);
  }
}

void BenchmarkWriter::Publish(BenchmarkFileMessage::Event event,
                              const std::string& path,
                              size_t rows) {
  m_MsgBus.publish({PUBLISHER_PLUGIN, TOPIC_BENCHMARK_FILE},
                   std::make_shared<BenchmarkFileMessage>(event, m_Api, m_Table, path, rows));
}

std::string BenchmarkWriter::Write(const std::string& csv, size_t rows) {
  std::filesystem::path path(m_Path);
  std::string normalizedPath = m_NormalizedPath;
  {
    const std::lock_guard<std::mutex> lock(m_Mutex);
    if (m_Table == Table::Launches &&
        (m_FilesOfOtherApis.contains({Table::Frames, normalizedPath}) ||
         m_FilesOfOtherApis.contains({Table::Launches, normalizedPath}))) {
      path.replace_filename(path.stem().string() + "_" + m_Api + path.extension().string());
      normalizedPath = NormalizedPath(path.string());
    }
    if (m_Table == Table::Frames) {
      const auto written = m_FramesWrittenByOtherApis.find(normalizedPath);
      if (written != m_FramesWrittenByOtherApis.end() && written->second.second >= rows) {
        LOG_INFO << "Benchmark: the " << written->second.first << " Benchmark plugin wrote the "
                 << written->second.second << " frames of the stream to " << m_Path << " already";
        return m_Path;
      }
    }
  }
  // The recorder creates the dump directory only when it records a stream.
  if (path.has_parent_path()) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
  }
  std::ofstream stream(path);
  if (!stream.good()) {
    LOG_ERROR << "Benchmark - failed to create file: " << path.string();
    return {};
  }
  stream << csv;
  stream.close();
  Publish(BenchmarkFileMessage::Event::Written, normalizedPath, rows);
  return path.string();
}

} // namespace gits

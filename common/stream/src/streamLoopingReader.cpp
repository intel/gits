// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "streamLoopingReader.h"
#include "streamHeader.h"
#include "commandId.h"
#include "messageBus.h"
#include "log.h"

#include <cstdlib>

namespace gits {
namespace stream {

namespace {

void RunUntilClosed(const std::vector<std::unique_ptr<CommandRunner>>& runners,
                    const std::atomic<bool>& closed) {
  for (const auto& runner : runners) {
    if (closed) {
      return;
    }
    runner->Run();
  }
}

} // namespace

StreamLoopingReader::StreamLoopingReader(std::vector<CommandFactory*>& commandFactories,
                                         std::istream& stream,
                                         const FrameLoopRange& range,
                                         unsigned iterations)
    : m_CommandFactories(commandFactories),
      m_Stream(stream),
      m_Range(range),
      m_Iterations(iterations) {
  CompressionType compressionType = StreamHeader::Get().GetCompressionType();
  if (compressionType == CompressionType::ZSTD) {
    m_Decompressor.reset(new ZSTDStreamDecompressor());
  } else {
    m_Decompressor.reset(new LZ4StreamDecompressor());
  }
}

StreamLoopingReader::~StreamLoopingReader() {
  StopReading();
}

void StreamLoopingReader::Close() {
  m_Closed = true;
}

void StreamLoopingReader::Run() {
  if (m_Iterations) {
    LOG_INFO << "Frame loop: frames " << m_Range.StartFrame << "-" << m_Range.EndFrame
             << " are played " << m_Iterations << " time(s), then playback continues";
  } else {
    LOG_INFO << "Frame loop: frames " << m_Range.StartFrame << "-" << m_Range.EndFrame
             << " repeat until playback stops";
  }

  m_ReadingThread = std::thread(&StreamLoopingReader::ReadBlocks, this);
  Block block;
  uint64_t offset = 0;
  while (!m_Closed && !m_LoopRangeRead && GetNextBlock(block)) {
    offset = ProcessBlock(block);
  }
  if (m_Closed) {
    return;
  }
  if (!m_LoopRangeRead) {
    LOG_ERROR << "Frame loop: the stream ends at frame " << m_FrameCount
              << ", before the end of the loop range " << m_Range.StartFrame << "-"
              << m_Range.EndFrame << ". Choose a range within the stream.";
    exit(EXIT_FAILURE);
  }
  if (m_StateRestoreEndFrame >= m_Range.StartFrame) {
    LOG_ERROR << "Frame loop: the loop range must start after the state restore, which ends in "
                 "frame "
              << m_StateRestoreEndFrame << ". Choose a range starting at frame "
              << m_StateRestoreEndFrame + 1 << " or later.";
    exit(EXIT_FAILURE);
  }
  if (!m_Iterations) {
    // The rest of the stream is not needed.
    block = {};
    StopReading();
  }

  RunLoop();
  if (m_Closed || !m_Iterations) {
    return;
  }

  // The rest of the stream, starting with the rest of the block holding the end of the range.
  m_LoopDone = true;
  m_LoopCommands = {};
  m_LoopData = {};
  ProcessBlock(block, offset);
  while (!m_Closed && GetNextBlock(block)) {
    ProcessBlock(block);
  }
}

void StreamLoopingReader::RunLoop() {
  unsigned iteration = 1;
  LOG_INFO << "Frame loop: iteration " << iteration;
  PublishLoopMessage(TOPIC_FRAME_LOOP_BEGIN, iteration);
  RunLoopIteration();
  while (!m_Closed && (!m_Iterations || iteration < m_Iterations)) {
    ++iteration;
    LOG_INFO << "Frame loop: iteration " << iteration;
    auto message = PublishLoopMessage(TOPIC_FRAME_LOOP_REWIND, iteration);
    RunCommands(message->CommandsToRun);
    RunLoopIteration();
  }
  PublishLoopMessage(TOPIC_FRAME_LOOP_END, iteration);
}

void StreamLoopingReader::ReadBlocks() {
  while (true) {
    {
      std::unique_lock<std::mutex> lock(m_Mutex);
      m_Condition.wait(lock,
                       [this] { return m_StopReading || m_Blocks.size() < MAX_BLOCKS_AHEAD; });
      if (m_StopReading) {
        break;
      }
    }

    uint64_t compressedSize{};
    uint64_t uncompressedSize{};
    m_Stream.read(reinterpret_cast<char*>(&compressedSize), sizeof(compressedSize));
    if (!m_Stream) {
      break;
    }
    m_Stream.read(reinterpret_cast<char*>(&uncompressedSize), sizeof(uncompressedSize));
    std::unique_ptr<char[]> compressedData(new char[compressedSize]);
    m_Stream.read(compressedData.get(), compressedSize);
    if (!m_Stream) {
      LOG_ERROR << "Frame loop: the stream is truncated";
      std::quick_exit(EXIT_FAILURE);
    }

    std::future<Block> block =
        std::async(std::launch::async, &StreamLoopingReader::DecompressBlock, this,
                   std::move(compressedData), compressedSize, uncompressedSize);
    std::unique_lock<std::mutex> lock(m_Mutex);
    m_Blocks.push_back(std::move(block));
    m_Condition.notify_all();
  }

  std::unique_lock<std::mutex> lock(m_Mutex);
  m_ReadFinished = true;
  m_Condition.notify_all();
}

StreamLoopingReader::Block StreamLoopingReader::DecompressBlock(
    std::unique_ptr<char[]> compressedData, uint64_t compressedSize, uint64_t uncompressedSize) {
  Block block;
  block.Data.reset(new char[uncompressedSize]);
  block.Size = uncompressedSize;
  int size = m_Decompressor->Decompress(compressedData.get(), block.Data.get(), compressedSize,
                                        uncompressedSize);
  if (size != static_cast<int>(uncompressedSize)) {
    LOG_ERROR << "Decompressed " << size << " instead of " << uncompressedSize << " for compressed "
              << compressedSize;
    std::quick_exit(EXIT_FAILURE);
  }
  return block;
}

bool StreamLoopingReader::GetNextBlock(Block& block) {
  std::future<Block> next;
  {
    std::unique_lock<std::mutex> lock(m_Mutex);
    m_Condition.wait(lock, [this] { return m_ReadFinished || !m_Blocks.empty(); });
    if (m_Blocks.empty()) {
      return false;
    }
    next = std::move(m_Blocks.front());
    m_Blocks.pop_front();
    m_Condition.notify_all();
  }
  block = next.get();
  return true;
}

void StreamLoopingReader::StopReading() {
  {
    std::unique_lock<std::mutex> lock(m_Mutex);
    m_StopReading = true;
    m_Condition.notify_all();
  }
  if (m_ReadingThread.joinable()) {
    m_ReadingThread.join();
  }
  // Waits for the decompressions still running.
  m_Blocks.clear();
}

uint64_t StreamLoopingReader::ProcessBlock(const Block& block, uint64_t offset) {
  // Runners of the frames before the loop range. As in StreamReader, a block is decoded before
  // any of its commands runs, and its runners are kept until all of them have run.
  std::vector<std::unique_ptr<CommandRunner>> runners;

  while (offset < block.Size && (m_LoopDone || !m_LoopRangeRead)) {
    unsigned id = *reinterpret_cast<unsigned*>(block.Data.get() + offset);
    offset += sizeof(id);
    uint64_t size = *reinterpret_cast<uint64_t*>(block.Data.get() + offset);
    offset += sizeof(size);

    const unsigned frame = m_FrameCount + 1;
    if (frame < m_Range.StartFrame || m_LoopDone) {
      for (CommandFactory* commandFactory : m_CommandFactories) {
        CommandRunner* runner = commandFactory->CreateCommand(id);
        if (runner) {
          runner->DecodeData(block.Data.get() + offset, size);
          runners.emplace_back(runner);
        }
      }
    } else {
      // Keep the alignment the data has in the block, so it decodes the same way.
      const uint64_t alignment = 16;
      uint64_t loopOffset = m_LoopData.size();
      loopOffset += (offset % alignment + alignment - loopOffset % alignment) % alignment;
      const size_t loopCommandCount = m_LoopCommands.size();
      for (CommandFactory* commandFactory : m_CommandFactories) {
        std::unique_ptr<CommandRunner> runner(commandFactory->CreateCommand(id));
        if (runner) {
          m_LoopCommands.push_back({commandFactory, id, loopOffset});
        }
      }
      if (m_LoopCommands.size() != loopCommandCount) {
        m_LoopData.resize(loopOffset);
        const char* data = block.Data.get() + offset;
        m_LoopData.insert(m_LoopData.end(), data, data + size);
      }
    }

    if (id == static_cast<unsigned>(CommonCommandId::ID_FRAME_END)) {
      ++m_FrameCount;
      if (m_FrameCount == m_Range.EndFrame && !m_LoopDone) {
        m_LoopRangeRead = true;
      }
    } else if (id == static_cast<unsigned>(CommonCommandId::ID_INIT_END)) {
      m_StateRestoreEndFrame = frame;
    }
    offset += size;
  }

  RunUntilClosed(runners, m_Closed);
  return offset;
}

void StreamLoopingReader::RunLoopIteration() {
  // The commands decode into pointers to this copy. It stays alive until the iteration is done.
  std::vector<char> data = m_LoopData;
  std::vector<std::unique_ptr<CommandRunner>> runners;
  runners.reserve(m_LoopCommands.size());
  for (const LoopCommand& command : m_LoopCommands) {
    CommandRunner* runner = command.Factory->CreateCommand(command.Id);
    runner->DecodeData(data.data() + command.Offset);
    runners.emplace_back(runner);
  }
  RunUntilClosed(runners, m_Closed);
}

void StreamLoopingReader::RunCommands(std::vector<FrameLoopMessage::Command>& commands) {
  // As for the stream, all the commands are decoded before the first one runs. They decode into
  // pointers to their data, which outlives the runners.
  std::vector<std::unique_ptr<CommandRunner>> runners;
  for (FrameLoopMessage::Command& command : commands) {
    for (CommandFactory* commandFactory : m_CommandFactories) {
      CommandRunner* runner = commandFactory->CreateCommand(command.Id);
      if (runner) {
        runner->DecodeData(command.Data.data());
        runners.emplace_back(runner);
      }
    }
  }
  RunUntilClosed(runners, m_Closed);
}

std::shared_ptr<FrameLoopMessage> StreamLoopingReader::PublishLoopMessage(unsigned topic,
                                                                          unsigned iteration) {
  auto message =
      std::make_shared<FrameLoopMessage>(m_Range.StartFrame, m_Range.EndFrame, iteration);
  MessageBus::get().publish({PUBLISHER_PLAYER, static_cast<TopicId>(topic)}, message);
  return message;
}

} // namespace stream
} // namespace gits

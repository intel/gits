// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "streamReader.h"
#include "commandFactory.h"
#include "streamCompressor.h"
#include "frameLoop.h"
#include "messageBus.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace gits {
namespace stream {

// Plays frames 1 to E, then frames S to E again until the range has been played the given number
// of times, then the rest of the stream. With 0 iterations, the range repeats until the reader is
// closed (the window is closed or Common.Player.ExitFrame is reached) and the frames after it are
// never played.
//
// The stream is read block by block. A reading thread reads ahead and decompresses blocks in
// parallel. Commands of the frames before the range run as soon as their block is decoded.
// Decoded commands point into the stream data and layers may patch their arguments in place, so
// a decoded command can run only once. The raw data of the range commands
// is kept instead, and the range is decoded again from a copy of it for every iteration.
//
// TOPIC_FRAME_LOOP_BEGIN is published before the first iteration, TOPIC_FRAME_LOOP_REWIND before
// each later one and TOPIC_FRAME_LOOP_END when the loop stops. API layers restore the state the
// range changed when they receive them. Messages are delivered synchronously, between commands.
// The commands the subscribers add to a REWIND message run after it is delivered, before the
// iteration.
class StreamLoopingReader : public BaseStreamReader {
public:
  StreamLoopingReader(std::vector<CommandFactory*>& commandFactories,
                      std::istream& stream,
                      const FrameLoopRange& range,
                      unsigned iterations);
  ~StreamLoopingReader() override;
  void Run() override;
  void Close() override;

private:
  struct LoopCommand {
    CommandFactory* Factory{};
    unsigned Id{};
    uint64_t Offset{}; // in m_LoopData
    uint64_t Size{};
  };

  struct Block {
    std::unique_ptr<char[]> Data;
    uint64_t Size{};
  };

  void ReadBlocks();
  Block DecompressBlock(std::unique_ptr<char[]> compressedData,
                        uint64_t compressedSize,
                        uint64_t uncompressedSize);
  bool GetNextBlock(Block& block);
  void StopReading();
  // Processes the block from the offset. Returns the offset where it stopped: the end of the
  // block, or the command after the frame end of the loop range.
  uint64_t ProcessBlock(const Block& block, uint64_t offset = 0);
  void RunLoop();
  void RunLoopIteration();
  void RunCommands(std::vector<FrameLoopMessage::Command>& commands);
  std::shared_ptr<FrameLoopMessage> PublishLoopMessage(unsigned topic, unsigned iteration);

private:
  std::vector<CommandFactory*>& m_CommandFactories;
  std::istream& m_Stream;
  FrameLoopRange m_Range;
  unsigned m_Iterations{};
  std::atomic<bool> m_Closed{};
  std::unique_ptr<StreamDecompressor> m_Decompressor;

  // Blocks read ahead and being decompressed, in stream order.
  static const size_t MAX_BLOCKS_AHEAD{8};
  std::thread m_ReadingThread;
  std::mutex m_Mutex;
  std::condition_variable m_Condition;
  std::deque<std::future<Block>> m_Blocks;
  bool m_ReadFinished{};
  bool m_StopReading{};

  // Raw data of the commands in the loop range.
  std::vector<LoopCommand> m_LoopCommands;
  std::vector<char> m_LoopData;

  unsigned m_FrameCount{};           // frame ends decoded so far
  unsigned m_StateRestoreEndFrame{}; // frame holding the end of the state restore, 0 if none
  bool m_LoopRangeRead{};
  // Set once the loop is done; the commands after it then run as they are read.
  bool m_LoopDone{};
};

} // namespace stream
} // namespace gits

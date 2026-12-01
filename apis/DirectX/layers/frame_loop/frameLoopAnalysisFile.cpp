// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "frameLoopAnalysisFile.h"
#include "frameLoop.h"
#include "configurator.h"
#include "log.h"

#include <charconv>
#include <cstdlib>
#include <sstream>
#include <system_error>

namespace gits {
namespace DirectX {

namespace {

const char* const g_FormatName = "gits_frame_loop_analysis";
const unsigned g_FormatVersion = 1;

struct StreamIdentity {
  std::string Name;
  uintmax_t Size{};
};

StreamIdentity GetStreamIdentity() {
  const std::filesystem::path& streamPath = Configurator::Get().common.player.streamPath;
  std::error_code ec;
  uintmax_t size = std::filesystem::file_size(streamPath, ec);
  if (ec) {
    LOG_ERROR << "Frame loop: cannot get the size of the stream " << streamPath.string();
    exit(EXIT_FAILURE);
  }
  return {streamPath.filename().string(), size};
}

template <typename T>
bool ParseNumber(const std::string& text, T& value) {
  if (text.empty() || text[0] < '0' || text[0] > '9') {
    return false;
  }
  auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  return ec == std::errc() && ptr == text.data() + text.size();
}

// Reads the next line without its line ending.
bool ReadLine(std::ifstream& file, std::string& line, unsigned& lineNumber) {
  if (!std::getline(file, line)) {
    return false;
  }
  if (!line.empty() && line.back() == '\r') {
    line.pop_back();
  }
  ++lineNumber;
  return true;
}

std::vector<std::string> SplitWords(const std::string& text) {
  std::vector<std::string> words;
  std::istringstream stream(text);
  std::string word;
  while (stream >> word) {
    words.push_back(word);
  }
  return words;
}

[[noreturn]] void FailToRead(const std::filesystem::path& path,
                             unsigned lineNumber,
                             const std::string& reason) {
  LOG_ERROR << "Frame loop: " << path.string();
  if (lineNumber) {
    LOG_ERROR << "  line " << lineNumber << ": " << reason;
  } else {
    LOG_ERROR << "  " << reason;
  }
  LOG_ERROR << "  Delete the file and run again to analyze the stream again.";
  exit(EXIT_FAILURE);
}

} // namespace

FrameLoopAnalysisWriter::FrameLoopAnalysisWriter()
    : m_Path(stream::GetFrameLoopAnalysisPath()), m_TemporaryPath(m_Path.string() + ".tmp") {
  m_File.open(m_TemporaryPath, std::ios::out | std::ios::trunc);
  if (!m_File) {
    LOG_ERROR << "Frame loop: cannot create " << m_TemporaryPath.string()
              << ". The analysis is written next to the stream, so its folder must be writable.";
    exit(EXIT_FAILURE);
  }
}

void FrameLoopAnalysisWriter::Write(const FrameLoopAnalysis& analysis) {
  StreamIdentity stream = GetStreamIdentity();
  m_File << g_FormatName << " " << g_FormatVersion << "\n";
  m_File << "stream " << stream.Name << " " << stream.Size << "\n";
  m_File << "frames " << analysis.Frames.size() << "\n";
  for (size_t i = 0; i < analysis.Frames.size(); ++i) {
    const FrameLoopFrameInfo& frame = analysis.Frames[i];
    m_File << "frame " << i + 1 << "\n";
    m_File << "recorded_from " << frame.RecordedFrom << "\n";
    if (!frame.Written.empty()) {
      m_File << "written";
      for (ObjectKey key : frame.Written) {
        m_File << " " << key;
      }
      m_File << "\n";
    }
    for (const std::string& warning : frame.Warnings) {
      m_File << "warning " << warning << "\n";
    }
    for (const std::string& unsupported : frame.Unsupported) {
      m_File << "unsupported " << unsupported << "\n";
    }
  }
  m_File.close();
  if (!m_File) {
    LOG_ERROR << "Frame loop: cannot write " << m_TemporaryPath.string();
    exit(EXIT_FAILURE);
  }

  std::error_code ec;
  std::filesystem::rename(m_TemporaryPath, m_Path, ec);
  if (ec) {
    LOG_ERROR << "Frame loop: cannot rename " << m_TemporaryPath.string() << " to "
              << m_Path.string() << ": " << ec.message();
    exit(EXIT_FAILURE);
  }
}

FrameLoopAnalysis ReadFrameLoopAnalysis() {
  const std::filesystem::path path = stream::GetFrameLoopAnalysisPath();
  std::ifstream file(path);
  if (!file) {
    FailToRead(path, 0, "cannot open the file");
  }

  unsigned lineNumber = 0;
  std::string line;
  auto nextLine = [&]() {
    if (!ReadLine(file, line, lineNumber)) {
      FailToRead(path, lineNumber, "the file ends unexpectedly");
    }
    return SplitWords(line);
  };

  std::vector<std::string> words = nextLine();
  unsigned version{};
  if (words.size() != 2 || words[0] != g_FormatName || !ParseNumber(words[1], version)) {
    FailToRead(path, lineNumber, "not a frame loop analysis file");
  }
  if (version != g_FormatVersion) {
    FailToRead(path, lineNumber,
               "format version " + words[1] + " is not supported, expected " +
                   std::to_string(g_FormatVersion));
  }

  nextLine();
  StreamIdentity stream = GetStreamIdentity();
  {
    const std::string prefix = "stream ";
    size_t sizePos = line.rfind(' ');
    uintmax_t size{};
    if (line.compare(0, prefix.size(), prefix) != 0 || sizePos < prefix.size() ||
        !ParseNumber(line.substr(sizePos + 1), size)) {
      FailToRead(path, lineNumber, "expected 'stream <file name> <size>'");
    }
    std::string name = line.substr(prefix.size(), sizePos - prefix.size());
    if (name != stream.Name || size != stream.Size) {
      FailToRead(path, lineNumber,
                 "the file belongs to another stream (" + name + ", " + std::to_string(size) +
                     " bytes), not to the played stream (" + stream.Name + ", " +
                     std::to_string(stream.Size) + " bytes)");
    }
  }

  words = nextLine();
  size_t frameCount{};
  if (words.size() != 2 || words[0] != "frames" || !ParseNumber(words[1], frameCount)) {
    FailToRead(path, lineNumber, "expected 'frames <count>'");
  }

  FrameLoopAnalysis analysis;
  analysis.Frames.resize(frameCount);
  words.clear();
  if (frameCount) {
    words = nextLine();
  }
  for (size_t i = 0; i < frameCount; ++i) {
    unsigned frameNumber{};
    if (words.size() != 2 || words[0] != "frame" || !ParseNumber(words[1], frameNumber) ||
        frameNumber != i + 1) {
      FailToRead(path, lineNumber, "expected 'frame " + std::to_string(i + 1) + "'");
    }
    FrameLoopFrameInfo& frame = analysis.Frames[i];
    words = nextLine();
    if (words.size() != 2 || words[0] != "recorded_from" ||
        !ParseNumber(words[1], frame.RecordedFrom)) {
      FailToRead(path, lineNumber, "expected 'recorded_from <frame>'");
    }

    // Optional lines up to the next frame or the end of the file.
    while (true) {
      if (!ReadLine(file, line, lineNumber)) {
        words.clear();
        break;
      }
      words = SplitWords(line);
      if (words.empty()) {
        FailToRead(path, lineNumber, "empty line");
      }
      if (words[0] == "frame") {
        break;
      }
      if (words.size() < 2) {
        FailToRead(path, lineNumber, "'" + words[0] + "' needs at least one value");
      }
      if (words[0] == "written") {
        for (size_t j = 1; j < words.size(); ++j) {
          ObjectKey key{};
          if (!ParseNumber(words[j], key)) {
            FailToRead(path, lineNumber, "invalid object key '" + words[j] + "'");
          }
          frame.Written.insert(key);
        }
      } else if (words[0] == "warning" && words.size() == 2) {
        frame.Warnings.insert(words[1]);
      } else if (words[0] == "unsupported" && words.size() == 2) {
        frame.Unsupported.insert(words[1]);
      } else {
        FailToRead(path, lineNumber, "unexpected line '" + line + "'");
      }
    }
    if (i + 1 < frameCount && words.empty()) {
      FailToRead(path, lineNumber, "the file ends unexpectedly");
    }
  }
  if (!words.empty()) {
    FailToRead(path, lineNumber,
               "more frames than the " + std::to_string(frameCount) + " declared");
  }
  return analysis;
}

} // namespace DirectX
} // namespace gits

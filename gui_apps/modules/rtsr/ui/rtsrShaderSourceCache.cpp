// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "rtsr/ui/rtsrShaderSourceCache.h"
#include "rtsr/toolchain/rtsrShaderToolchain.h"
#include "rtsr/ui/rtsrEvents.h"
#include "rtsr/ui/rtsrLabels.h"
#include "baseContext.h"

#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gits::gui {

namespace {

using LB = RtsrLabels;

// How long the record of a shader's compilation may get on screen. Some
// shaders are compiled with pages of options, and the note stands above the
// text it is about.
constexpr size_t MAX_OPTIONS_TEXT = 600;

// 16 bytes a line: the offset, two groups of eight bytes and the printable
// characters among them, the layout most hex viewers use.
std::string HexDump(const std::vector<uint8_t>& bytes) {
  constexpr size_t BYTES_PER_LINE = 16;
  constexpr char DIGITS[] = "0123456789ABCDEF";
  std::string text;
  text.reserve((bytes.size() / BYTES_PER_LINE + 1) * 80);
  for (size_t line = 0; line < bytes.size(); line += BYTES_PER_LINE) {
    char offset[24];
    std::snprintf(offset, sizeof(offset), "%08zX  ", line);
    text += offset;
    for (size_t i = 0; i < BYTES_PER_LINE; ++i) {
      if (line + i < bytes.size()) {
        const uint8_t byte = bytes[line + i];
        text += DIGITS[byte >> 4];
        text += DIGITS[byte & 0x0F];
        text += ' ';
      } else {
        text += "   ";
      }
      if (i == BYTES_PER_LINE / 2 - 1) {
        text += ' ';
      }
    }
    text += " |";
    for (size_t i = 0; i < BYTES_PER_LINE && line + i < bytes.size(); ++i) {
      const uint8_t byte = bytes[line + i];
      text += byte >= 0x20 && byte < 0x7F ? static_cast<char>(byte) : '.';
    }
    text += "|\n";
  }
  return text;
}

// What a shader records of how it was compiled, as one piece of text of a
// bounded length.
std::string OptionsText(const std::vector<std::string>& options, rtsr::RTSR_BYTECODE_TYPE type) {
  // DXIL records the arguments of a command line. They follow each other as
  // they do there, one with a space in it in quotes. A SPIR-V module records
  // processing steps, which are phrases and are set apart.
  const bool arguments = type == rtsr::RTSR_BYTECODE_TYPE_DXIL;
  const std::string_view separator = arguments ? " " : "; ";
  std::string text;
  size_t shown = 0;
  for (const std::string& option : options) {
    const bool quoted = arguments && (option.empty() || option.find(' ') != std::string::npos);
    const size_t size = option.size() + (quoted ? 2 : 0);
    if (shown != 0 && text.size() + separator.size() + size > MAX_OPTIONS_TEXT) {
      break;
    }
    if (shown != 0) {
      text += separator;
    }
    text += quoted ? '"' + option + '"' : option;
    ++shown;
  }
  // The first one alone can be too long: DXC records the whole command line of
  // a SPIR-V module as one step.
  const bool cut = text.size() > MAX_OPTIONS_TEXT;
  if (cut) {
    size_t end = MAX_OPTIONS_TEXT;
    // Not inside a UTF-8 sequence.
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
      --end;
    }
    text.resize(end);
  }
  // What says how many are left out begins with the dots of a text cut short.
  if (shown < options.size()) {
    char more[64];
    std::snprintf(more, sizeof(more), LB::SOURCE_ORIGINAL_OPTIONS_MORE, options.size() - shown);
    if (!cut) {
      text += ' ';
    }
    text += more;
  } else if (cut) {
    text += "...";
  }
  return text;
}

// The text of the original view with its note: what the toolchain says of the
// text, then the files it is made of and what the shader records of how it was
// compiled.
rtsr::ShaderSource OriginalView(rtsr::OriginalSource original, rtsr::RTSR_BYTECODE_TYPE type) {
  rtsr::ShaderSource source = std::move(original.Source);
  // A source that could not be read says why, and nothing else.
  if (source.Text.empty()) {
    return source;
  }
  if (original.Files.size() > 1) {
    char files[96];
    std::snprintf(files, sizeof(files), LB::SOURCE_ORIGINAL_FILES, original.Files.size());
    source.Diagnostic += '\n';
    source.Diagnostic += files;
  } else if (!original.Files.empty() && !original.Files.front().empty()) {
    source.Diagnostic += '\n';
    source.Diagnostic += LB::SOURCE_ORIGINAL_FILE;
    source.Diagnostic += ' ' + original.Files.front();
  }
  if (!original.Options.empty()) {
    source.Diagnostic += '\n';
    source.Diagnostic += LB::SOURCE_ORIGINAL_OPTIONS;
    source.Diagnostic += ' ' + OptionsText(original.Options, type);
  }
  return source;
}

// Empty when the shader has no text of the view, which only the original
// source can be.
std::optional<rtsr::ShaderSource> SourceFor(RtsrShaderSourceCache::View view,
                                            const rtsr::SessionStore::ShaderBlob& blob,
                                            const std::filesystem::path& playerPath) {
  switch (view) {
  case RtsrShaderSourceCache::View::Disassembly:
    return rtsr::Disassemble(blob, playerPath);
  case RtsrShaderSourceCache::View::Reconstructed:
    return rtsr::Decompile(blob, playerPath);
  case RtsrShaderSourceCache::View::Hex:
    if (blob.Bytecode.empty()) {
      return rtsr::ShaderSource{rtsr::SourceKind::Disassembly, {}, "The shader bytecode is empty."};
    }
    return rtsr::ShaderSource{rtsr::SourceKind::Disassembly, HexDump(blob.Bytecode), {}};
  case RtsrShaderSourceCache::View::Original: {
    std::optional<rtsr::OriginalSource> original = rtsr::ReadOriginalSource(blob, playerPath);
    if (!original.has_value()) {
      return std::nullopt;
    }
    return OriginalView(std::move(*original), blob.BytecodeType);
  }
  }
  return rtsr::ShaderSource{rtsr::SourceKind::Disassembly, {}, "Unknown shader view."};
}

} // namespace

size_t RtsrShaderSourceCache::KeyHash::operator()(const Key& key) const {
  size_t hash = std::hash<rtsr::RTSR_HASH>{}(key.Hash);
  const auto combine = [&hash](size_t value) {
    hash ^= value + 0x9e3779b9u + (hash << 6u) + (hash >> 2u);
  };
  combine(std::hash<std::string>{}(key.EntrypointName));
  combine(static_cast<size_t>(key.View));
  return hash;
}

RtsrShaderSourceCache::RtsrShaderSourceCache(const rtsr::SessionStore& store)
    : m_Store(store), m_Worker([this] { Run(); }) {}

RtsrShaderSourceCache::~RtsrShaderSourceCache() {
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Stopping = true;
    m_Queue.clear();
  }
  m_Wake.notify_one();
  m_Worker.join();
}

RtsrShaderSourceCache::Entry RtsrShaderSourceCache::Request(rtsr::RTSR_HASH hash,
                                                            std::string_view entrypointName,
                                                            View view) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  Key key{hash, std::string(entrypointName), view};
  const auto existing = m_Entries.find(key);
  if (existing != m_Entries.end()) {
    return existing->second;
  }

  auto blob = m_Store.Shader(hash, entrypointName);
  if (!blob) {
    Entry entry{State::Failed, std::make_shared<const rtsr::ShaderSource>(rtsr::ShaderSource{
                                   rtsr::SourceKind::Disassembly,
                                   {},
                                   "The shader bytecode is no longer in this session."})};
    // Without the bytecode nothing says that the shader carried its source.
    if (view == View::Original) {
      entry = {State::Absent, nullptr};
    }
    m_Entries.emplace(std::move(key), entry);
    return entry;
  }

  m_Queue.push_back(Work{key, m_Generation, std::move(*blob),
                         BaseContext::GetBaseInstance().GetGITSPlayerPath()});
  m_Entries.emplace(std::move(key), Entry{});
  m_Wake.notify_one();
  return {};
}

void RtsrShaderSourceCache::Clear() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  ++m_Generation;
  m_Queue.clear();
  m_Entries.clear();
}

void RtsrShaderSourceCache::Run() {
  for (;;) {
    Work work;
    {
      std::unique_lock<std::mutex> lock(m_Mutex);
      m_Wake.wait(lock, [this] { return m_Stopping || !m_Queue.empty(); });
      if (m_Stopping) {
        return;
      }
      work = std::move(m_Queue.front());
      m_Queue.pop_front();
    }

    // No cache or store lock is held while third-party code runs.
    std::optional<rtsr::ShaderSource> source =
        SourceFor(work.Shader.View, work.Blob, work.PlayerPath);
    Entry entry{State::Absent, nullptr};
    if (source.has_value()) {
      entry.State = source->Text.empty() ? State::Failed : State::Ready;
      entry.Source = std::make_shared<const rtsr::ShaderSource>(std::move(*source));
    }
    {
      std::lock_guard<std::mutex> lock(m_Mutex);
      if (m_Stopping) {
        return;
      }
      if (work.Generation != m_Generation) {
        continue;
      }
      m_Entries.at(work.Shader) = std::move(entry);
    }

    // A late notification is harmless: it carries no result, and rendering
    // reads the current cache. Never call a widget from this worker.
    RtsrEvent event;
    event.EventType = RtsrEvent::Type::ShaderSourceReady;
    EventBus::GetInstance().publish<RtsrEvent>(event);
  }
}

} // namespace gits::gui

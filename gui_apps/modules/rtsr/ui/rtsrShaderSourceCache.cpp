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
#include "baseContext.h"

#include <cstdio>
#include <utility>

namespace gits::gui {

namespace {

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

rtsr::ShaderSource SourceFor(RtsrShaderSourceCache::View view,
                             const rtsr::SessionStore::ShaderBlob& blob,
                             const std::filesystem::path& playerPath) {
  switch (view) {
  case RtsrShaderSourceCache::View::Disassembly:
    return rtsr::Disassemble(blob, playerPath);
  case RtsrShaderSourceCache::View::Reconstructed:
    return rtsr::Decompile(blob, playerPath);
  case RtsrShaderSourceCache::View::Hex:
    if (blob.Bytecode.empty()) {
      return {rtsr::SourceKind::Disassembly, {}, "The shader bytecode is empty."};
    }
    return {rtsr::SourceKind::Disassembly, HexDump(blob.Bytecode), {}};
  }
  return {rtsr::SourceKind::Disassembly, {}, "Unknown shader view."};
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
    auto source = std::make_shared<const rtsr::ShaderSource>(
        SourceFor(work.Shader.View, work.Blob, work.PlayerPath));
    {
      std::lock_guard<std::mutex> lock(m_Mutex);
      if (m_Stopping) {
        return;
      }
      if (work.Generation != m_Generation) {
        continue;
      }
      m_Entries.at(work.Shader) =
          Entry{source->Text.empty() ? State::Failed : State::Ready, std::move(source)};
    }

    // A late notification is harmless: it carries no result, and rendering
    // reads the current cache. Never call a widget from this worker.
    RtsrEvent event;
    event.EventType = RtsrEvent::Type::ShaderSourceReady;
    EventBus::GetInstance().publish<RtsrEvent>(event);
  }
}

} // namespace gits::gui

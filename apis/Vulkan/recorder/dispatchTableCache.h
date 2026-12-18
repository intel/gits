// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <atomic>
#include <cstdint>

namespace gits {
namespace vulkan {

// The table of the dispatch key each thread looked up last, so that the calls of a thread on one
// device find their table without a lock or a map lookup. Each change of the tables gives the cache
// a new generation, unique in the process, which drops the tables all threads remember. Each
// thread remembers one table per table type for all caches of that type, so a cache must only hit
// the generations it gave out.
template <typename Table>
class DispatchTableCache {
public:
  DispatchTableCache() {
    Invalidate();
  }

  // Call while holding the exclusive lock of the tables, after changing the table of a dispatch key.
  // A table must never change once a key mapped to it, as a thread may still read a table it found
  // before.
  void Invalidate() {
    m_Generation.store(s_LastGeneration.fetch_add(1, std::memory_order_relaxed) + 1,
                       std::memory_order_release);
  }

  // The table this thread stored last, if it was stored for `dispatchKey` and no table changed
  // since. Otherwise null.
  Table* Find(void* dispatchKey) const {
    const Entry& entry = s_Entry;
    if (entry.DispatchKey == dispatchKey &&
        entry.Generation == m_Generation.load(std::memory_order_acquire)) {
      return entry.Value;
    }
    return nullptr;
  }

  // Call while holding a lock of the tables, with the table they hold for `dispatchKey`.
  void Store(void* dispatchKey, Table& table) {
    s_Entry = {m_Generation.load(std::memory_order_relaxed), dispatchKey, &table};
  }

private:
  struct Entry {
    uint64_t Generation{};
    void* DispatchKey{};
    Table* Value{};
  };

  // Generation 0 is never assigned, so the initial entry of a thread matches no cache.
  static inline std::atomic<uint64_t> s_LastGeneration{0};
  static inline thread_local Entry s_Entry{};
  alignas(64) std::atomic<uint64_t> m_Generation{};
};

} // namespace vulkan
} // namespace gits

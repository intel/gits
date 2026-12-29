// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "usmMemoryService.h"

#include <cstdint>
#include <map>
#include <set>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gits::levelzero {

// What the commands appended to a command list that is not immediate reach, as addresses,
// whether they access host or shared memory indirectly, and whether they reach the memory
// resident when the list is executed.
struct ListReach {
  std::unordered_set<uint64_t> Addresses;
  std::set<std::pair<uint64_t, uint64_t>> Ranges;
  bool IndirectHost{};
  bool IndirectShared{};
  bool Resident{};

  // `reach` is a Reach or a ListReach.
  template <typename ReachT>
  void Add(const ReachT& reach) {
    Addresses.insert(reach.Addresses.begin(), reach.Addresses.end());
    Ranges.insert(reach.Ranges.begin(), reach.Ranges.end());
    IndirectHost = IndirectHost || reach.IndirectHost;
    IndirectShared = IndirectShared || reach.IndirectShared;
    Resident = Resident || reach.Resident;
  }
  bool Empty() const {
    return Addresses.empty() && Ranges.empty() && !IndirectHost && !IndirectShared && !Resident;
  }
  void AddTo(Reach& reach) const {
    reach.Addresses.insert(reach.Addresses.end(), Addresses.begin(), Addresses.end());
    reach.Ranges.insert(reach.Ranges.end(), Ranges.begin(), Ranges.end());
    reach.IndirectHost = reach.IndirectHost || IndirectHost;
    reach.IndirectShared = reach.IndirectShared || IndirectShared;
    reach.Resident = reach.Resident || Resident;
  }
};

// What the commands appended to a command list that is not immediate may write, by the event
// they signal when they ended, so that a wait for the event tells that they ended (see
// UsmMemoryService::Waited). Events are identified by their addresses, 0 for no event.
class ListWrites {
public:
  // A command that writes `writes` and signals `event`. On a list that runs its commands in
  // order, the event ends after all commands before it as well.
  void Append(const Reach& writes, uint64_t event, bool inOrder) {
    if (event != 0 && !writes.Empty()) {
      m_EventWrites[event].Add(writes);
    } else {
      m_Unsignaled.Add(writes);
    }
    if (event != 0 && inOrder) {
      Barrier(event);
    }
  }

  // A barrier that signals `event`, if it is not 0, ends after all commands before it on the
  // list, so waiting for the event also tells that what they write ended: the unsignaled
  // writes move to it, and the events of the others are covered by it.
  void Barrier(uint64_t event) {
    if (event == 0) {
      return;
    }
    std::set<uint64_t> covered;
    for (const auto& [other, writes] : m_EventWrites) {
      covered.insert(other);
    }
    for (const auto& [other, events] : m_EventCovers) {
      covered.insert(other);
      covered.insert(events.begin(), events.end());
    }
    covered.erase(event);
    if (!covered.empty()) {
      m_EventCovers[event].insert(covered.begin(), covered.end());
    }
    if (!m_Unsignaled.Empty()) {
      m_EventWrites[event].Add(m_Unsignaled);
      m_Unsignaled = {};
    }
  }

  void AddTo(Reach& unsignaled,
             std::map<uint64_t, Reach>& eventWrites,
             UsmMemoryService::EventCovers& covers) const {
    m_Unsignaled.AddTo(unsignaled);
    for (const auto& [event, writes] : m_EventWrites) {
      writes.AddTo(eventWrites[event]);
    }
    for (const auto& [event, covered] : m_EventCovers) {
      covers[event].insert(covers[event].end(), covered.begin(), covered.end());
    }
  }

private:
  ListReach m_Unsignaled;
  std::map<uint64_t, ListReach> m_EventWrites;
  std::map<uint64_t, std::set<uint64_t>> m_EventCovers;
};

} // namespace gits::levelzero

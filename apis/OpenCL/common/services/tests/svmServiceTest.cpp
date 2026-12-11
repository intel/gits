// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "svmService.h"

#include <cstdint>
#include <cstring>
#include <iostream>

// Tests the translation of addresses in shared virtual memory without an OpenCL driver. The
// addresses are made up; the service never reads through them.

namespace gits::opencl {

namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

void* Address(uintptr_t address) {
  return reinterpret_cast<void*>(address);
}

void TestOffsets() {
  auto& svm = SvmService::Get();
  Check("no address is in memory before any was allocated", svm.Find(0x1000) == nullptr);
  svm.Allocated(0x1000, 0x100, Address(0x9000));
  svm.Allocated(0x2000, 0x10, Address(0x5000));
  Check("the start of the memory", svm.Find(0x1000) == Address(0x9000));
  Check("an address at an offset keeps the offset", svm.Find(0x1040) == Address(0x9040));
  Check("the last byte", svm.Find(0x10FF) == Address(0x90FF));
  Check("the address after the last byte is in no memory", svm.Find(0x1100) == nullptr);
  Check("an address before the first memory is in none", svm.Find(0x0FFF) == nullptr);
  Check("an address between two allocations is in none", svm.Find(0x1800) == nullptr);
  Check("an address in the later allocation", svm.Find(0x2008) == Address(0x5008));
  Check("the address after the last byte is at the end of the memory in the replay",
        svm.FindIncludingEnd(0x1100) == Address(0x9100));
  Check("an address in memory is found as it is", svm.FindIncludingEnd(0x10FF) == Address(0x90FF));
  Check("an address past the end is in no memory", svm.FindIncludingEnd(0x1101) == nullptr);
  svm.Allocated(0x2010, 0x10, Address(0x3000));
  Check("the end of memory that is the start of other memory is that start",
        svm.FindIncludingEnd(0x2010) == Address(0x3000));
  svm.Freed(0x2010);
  svm.Freed(0x1000);
  svm.Freed(0x2000);
}

// Another thread may get the address of freed memory from the driver before the free that
// released it is noted.
void TestFreeOfOneAllocation() {
  auto& svm = SvmService::Get();
  Check("no allocation starts at an address without memory", svm.AllocationAt(0x5000) == 0);
  svm.Allocated(0x5000, 0x100, Address(0x7000));
  const uint64_t first = svm.AllocationAt(0x5000);
  Check("an allocation has an identity", first != 0 && svm.AllocationAt(0x5040) == 0);
  svm.Allocated(0x5000, 0x10, Address(0x8000));
  const uint64_t second = svm.AllocationAt(0x5000);
  Check("a later allocation at the address has another identity", second != first);
  svm.Freed(0x5000, first);
  Check("the free of an earlier allocation keeps the later one",
        svm.Find(0x5008) == Address(0x8008));
  svm.Freed(0x5000, second);
  Check("the free of the allocation forgets it", svm.Find(0x5008) == nullptr);
}

void TestFree() {
  auto& svm = SvmService::Get();
  svm.Allocated(0x3000, 0x100, Address(0x7000));
  svm.Freed(0x3040);
  Check("freeing an address at which no memory starts changes nothing",
        svm.Find(0x3040) == Address(0x7040));
  svm.Freed(0x3000);
  Check("the memory that was freed is in none", svm.Find(0x3040) == nullptr);
  svm.Allocated(0x3000, 0x10, Address(0x8000));
  Check("a later allocation at the address of freed memory takes its place",
        svm.Find(0x3008) == Address(0x8008) && svm.Find(0x3040) == nullptr);
  svm.Freed(0x3000);
}

// The driver gave out the bytes of an allocation again, so the allocation was freed.
void TestAllocationOverEarlierOne() {
  auto& svm = SvmService::Get();
  svm.Allocated(0xB000, 0x100, Address(0x7000));
  svm.Allocated(0xB200, 0x100, Address(0x8000));
  svm.Allocated(0xB0C0, 0x180, Address(0x9000));
  Check("an allocation forgets the one whose end it takes",
        svm.Find(0xB000) == nullptr && svm.AllocationAt(0xB000) == 0);
  Check("an allocation forgets the one whose start it takes",
        svm.Find(0xB210) == Address(0x9150) && svm.AllocationAt(0xB200) == 0);
  svm.Allocated(0xB300, 0x10, Address(0xA000));
  Check("an allocation after the end of another keeps it",
        svm.Find(0xB0C0) == Address(0x9000) && svm.Find(0xB300) == Address(0xA000));
  svm.Freed(0xB0C0);
  svm.Freed(0xB300);
}

// The driver of the replay gave out memory of an allocation again, for an allocation at another
// address of the stream, before the free of the earlier one was seen.
void TestReplayedMemoryGivenOutAgain() {
  auto& svm = SvmService::Get();
  svm.Allocated(0x6000, 0x100, Address(0x20000));
  const uint64_t earlier = svm.AllocationAt(0x6000);
  svm.Allocated(0x6200, 0x100, Address(0x1FF00));
  svm.Allocated(0x6400, 0x100, Address(0x20100));
  svm.Allocated(0x8000, 0x80, Address(0x20000));
  Check("an allocation forgets the one whose memory in the replay it got",
        svm.Find(0x6010) == nullptr && svm.AllocationAt(0x6000) == 0 &&
            svm.Find(0x8010) == Address(0x20010));
  Check("the memory that adjoins it in the replay stays",
        svm.Find(0x6210) == Address(0x1FF10) && svm.Find(0x6410) == Address(0x20110));
  svm.Freed(0x6000, earlier);
  Check("the late free of the earlier allocation keeps the later one",
        svm.Find(0x8010) == Address(0x20010));
  svm.Allocated(0x9000, 0x80, Address(0x1FFC0));
  Check("an allocation forgets the ones whose end and start in the replay it takes",
        svm.Find(0x6210) == nullptr && svm.Find(0x8010) == nullptr &&
            svm.Find(0x9050) == Address(0x20010) && svm.Find(0x6410) == Address(0x20110));
  svm.Allocated(0xA000, 0, Address(0x20100));
  Check("an allocation of no bytes takes the byte at its address in the replay",
        svm.Find(0x6410) == nullptr && svm.AllocationAt(0xA000) != 0);
  svm.Allocated(0xA100, 0x10, Address(0x20100));
  Check("an allocation forgets one of no bytes at its address in the replay",
        svm.AllocationAt(0xA000) == 0 && svm.Find(0xA108) == Address(0x20108));
  svm.Freed(0x9000);
  svm.Freed(0xA100);
}

// The memory of the replay of an allocation that was freed or replaced takes no later
// allocation along.
void TestReplayedMemoryOfFreedAllocations() {
  auto& svm = SvmService::Get();
  svm.Allocated(0x1000, 0x100, Address(0x30000));
  svm.Freed(0x1000);
  svm.Allocated(0x1000, 0x100, Address(0x31000));
  svm.Allocated(0x2000, 0x100, Address(0x30000));
  Check("memory of the replay that was freed", svm.Find(0x1010) == Address(0x31010));
  svm.Allocated(0x1000, 0x10, Address(0x32000));
  svm.Allocated(0x3000, 0x100, Address(0x31000));
  Check("memory of the replay of an allocation that a later one at its address replaced",
        svm.Find(0x1008) == Address(0x32008) && svm.Find(0x2010) == Address(0x30010));
  svm.Freed(0x3000, svm.AllocationAt(0x3000));
  svm.Allocated(0x4000, 0x100, Address(0x31000));
  svm.Allocated(0x5000, 0x200, Address(0x2FF80));
  Check("memory of the replay of an allocation a queued free freed",
        svm.Find(0x2010) == nullptr && svm.Find(0x4010) == Address(0x31010) &&
            svm.Find(0x1008) == Address(0x32008) && svm.Find(0x5090) == Address(0x30010));
  svm.Freed(0x1000);
  svm.Freed(0x4000);
  svm.Freed(0x5000);
}

// What a driver was given for clSetEventCallback.
struct EventCallback {
  void(CL_CALLBACK* Function)(cl_event, cl_int, void*){};
  void* UserData{};
};

// A queued free forgets the memory when it completed, and only the allocations it freed.
void TestQueuedFree() {
  auto& svm = SvmService::Get();
  svm.Allocated(0xC000, 0x100, Address(0x7000));
  svm.Allocated(0xD000, 0x100, Address(0x8000));
  EventCallback callback;
  const auto setEventCallback = [&](cl_event, cl_int type, auto function, void* userData) {
    callback = {function, userData};
    return type == CL_COMPLETE ? CL_SUCCESS : CL_INVALID_VALUE;
  };
  const auto event = reinterpret_cast<cl_event>(0x10);
  svm.FreedWhenComplete(setEventCallback, event,
                        {{0xC000, svm.AllocationAt(0xC000)}, {0xD000, svm.AllocationAt(0xD000)}});
  Check("memory a queued free frees is there until it completed",
        svm.Find(0xC010) == Address(0x7010) && svm.Find(0xD010) == Address(0x8010));
  svm.Allocated(0xD000, 0x10, Address(0x9000));
  callback.Function(event, CL_COMPLETE, callback.UserData);
  Check("a completed queued free forgets the memory", svm.Find(0xC010) == nullptr);
  Check("a completed queued free keeps a later allocation at an address it freed",
        svm.Find(0xD008) == Address(0x9008));
  svm.Freed(0xD000);
  svm.Allocated(0xC000, 0x100, Address(0x7000));
  svm.FreedWhenComplete(setEventCallback, event, {{0xC000, svm.AllocationAt(0xC000)}});
  callback.Function(event, CL_INVALID_EVENT_WAIT_LIST, callback.UserData);
  Check("a queued free that ended with an error keeps the memory",
        svm.Find(0xC010) == Address(0x7010));
  // Without an event, or if the driver refuses the callback, nothing tells when the free
  // completes: the memory is known until a later allocation replaces it.
  svm.FreedWhenComplete(setEventCallback, nullptr, {{0xC000, svm.AllocationAt(0xC000)}});
  Check("a queued free without an event keeps the memory", svm.Find(0xC010) == Address(0x7010));
  const auto refuse = [](cl_event, cl_int, auto, void*) { return CL_INVALID_EVENT; };
  svm.FreedWhenComplete(refuse, event, {{0xC000, svm.AllocationAt(0xC000)}});
  Check("a queued free whose callback is refused keeps the memory",
        svm.Find(0xC010) == Address(0x7010));
  svm.Allocated(0xC000, 0x80, Address(0x9000));
  Check("a later allocation at the address replaces it", svm.Find(0xC010) == Address(0x9010));
  svm.Freed(0xC000);
}

void TestTranslateAddresses() {
  auto& svm = SvmService::Get();
  svm.Allocated(0x4000, 0x100, Address(0x6000));
  svm.Allocated(0xA000, 0x10, Address(0xA000));
  // An address at an offset, a number, an address at the replayed address, the end, and the
  // address after it.
  const uint64_t words[] = {0x4040, 7, 0xA008, 0x4100, 0x4101};
  uint8_t data[sizeof(words) + 4]{};
  std::memcpy(data, words, sizeof(words));
  Check("bytes written to memory of the host stay",
        svm.TranslateAddresses(data, sizeof(words), Address(0x1000)) == 0);
  Check("an address in memory of the stream gets the address in the replay",
        svm.TranslateAddresses(data, sizeof(words), Address(0x6000)) == 2);
  uint64_t translated[5]{};
  std::memcpy(translated, data, sizeof(translated));
  Check("the addresses keep their offsets, also the end, the other words stay",
        translated[0] == 0x6040 && translated[1] == 7 && translated[2] == 0xA008 &&
            translated[3] == 0x6100 && translated[4] == 0x4101);
  // Written four bytes into the memory, the words start four bytes into the data.
  uint8_t shifted[sizeof(words) + 4]{};
  std::memcpy(shifted + 4, words, sizeof(words));
  Check("words are aligned at the destination",
        svm.TranslateAddresses(shifted, sizeof(shifted), Address(0x6004)) == 2);
  uint64_t first{};
  std::memcpy(&first, shifted + 4, sizeof(first));
  Check("the word aligned at the destination is translated", first == 0x6040);
  uint64_t last = 0x4040;
  Check("bytes written to the memory that starts last in the replay are translated",
        svm.TranslateAddresses(reinterpret_cast<uint8_t*>(&last), sizeof(last), Address(0xA008)) ==
                1 &&
            last == 0x6040);
  svm.Freed(0x4000);
  svm.Freed(0xA000);
}

// A value, such as that of a kernel argument, is translated as data written to memory is, with
// its words aligned from its start.
void TestTranslateValueAddresses() {
  auto& svm = SvmService::Get();
  const uint64_t words[] = {0x4040, 7, 0x4100, 0x4101};
  uint8_t data[sizeof(words) + 4]{};
  std::memcpy(data, words, sizeof(words));
  Check("nothing changes without memory", svm.TranslateValueAddresses(data, sizeof(data)) == 0 &&
                                              std::memcmp(data, words, sizeof(words)) == 0);
  svm.Allocated(0x4000, 0x100, Address(0x6000));
  Check("the words of a value are translated wherever the value is",
        svm.TranslateValueAddresses(data, sizeof(data)) == 2);
  uint64_t translated[4]{};
  std::memcpy(translated, data, sizeof(translated));
  Check("an address keeps its offset, also the end, the other words stay",
        translated[0] == 0x6040 && translated[1] == 7 && translated[2] == 0x6100 &&
            translated[3] == 0x4101);
  uint8_t shifted[sizeof(uint64_t) + 4]{};
  const uint64_t address = 0x4040;
  std::memcpy(shifted + 4, &address, sizeof(address));
  Check("a word that is not aligned from the start of the value stays",
        svm.TranslateValueAddresses(shifted, sizeof(shifted)) == 0);
  uint64_t number = 0x4010;
  Check("a number with the bytes of an address is taken for one",
        svm.TranslateValueAddresses(reinterpret_cast<uint8_t*>(&number), sizeof(number)) == 1 &&
            number == 0x6010);
  uint32_t narrow = 0x4010;
  Check("a value narrower than an address stays",
        svm.TranslateValueAddresses(reinterpret_cast<uint8_t*>(&narrow), sizeof(narrow)) == 0 &&
            narrow == 0x4010);
  svm.Allocated(0x4100, 0x10, Address(0x9000));
  uint64_t end = 0x4100;
  size_t ambiguous = 0;
  svm.TranslateValueAddresses(reinterpret_cast<uint8_t*>(&end), sizeof(end), &ambiguous);
  Check("the end of memory that is the start of other memory, which do not adjoin in the "
        "replay, is counted and taken for the start",
        ambiguous == 1 && end == 0x9000);
  svm.Freed(0x4000);
  svm.Freed(0x4100);
}

void TestRecordedAddresses() {
  auto& svm = SvmService::Get();
  svm.Allocated(0x4000, 0x100, Address(0x6000));
  svm.Allocated(0xA000, 0x10, Address(0xA000));
  // An address at an offset, a number, an address where both runs have it, the end, the
  // address after it, and an address of the stream that is no address of the replay.
  const uint64_t words[] = {0x6040, 7, 0xA008, 0x6100, 0x6101, 0x4040};
  uint8_t data[sizeof(words)]{};
  std::memcpy(data, words, sizeof(words));
  Check("an address in memory of the replay gets the address of the stream",
        svm.RecordedAddresses(data, sizeof(data), nullptr) == 2);
  uint64_t recorded[6]{};
  std::memcpy(recorded, data, sizeof(recorded));
  Check("the addresses keep their offsets, also the end, the other words stay",
        recorded[0] == 0x4040 && recorded[1] == 7 && recorded[2] == 0xA008 &&
            recorded[3] == 0x4100 && recorded[4] == 0x6101 && recorded[5] == 0x4040);
  uint8_t shifted[sizeof(words) + 4]{};
  std::memcpy(shifted + 4, words, sizeof(words));
  Check("words are aligned at the source",
        svm.RecordedAddresses(shifted, sizeof(shifted), Address(0x6004)) == 2);
  svm.Allocated(0xC000, 0x10, Address(0xF000));
  uint64_t last = 0xF008;
  Check("an address in the memory that starts last in the replay gets the address of the stream",
        svm.RecordedAddresses(reinterpret_cast<uint8_t*>(&last), sizeof(last), nullptr) == 1 &&
            last == 0xC008);
  svm.Freed(0xC000);
  svm.Freed(0x4000);
  svm.Freed(0xA000);
  std::memcpy(data, words, sizeof(words));
  Check("nothing changes without memory", svm.RecordedAddresses(data, sizeof(data), nullptr) == 0);
}

// The end of one allocation that is the start of another may be either address.
void TestAmbiguousEnds() {
  auto& svm = SvmService::Get();
  // Adjacent in the stream only, in both runs, and in the replay only.
  svm.Allocated(0x4000, 0x100, Address(0x6000));
  svm.Allocated(0x4100, 0x10, Address(0x9000));
  svm.Allocated(0x5000, 0x10, Address(0x7000));
  svm.Allocated(0x5010, 0x10, Address(0x7010));
  svm.Allocated(0xE000, 0x10, Address(0xB000));
  svm.Allocated(0xF000, 0x10, Address(0xB010));
  const uint64_t streamWords[] = {0x4100, 0x4040, 0x5010};
  uint8_t data[sizeof(streamWords)]{};
  std::memcpy(data, streamWords, sizeof(streamWords));
  size_t ambiguous = 0;
  svm.TranslateAddresses(data, sizeof(data), Address(0x6000), &ambiguous);
  uint64_t translated[3]{};
  std::memcpy(translated, data, sizeof(translated));
  Check("the end of memory of the stream that is the start of other memory, which do not "
        "adjoin in the replay, is counted and taken for the start",
        ambiguous == 1 && translated[0] == 0x9000 && translated[1] == 0x6040 &&
            translated[2] == 0x7010);

  const uint64_t replayWords[] = {0xB010, 0x6100, 0x7010};
  std::memcpy(data, replayWords, sizeof(replayWords));
  ambiguous = 0;
  svm.RecordedAddresses(data, sizeof(data), nullptr, &ambiguous);
  uint64_t recorded[3]{};
  std::memcpy(recorded, data, sizeof(recorded));
  Check("the end of memory of the replay that is the start of other memory, which do not "
        "adjoin in the stream, is counted and taken for the start",
        ambiguous == 1 && recorded[0] == 0xF000 && recorded[1] == 0x4100 && recorded[2] == 0x5010);
  for (const uint64_t start : {0x4000, 0x4100, 0x5000, 0x5010, 0xE000, 0xF000}) {
    svm.Freed(start);
  }
}

} // namespace
} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  TestOffsets();
  TestFreeOfOneAllocation();
  TestFree();
  TestAllocationOverEarlierOne();
  TestReplayedMemoryGivenOutAgain();
  TestReplayedMemoryOfFreedAllocations();
  TestQueuedFree();
  TestTranslateAddresses();
  TestTranslateValueAddresses();
  TestRecordedAddresses();
  TestAmbiguousEnds();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All SVM service tests passed" << std::endl;
  return 0;
}

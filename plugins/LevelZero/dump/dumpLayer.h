// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "bit_range.h"
#include "commandsAuto.h"
#include "commandsCustom.h"
#include "imageService.h"
#include "layerAuto.h"
#include "pluginDriver.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace gits::levelzero {

struct DumpConfig {
  // The file the entries are appended to, one line each.
  std::string Output;
  // The launches of kernels after which the memory of their arguments is read, by number
  // (see BitRange): "-" for none, "+" for all. Only the launches that succeeded are read.
  std::string Kernels;
  // Whether what the application reads is recorded.
  bool Reads{false};
  // Whether the bytes are written to files too, not only their hash.
  bool RawData{false};
  // The most bytes the reads may hold: those that did not complete, and those of regular
  // command lists until the list is reset or destroyed. An allocation that does not fit is
  // not read, unless none is held.
  uint64_t MaxPendingBytes{uint64_t{1} << 30};
};

// Writes a hash of the contents of the memory the application sees, so that the output of a
// recording and the output of its replay can be compared. Two kinds of entries, one line of
// YAML each:
//
//  - Kernel: after a launch of a kernel selected by `Kernels`, each argument that is an image,
//    all of which is read, or an address in unified shared memory (USM) allocated through
//    Level Zero, whose whole allocation is read.
//  - Read, with `Reads`: what a copy of the application from USM or an image to memory the
//    host can see got. The layer reads the source of the copy again after it, so it does not
//    touch the destination, which the application may free without a call of Level Zero.
//
// An entry names an image by its key in the stream, and an allocation by its address in the
// stream and the offset of the bytes in it. The player gives the words of the bytes of
// allocations that are addresses of its memory the addresses of the stream, unless
// LevelZero.Player.TranslateStoredAddresses is off.
//
// The reads are appended to the command list of the launch, between two barriers, into host
// memory of the layer, and signal an event of the layer when done. Events of the layer signal
// with host scope, so the copied bytes are visible to the host once a query says the event
// completed. The layer checks after each command and writes the entries of the reads that
// completed. Launches and copies appended to mutable command lists, or to a list that captures
// into a graph, are not read; their entries say why.
//
// A regular command list runs its reads each time it is executed, into the same memory, and
// the entries of each execution say its number. The device may not use a list that is being
// submitted again, so the reads of the execution before completed, and the layer writes
// their entries and resets their events before the submission.
//
// A command that frees or writes memory, or destroys an image, the reads use waits for them, and
// so does one that resets or destroys their command list, and a successful host wait for the
// event of a launch or copy, after which the host may write the memory. A command of another
// command list that waits for that event may run before the reads do.
//
// Launch N is the N-th zeCommandListAppendLaunchKernel,
// zeCommandListAppendLaunchKernelWithParameters, zeCommandListAppendLaunchCooperativeKernel,
// zeCommandListAppendLaunchKernelIndirect, zeCommandListAppendLaunchMultipleKernelsIndirect or
// zeCommandListAppendLaunchKernelWithArguments, failed ones included, as the Benchmark plugin
// numbers them.
//
// The layer may run on several threads of the application.
class DumpLayer : public Layer {
public:
  // How long a command that must follow the reads waits for them.
  static constexpr std::chrono::milliseconds READ_WAIT{5000};

  DumpLayer(const DumpConfig& config,
            const PluginDriverFunctions& driver,
            std::chrono::milliseconds readWait = READ_WAIT);
  DumpLayer(const DumpLayer&) = delete;
  DumpLayer& operator=(const DumpLayer&) = delete;

  // Writes the entries of the reads that complete within `wait`, and those of the others as
  // skipped. Returns the number of launches whose reads did not complete. Called at the exit.
  size_t Drain(std::chrono::milliseconds wait);
  // Dumps no launch after this; the reads of those dumped are still written. Called when the
  // recorder closes, as the commands after that are not in the stream.
  void StopDumping();

  void Post(Command& command) override;

  void Post(zeCommandListCreateCommand& command) override;
  void Post(zeCommandListCreateImmediateCommand& command) override;
  void Post(zeCommandListCreateCloneExpCommand& command) override;
  void Pre(zeCommandListDestroyCommand& command) override;
  void Post(zeCommandListDestroyCommand& command) override;
  void Pre(zeContextDestroyCommand& command) override;
  void Pre(zeCommandListResetCommand& command) override;
  void Post(zeCommandListResetCommand& command) override;
  // A command that the application got an identifier for may change what it does later.
  void Post(zeCommandListGetNextCommandIdExpCommand& command) override;
  void Post(zeCommandListGetNextCommandIdWithKernelsExpCommand& command) override;
  void Post(zeCommandListGetNextCommandIdExtCommand& command) override;
  void Post(zeCommandListGetNextCommandIdWithKernelsExtCommand& command) override;

  void Pre(zeCommandQueueExecuteCommandListsCommand& command) override;
  void Post(zeCommandQueueExecuteCommandListsCommand& command) override;
  void Pre(zeCommandListImmediateAppendCommandListsExpCommand& command) override;
  void Post(zeCommandListImmediateAppendCommandListsExpCommand& command) override;
  void Pre(zeCommandListImmediateAppendCommandListsWithParametersCommand& command) override;
  void Post(zeCommandListImmediateAppendCommandListsWithParametersCommand& command) override;

  void Post(zeImageCreateCommand& command) override;
  void Post(zeImageViewCreateExtCommand& command) override;
  void Post(zeImageViewCreateExpCommand& command) override;
  void Pre(zeImageDestroyCommand& command) override;
  void Post(zeImageDestroyCommand& command) override;

  void Post(zeKernelCreateCommand& command) override;
  void Post(zeKernelDestroyCommand& command) override;
  void Post(zeKernelSetArgumentValueCommand& command) override;

  void Pre(zeCommandListAppendMemoryCopyCommand& command) override;
  void Post(zeCommandListAppendMemoryCopyCommand& command) override;
  void Pre(zeCommandListAppendMemoryCopyWithParametersCommand& command) override;
  void Post(zeCommandListAppendMemoryCopyWithParametersCommand& command) override;
  void Pre(zeCommandListAppendMemoryCopyRegionCommand& command) override;
  void Post(zeCommandListAppendMemoryCopyRegionCommand& command) override;
  void Pre(zeCommandListAppendMemoryCopyFromContextCommand& command) override;
  void Post(zeCommandListAppendMemoryCopyFromContextCommand& command) override;
  void Pre(zeCommandListAppendImageCopyToMemoryCommand& command) override;
  void Post(zeCommandListAppendImageCopyToMemoryCommand& command) override;
  void Pre(zeCommandListAppendImageCopyToMemoryExtCommand& command) override;
  void Post(zeCommandListAppendImageCopyToMemoryExtCommand& command) override;

  // A launch takes the values of the arguments of its kernel when it is appended, so they are
  // kept before the call and read after it, which for a call that blocks may be later in the
  // stream.
  void Pre(zeCommandListAppendLaunchKernelCommand& command) override;
  void Post(zeCommandListAppendLaunchKernelCommand& command) override;
  void Pre(zeCommandListAppendLaunchKernelWithParametersCommand& command) override;
  void Post(zeCommandListAppendLaunchKernelWithParametersCommand& command) override;
  void Pre(zeCommandListAppendLaunchCooperativeKernelCommand& command) override;
  void Post(zeCommandListAppendLaunchCooperativeKernelCommand& command) override;
  void Pre(zeCommandListAppendLaunchKernelIndirectCommand& command) override;
  void Post(zeCommandListAppendLaunchKernelIndirectCommand& command) override;
  void Pre(zeCommandListAppendLaunchMultipleKernelsIndirectCommand& command) override;
  void Post(zeCommandListAppendLaunchMultipleKernelsIndirectCommand& command) override;
  // A launch GITS cannot record yet counts too.
  void Post(UnsupportedCommand& command) override;

  void Pre(zeMemFreeCommand& command) override;
  void Pre(zeMemFreeExtCommand& command) override;
  // The player writes what the host wrote where the stream says, at once.
  void Pre(MemoryUpdateCommand& command) override;
  void Post(zeEventHostSynchronizeCommand& command) override;
  void Post(zeEventQueryStatusCommand& command) override;

private:
  struct KernelArgument {
    bool IsImage{false};
    // The 8 bytes of the value, which may be an address.
    uint64_t Value{};
    GITSKey Image{};
  };
  using KernelArguments = std::map<uint32_t, KernelArgument>;

  struct Image {
    ze_image_handle_t Handle{};
    ze_image_desc_t Desc{};
  };

  struct CommandList {
    ze_context_handle_t Context{};
    bool Immediate{false};
    // Whether the application got the identifier of a command of the list.
    bool Mutable{false};
  };

  // A launch or copy being appended that signals an event.
  struct Signaling {
    ze_event_handle_t Event{};
    // Whether the host waited for the event before the reads were appended.
    bool Waited{false};
  };

  // A launch as it was appended.
  struct Launch {
    struct Kernel {
      std::string Name;
      KernelArguments Arguments;
    };

    uint64_t Number{};
    std::vector<Kernel> Kernels;
  };

  // Where the bytes that are read lie from the first of them: Slices times Rows rows of
  // RowBytes, which the bytes between them are not part of.
  struct Layout {
    size_t RowBytes{};
    size_t Rows{1};
    size_t Slices{1};
    size_t RowPitch{};
    size_t SlicePitch{};
    // Where the first of them is in the bytes that are copied, which are whole words.
    size_t First{};
  };

  // The host memory the bytes of an allocation or an image are read into.
  struct Copy {
    // The start of the allocation, which a free or a write of the host names.
    const void* Base{};
    // The first byte read, and how many from it are copied.
    const void* Source{};
    size_t Size{};
    Layout Rows;
    // The image that is read instead, all of it or a region of it.
    ze_image_handle_t Image{};
    std::optional<ze_image_region_t> Region;
    void* Staging{};
    const char* Skipped{};
    ze_result_t Error{ZE_RESULT_SUCCESS};
  };

  struct Entry {
    // The line before the number of the execution, and after it up to the object and the
    // offset in it.
    std::string Head;
    std::string Tail;
    // What the line says after them when nothing was read.
    const char* Type{};
    const char* Skipped{};
    ze_result_t Error{ZE_RESULT_SUCCESS};
    // The index of the copy of the allocation, or NO_COPY.
    size_t Copy{};
    std::string RawName;
  };
  static constexpr size_t NO_COPY = static_cast<size_t>(-1);

  // What an execution reads is held back until it returned: the recorder does not write one
  // that returns while it closes. Reads run again keep what each execution wrote apart.
  struct Output {
    bool Returned{false};
    // Whether it returned while dumping, so it has lines and files.
    bool Written{false};
    std::string Lines;
    // The files of the bytes, written with ".held" after their names until then.
    std::vector<std::string> Files;
  };

  // The reads after a launch or a copy.
  struct Reads {
    ze_context_handle_t Context{};
    ze_command_list_handle_t List{};
    // The event of the launch or copy.
    ze_event_handle_t Signal{};
    // The event of the layer that the reads signal.
    ze_event_handle_t Done{};
    std::vector<Copy> Copies;
    std::vector<Entry> Entries;
    // Whether the list keeps them for its executions.
    bool Recorded{false};
    // The number of the execution that runs them, or 0 on an immediate command list.
    uint64_t Execution{};
    // Whether they did not complete, so their memory and event may still be in use.
    bool Lost{false};
    // Of the execution that runs them, or null on an immediate command list.
    std::shared_ptr<Output> Held;
  };

  // What a copy of the application reads.
  struct MemoryRead {
    // The pointers of the command.
    uint64_t Destination{};
    uint64_t Source{};
    // Null for that of the command list.
    ze_context_handle_t SourceContext{};
    // The first byte read, from Source, and the bytes read.
    size_t Offset{};
    Layout Rows;
    // Set for a copy from an image, which has no source, and the region of it.
    std::optional<GITSKey> Image;
    std::optional<ze_image_region_t> Region;
  };

  // The reads of the launches and copies of a regular command list, which its clones run too.
  struct Recording {
    std::vector<std::shared_ptr<Reads>> Commands;
    uint64_t Executions{};
  };

  // An execution that does not read, whose entries say why.
  struct SkippedExecution {
    std::shared_ptr<Reads> Command;
    uint64_t Execution{};
    const char* Reason{};
  };

  // What Pre of a submission leaves for its Post.
  struct Submission {
    // The recordings whose reads are pending, by their keys in m_Pending.
    std::vector<const void*> Tracked;
    // What its reads write, which is kept only if it succeeded.
    std::shared_ptr<Output> Held;
    std::vector<SkippedExecution> Skipped;
  };

  // What Pre took of a list that is being destroyed, put back if it is not.
  struct DestroyedList {
    std::optional<CommandList> List;
    std::shared_ptr<Recording> Recorded;
  };

  struct Events {
    std::vector<ze_event_pool_handle_t> Pools;
    std::vector<ze_event_handle_t> All;
    std::vector<ze_event_handle_t> Free;
    // Whether reads that did not complete may still use one.
    bool Abandoned{false};
  };

  void Appending(const Command& command,
                 const std::vector<ze_kernel_handle_t>& kernels,
                 ze_event_handle_t signal);
  // Appending for a copy of the application, which may be read.
  void Copying(const Command& command, ze_event_handle_t signal);
  // The host may wait for `signal` from here until the reads of the command are appended.
  // The callers hold m_Mutex.
  void SignalsLocked(const Command& command, ze_event_handle_t signal);
  // Whether the host waited for the event of the command before now. Forgets the command.
  bool WaitedEarlyLocked(const Command& command);
  // The host waited for the event, or found it signaled.
  void HostWaited(ze_event_handle_t event);
  void Appended(const Command& command,
                ze_result_t result,
                ze_command_list_handle_t list,
                ze_event_handle_t signal);
  // The entries of the arguments of `launch` appended to a list of `context`, and the copies of
  // the allocations they are in.
  void Describe(const Command& command, const Launch& launch, Reads& reads);
  void Copied(const Command& command,
              ze_result_t result,
              ze_command_list_handle_t list,
              ze_event_handle_t signal,
              const MemoryRead& read);
  // Copied for a copy of `m_size` bytes from `m_srcptr`, or of an image to memory.
  template <typename CommandT>
  void CopiedBytes(const CommandT& command);
  template <typename CommandT>
  void CopiedImage(const CommandT& command);
  void ImageCreated(ze_result_t result,
                    const StructArrayArgument<ze_image_desc_t>& desc,
                    const HandleArrayArgument<ze_image_handle_t>& image);
  // Adds to `entry` the copy of `region` of the image, or of all of it, or why it is not read.
  void DescribeImage(GITSKey key, const ze_image_region_t* region, Entry& entry, Reads& reads);
  // Appends the reads of `reads` to its list, or writes why they are not.
  void AppendReads(std::shared_ptr<Reads> reads, const CommandList& list, bool waited);
  // Appends the reads of the copies of `reads` to its list. Returns whether any were.
  bool Enqueue(Reads& reads);
  void MutableList(ze_result_t result, ze_command_list_handle_t list);
  // Gets the reads of the lists ready for an execution of them.
  void Submitting(const Command& command, const std::vector<ze_command_list_handle_t>& lists);
  void Submitted(const Command& command, ze_result_t result);
  std::string KernelName(ze_kernel_handle_t kernel);
  // Whether `list` captures into a graph, so runs nothing.
  bool CapturesIntoGraph(ze_command_list_handle_t list) const;
  // The address in the replay of the address `recorded` of the stream (see
  // PluginDriverFunctions::ReplayAddress).
  uint64_t ReplayAddress(uint64_t recorded, bool orEnd = true) const;
  ze_event_handle_t AcquireEvent(ze_context_handle_t context, ze_result_t& error);
  void ReleaseEvent(ze_context_handle_t context, ze_event_handle_t event);

  // Writes the entries of the reads that completed. The callers hold m_Mutex.
  void PollLocked();
  void PollListLocked(std::deque<std::shared_ptr<Reads>>& queue);
  // Waits for the reads that `matches`, and writes their entries. `what` names what waits in
  // the warning for reads that did not complete.
  template <typename Matches>
  void WaitForReadsLocked(const Matches& matches, const char* what);
  // Waits for the reads pending under `key` and writes their entries, without the bytes of
  // those that do not complete.
  void FinishLocked(const void* key, const char* what);
  // The list no longer runs the reads it recorded.
  void ReleaseRecordingLocked(ze_command_list_handle_t list, const char* what);
  // Frees what `recording` holds, unless another list still runs it.
  void ReleaseLocked(std::shared_ptr<Recording> recording, const char* what);
  // Calls `visit` with each row of the staging memory of `copy` and its offset in it.
  template <typename Visit>
  static void ForEachRow(const Copy& copy, const Visit& visit);
  // Writes the entries of `reads`, which completed, and frees their memory unless their list
  // keeps them.
  void CompleteLocked(Reads& reads);
  // Writes the entries of `reads` without their bytes. Their memory is left to the copies,
  // which may still write it.
  void AbandonLocked(Reads& reads, const char* skipped, ze_result_t error);
  void WriteSkippedLocked(Reads& reads, const char* reason);
  void WriteLocked(Reads& reads, const Entry& entry, const std::string& rest);
  void FreeStaging(Reads& reads);
  void WaitForAllocation(uint64_t recorded, const char* what);

  const DumpConfig m_Config;
  const PluginDriverFunctions m_Driver;
  const std::chrono::milliseconds m_ReadWait;
  const BitRange m_Kernels;
  std::atomic<bool> m_Stopped{false};
  std::atomic<bool> m_HasPending{false};
  std::atomic<bool> m_HasSignaling{false};

  // Guards what follows.
  std::mutex m_Mutex;
  std::ofstream m_File;
  uint64_t m_Launches{};
  std::map<ze_kernel_handle_t, KernelArguments> m_KernelArguments;
  // The images and image views, by their keys.
  std::map<GITSKey, Image> m_Images;
  std::map<ze_command_list_handle_t, CommandList> m_Lists;
  // The launches appended and not yet returned, by the keys of their commands.
  std::map<uint64_t, Launch> m_Appending;
  // By the keys of the commands.
  std::map<uint64_t, Signaling> m_Signaling;
  std::map<ze_command_list_handle_t, std::shared_ptr<Recording>> m_Recordings;
  // The lists being destroyed, by the keys of their commands.
  std::map<uint64_t, DestroyedList> m_Destroying;
  // The reads that did not complete, by their immediate command list or their Recording. They
  // complete in order, as each set of them ends with a barrier.
  std::map<const void*, std::deque<std::shared_ptr<Reads>>> m_Pending;
  // What the executions being submitted added to m_Pending, by the keys of their commands.
  std::map<uint64_t, Submission> m_Submitting;
  std::map<ze_context_handle_t, Events> m_Events;
  uint64_t m_PendingBytes{};
  bool m_WarnedMemory{false};
  bool m_WarnedAmbiguous{false};
};

} // namespace gits::levelzero

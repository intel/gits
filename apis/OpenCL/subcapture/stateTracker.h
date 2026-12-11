// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "command.h"
#include "crossApiObjects.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

namespace gits::opencl {

// A command as the stream holds it, which a state restore writes again.
struct StreamCommand {
  CommandId Id{};
  // The key of the command.
  GITSKey Key{};
  std::vector<char> Data;
  // The objects the command takes, which have to exist when it is written again.
  std::vector<GITSKey> Objects;
};
using StreamCommandPtr = std::shared_ptr<const StreamCommand>;

// The objects of a stream with OpenCL only, by their keys, and the commands of the stream that
// give each object the state it has, from the commands the player runs.
//
// OpenCL objects hardly change after they were created. An object gets its state from the
// command that created it and from a few commands after it: the builds of a program and the
// queries of its binaries, the last argument a kernel was given at each index and the last
// value of each of its exec infos, the status of a user event. A state restore writes those
// commands again as the stream holds them, with the keys of the stream, in the order of the
// stream (Plan), and synthesizes the rest: the references, the contents of memory, the events
// of enqueued commands. Allocations of shared virtual memory and of unified shared memory are
// no objects; a state restore writes the commands that allocated those not freed again too.
//
// An object the application released stays while an object it holds a command for needs it: a
// kernel needs its program, a kernel argument its memory object, a sub-buffer its buffer, a
// program created from a binary the program the binary came from.
//
// The commands of all threads arrive in the order of the stream, on one thread.
class StateTracker {
public:
  // A region of a memory object the application mapped and did not unmap yet: the map command,
  // whose return is the address the map of the stream returned.
  struct MappedRegion {
    uint64_t Address{};
    std::shared_ptr<const Command> Map;
  };

  struct Object {
    // The HandleTypeIndex of its type.
    size_t Type{};
    // The command that created the object, and its key.
    CommandId CreatedBy{};
    GITSKey CreatedAt{};
    // The references the application holds; an object whose creation the stream does not
    // hold, such as a platform, is not counted.
    uint32_t References{};
    // The context the object was created in, also for an event of an enqueued command, the
    // queue that event was created by or the queue that last signaled a semaphore, the buffer a
    // sub-buffer is part of or the buffer or image an image is made of, whose memory it shares;
    // 0 for none.
    GITSKey Context{};
    GITSKey Queue{};
    GITSKey Parent{};
    // The commands that created the object and that changed it after, in the order of the
    // stream, but the kernel arguments and exec infos, which hold the last one each.
    std::vector<StreamCommandPtr> Commands;
    std::map<uint64_t, StreamCommandPtr> Arguments;
    std::map<uint64_t, StreamCommandPtr> ExecInfos;
    // Queries by name of the information, the last one each.
    std::map<uint64_t, StreamCommandPtr> Queries;
    bool UserEvent{};
    // Whether the status of a user event was set.
    bool StatusSet{};
    // The first enqueued command that waits for the user event whose status was not set; 0 for
    // none.
    GITSKey WaitedBy{};
    // The regions of a memory object that are mapped, in the order of their maps.
    std::vector<MappedRegion> Maps;
    // Whether the payload of a binary semaphore is signaled once the commands enqueued so far
    // completed. A semaphore that imported the payload another semaphore of the stream exported
    // shares it; the exporting one holds its state.
    bool Signaled{};
    // The keys of the commands that exported the payload of a semaphore, and the key of the one
    // whose export a semaphore or a memory object imported, 0 for none.
    std::vector<GITSKey> Exports;
    GITSKey ImportedExport{};
    // The object of OpenGL a memory object is made of; Api not set for none, Key 0 for one the
    // OpenGL backend did not record.
    stream::ObjectId GlObject{};
    // The queue that acquired a memory object of OpenGL or of external memory and did not
    // release it yet; 0 for none.
    GITSKey AcquiredOn{};
    // Whether the object existed where the range starts (MarkRangeStart).
    bool BeforeRange{};
    // Whether a kernel of a program was enqueued before the range starts.
    bool LaunchedBeforeRange{};

    bool IsLive() const {
      return References != 0;
    }
    bool IsImage() const;
    bool IsPipe() const {
      return CreatedBy == CommandId::ID_CLCREATEPIPE;
    }
    // Whether another API owns the memory of a memory object, and restores its contents.
    bool IsShared() const;
  };

  // Tracks `command`; `data` holds the `size` bytes the stream holds of it, which the state
  // restore may write again. Null for a command whose bytes are not known; a command that the
  // state restore writes again needs them.
  void Track(const Command& command, const char* data, uint64_t size);

  // What a state restore writes, at the place in the stream reached.
  struct RestorePlan {
    // The commands that give the objects their state, in the order of the stream.
    std::vector<StreamCommandPtr> Commands;
    // The objects the application holds, in the order of their keys.
    std::vector<GITSKey> Live;
    // The objects the application released that an object it holds needs, in the order of
    // their keys. The state restore creates them and releases them at its end.
    std::vector<GITSKey> Released;
  };
  RestorePlan Plan() const;

  // Null for a key of no object the stream created.
  const Object* Find(GITSKey key) const;
  // The objects of the type `type` the application holds, in the order of their keys.
  std::vector<GITSKey> Live(size_t type) const;
  // The memory objects the application holds whose contents the state restore restores, in
  // the order of their keys: a sub-buffer or an image of another memory object gets them with
  // that object, unless the application released it. The memory of a released object has no
  // handle in the replay any more, and the range cannot use it.
  std::vector<GITSKey> ContentsOwners() const;
  // The user events whose status was not set that an enqueued command waits for: a state
  // restore cannot finish the queues.
  std::vector<GITSKey> PendingUserEvents() const;

  // The objects `command` uses: those it takes, the buffers of the sub-buffers among them, and
  // for an enqueue of a kernel the objects the arguments of the kernel take.
  std::vector<GITSKey> Uses(const Command& command) const;
  // Marks the objects that exist as BeforeRange; the enqueues of kernels that follow set no
  // LaunchedBeforeRange.
  void MarkRangeStart();

  // The kernel that `command` enqueues (clEnqueueNDRangeKernel, clEnqueueTask); 0 for a command
  // that enqueues none.
  static GITSKey EnqueuedKernel(const Command& command);
  // The program the kernel `kernel` was created from, also through the kernels it was cloned
  // from; 0 for none the stream holds.
  GITSKey ProgramOf(GITSKey kernel) const;

  // The memory objects of which regions are mapped.
  std::vector<GITSKey> Mapped() const;

  // The memory objects acquired from OpenGL or as external memory and not released yet.
  std::vector<GITSKey> Acquired() const;

  // The object of OpenGL that `command` makes a memory object of; Api not set for a command
  // that makes none.
  static stream::ObjectId GlObjectOf(const Command& command);

  // The semaphore that holds the payload of the semaphore `key`: `key` itself, or the semaphore
  // of the stream whose export it imported; 0 for a payload that no semaphore of the stream
  // exported.
  GITSKey PayloadOwner(GITSKey key) const;

  // An allocation of shared virtual memory or of unified shared memory that was not freed: the
  // command that allocated it, which a state restore writes again, so that the allocation of the
  // replay gets the address of the stream, and the regions of shared virtual memory in it that
  // the application mapped and did not unmap yet.
  struct Allocation {
    uint64_t Size{};
    GITSKey Context{};
    StreamCommandPtr AllocatedBy;
    std::vector<MappedRegion> Maps;
  };
  // The allocations by their addresses, as the stream holds them.
  const std::map<uint64_t, Allocation>& Allocations() const {
    return m_Allocations;
  }

  // How many objects are kept that the application released, for a test.
  size_t ReleasedCount() const;

private:
  // `keep` gives the command as the stream holds it.
  template <typename KeepT>
  void TrackAllocations(const Command& command, GITSKey context, KeepT&& keep);
  void Freed(uint64_t address);
  // The allocation `address` is in; null for none.
  Allocation* AllocationOf(uint64_t address);
  // The objects the application holds and those the allocations need.
  std::vector<GITSKey> Roots() const;
  void Release(GITSKey key);
  // Forgets the objects the application released that no object it holds needs, once there
  // are as many as there are other objects.
  void Compact();
  // The objects the objects in `keys` need, they included, transitively.
  std::vector<GITSKey> Needed(std::vector<GITSKey> keys) const;

  std::unordered_map<GITSKey, Object> m_Objects;
  // The commands that give the platform and its devices and the extension functions: those
  // that found platforms and devices, and the lookups of extension functions.
  std::vector<StreamCommandPtr> m_Commands;
  size_t m_Released{};
  std::map<uint64_t, Allocation> m_Allocations;
  // The semaphore whose payload each export of a semaphore exported, by the key of the export.
  std::unordered_map<GITSKey, GITSKey> m_SemaphoreExports;
  bool m_RangeStarted{};
};

} // namespace gits::opencl

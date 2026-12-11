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
#include "launchNumbering.h"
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
#include <set>
#include <string>
#include <vector>

namespace gits::opencl {

struct DumpConfig {
  // The file the entries are appended to, one line each.
  std::string Output;
  // The launches of kernels after which the memory objects of their arguments are read, by
  // number (see BitRange and launchNumbering.h): "-" for none, "+" for all. Only the launches
  // that succeeded are read.
  std::string Kernels;
  // Whether what the application reads is recorded.
  bool Reads{false};
  // Whether memory objects created with CL_MEM_READ_ONLY are left out.
  bool OmitReadOnly{false};
  // Whether the bytes are written to files too, not only their hash.
  bool RawData{false};
  // The most bytes the reads that did not complete may hold. An object that does not fit is
  // not read, unless no read is pending.
  uint64_t MaxPendingBytes{uint64_t{1} << 30};
};

// Writes a hash of the contents of the memory the application sees, so that the output of a
// recording and the output of its replay can be compared. Two kinds of entries, one line of
// YAML each:
//
//  - Kernel: after a launch of a kernel selected by `Kernels` that succeeded, each memory
//    object that is an argument of the kernel, read from the driver, and the whole allocation
//    of unified shared memory (USM) of each argument set with clSetKernelArgMemPointerINTEL and
//    of each address set with CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL, and so the allocation of
//    fine-grained shared virtual memory (CL_MEM_SVM_FINE_GRAIN_BUFFER) of each argument set
//    with clSetKernelArgSVMPointer and of each address set with CL_KERNEL_EXEC_INFO_SVM_PTRS,
//    named by the address the stream holds and the offset of the address in it. The player
//    gives the words of the bytes that are addresses of its memory the addresses of the
//    stream, as the recorder saw them, unless OpenCL.Player.TranslateStoredSvmAddresses is
//    off. The reads do not block:
//    they are enqueued after the launch, and the entries are written once they completed, which
//    the layer checks after each command, so a launch that waits for the application, such as
//    for a user event, does not block it. On an out-of-order queue, the objects are read only
//    after a launch that has an event and waits for no events; the entries of the others say
//    why they were skipped.
//  - Read: what a blocking read of the application got, or the region a blocking map of a
//    buffer or an image for reading (CL_MAP_READ) returned, when the map returned.
//
// The recorder gives the layer the commands as the application makes them, the player as it
// replays them from the stream; the keys of the commands and the objects are those of the
// stream in both, which is what the entries are matched by. The layer needs no stream.
class DumpLayer : public Layer {
public:
  DumpLayer(const DumpConfig& config, const PluginDriverFunctions& driver, bool isPlayer);
  DumpLayer(const DumpLayer&) = delete;
  DumpLayer& operator=(const DumpLayer&) = delete;
  ~DumpLayer() override;

  // Flushes the queues of the launches whose reads did not complete, writes the entries of
  // those that complete within `wait`, and logs the others, whose entries say so when this
  // thread could check them. Returns their number. Called at the exit.
  size_t Drain(std::chrono::milliseconds wait);
  // Dumps no launch or read after this; the reads of those dumped are still written. Called
  // when the recorder closes, as the commands after that are not in the stream.
  void StopDumping();

  void Pre(clReleaseCommandQueueCommand& command) override;
  // The application may free the memory of an object created with CL_MEM_USE_HOST_PTR once it
  // released the object and the launches that use it ended, while a read of the layer may still
  // read that memory. The last release waits for the reads after the launches that ended, which
  // wait for nothing else; the reads after the others are waited for where the application
  // learns that commands ended (see WaitForReleasedReads). The recorder stops where the layer
  // would have to wait in an event callback of the application, which may not block.
  void Pre(clReleaseMemObjectCommand& command) override;
  // A read of the layer may still read USM or fine-grained shared virtual memory the application
  // frees, so the free waits for the reads of the allocation (see WaitForUsmReads).
  void Pre(clMemFreeINTELCommand& command) override;
  void Pre(clMemBlockingFreeINTELCommand& command) override;
  void Pre(clSVMFreeCommand& command) override;
  void Pre(clEnqueueSVMFreeCommand& command) override;
  // The application wrote the memory after the launches that use it had ended, while the player
  // writes it at once, so the reads of the allocation complete first and see what they left.
  void Pre(UsmMemoryUpdateCommand& command) override;
  void Post(clSetEventCallbackCommand& command) override;
  void Post(clFinishCommand& command) override;
  void Post(clWaitForEventsCommand& command) override;
  void Post(clGetEventInfoCommand& command) override;
  void Post(clGetEventProfilingInfoCommand& command) override;
  void Post(clEnqueueWriteBufferCommand& command) override;
  void Post(clEnqueueWriteImageCommand& command) override;
  void Post(clEnqueueWriteBufferRectCommand& command) override;
  void Post(clEnqueueMapBufferCommand& command) override;
  void Post(clEnqueueMapImageCommand& command) override;
  void Post(clEnqueueSVMMemcpyCommand& command) override;
  void Post(clEnqueueSVMMapCommand& command) override;
  void Post(clEnqueueMemcpyINTELCommand& command) override;
  void Post(clMemBlockingFreeINTELCommand& command) override;

  void Post(Command& command) override;

  void Post(clSVMAllocCommand& command) override;
  void Post(clSVMFreeCommand& command) override;
  void Post(clEnqueueSVMFreeCommand& command) override;
  void Post(clCreateKernelCommand& command) override;
  void Post(clCreateKernelsInProgramCommand& command) override;
  void Post(clCloneKernelCommand& command) override;
  void Post(clSetKernelArgCommand& command) override;
  void Post(clSetKernelArgSVMPointerCommand& command) override;
  void Post(clSetKernelArgMemPointerINTELCommand& command) override;
  void Post(clSetKernelExecInfoCommand& command) override;
  void Post(clEnqueueNDRangeKernelCommand& command) override;
  void Post(clEnqueueReadBufferCommand& command) override;
  void Post(clEnqueueReadImageCommand& command) override;
  void Post(clEnqueueReadBufferRectCommand& command) override;

private:
  // A memory object, or an address in unified shared memory (USM): `Usm` as the stream holds
  // it and `UsmAddress` in this process.
  struct KernelArgument {
    cl_mem Object{};
    GITSKey Key{};
    uint64_t Usm{};
    const void* UsmAddress{};
  };

  // A read enqueued from the driver: the bytes it fills and its event, the error code, or why
  // the object was not read.
  struct ObjectContents {
    std::string Type;
    cl_int Error{CL_SUCCESS};
    const char* Skipped{};
    std::vector<uint8_t> Bytes;
    cl_event Event{};
    // What is read of an image.
    bool IsImage{false};
    size_t Region[3]{};
    // The allocation of USM or of fine-grained shared virtual memory (`Svm`) that is read, the
    // offset of the argument in it, and where the allocation starts in the stream.
    const void* UsmBase{};
    uint64_t UsmOffset{};
    uint64_t UsmAllocation{};
    bool Svm{false};
  };

  struct ArgumentRead {
    // The index of the argument, or of the address in the list of clSetKernelExecInfo.
    cl_uint Index{};
    cl_mem Handle{};
    GITSKey Object{};
    ObjectContents Contents;
    uint64_t Usm{};
    const void* UsmAddress{};
    // For an address of a list of clSetKernelExecInfo, what the entry calls the list.
    const char* ExecInfo{};
  };

  // The reads after a launch, which are written as entries once all of them completed.
  struct PendingLaunch {
    uint64_t Key{};
    uint64_t Launch{};
    std::string Name;
    std::vector<ArgumentRead> Reads;
    // An error for all the reads, such as that of the barrier after them, or why none is read.
    cl_int Error{CL_SUCCESS};
    const char* Skipped{};
    // The objects created with CL_MEM_USE_HOST_PTR that the application released before the
    // reads completed, with m_PendingMutex.
    std::set<GITSKey> Released;
    // References to those of them that the layer holds until the reads complete, released when
    // the last launch that holds one is destroyed. Added with m_PendingMutex.
    std::vector<std::shared_ptr<_cl_mem>> Held;
    // The bytes of the reads, counted against MaxPendingBytes.
    uint64_t Bytes{};
    // The number of reads, from the first, that are known to have completed.
    size_t Completed{};
    // A reference to the event the reads wait for, that of the launch or the marker after it:
    // once it completed, the reads wait for nothing else.
    cl_event After{};
    // Whether the layer flushed the queue of the reads once the launch ended.
    bool Flushed{false};
  };

  struct PendingQueue {
    std::deque<std::unique_ptr<PendingLaunch>> Launches;
    // Null once the application released its last reference to the queue.
    cl_command_queue Handle{};
    // Whether a thread writes the entries of the queue, which the others leave to it.
    bool Claimed{false};
  };

  // Leaves the queue to the other threads when destroyed, and removes it if it is empty.
  class QueueClaim {
  public:
    QueueClaim(DumpLayer& layer, GITSKey queue) : m_Layer(layer), m_Queue(queue) {}
    QueueClaim(const QueueClaim&) = delete;
    QueueClaim& operator=(const QueueClaim&) = delete;
    ~QueueClaim();

  private:
    DumpLayer& m_Layer;
    const GITSKey m_Queue;
  };

  void Launched(const clEnqueueNDRangeKernelCommand& command);
  // The argument at `index` is no object, such as an address in shared virtual memory or in
  // unified shared memory.
  void ForgetArgument(cl_kernel kernel, cl_uint index);
  // Forgets what the kernel had set. The mutex is held.
  void ForgetKernel(cl_kernel kernel);
  // Allocates the bytes of a read of the object, or sets why it is not read.
  void PrepareRead(cl_mem object, ObjectContents& contents);
  // Allocates the bytes of a read of the whole allocation of USM of `address`.
  void PrepareUsmRead(cl_context context, const void* address, ObjectContents& contents);
  // Allocates the bytes of a read of the whole allocation of fine-grained shared virtual memory
  // of `size` bytes that `address` is `offset` bytes into.
  void PrepareSvmRead(const void* address,
                      uint64_t offset,
                      uint64_t size,
                      ObjectContents& contents);
  // The start and the size in the stream of the allocation of fine-grained shared virtual
  // memory the byte at `address` of the stream is in, if any.
  std::optional<std::pair<uint64_t, uint64_t>> FineGrainedSvmAt(uint64_t address);
  // The argument `usm` of the stream, at `address` in this process, if it is in fine-grained
  // shared virtual memory, which is read as USM is.
  std::optional<KernelArgument> FineGrainedSvmArgument(uint64_t usm, const void* address);
  // Whether one of the reads of the launch reads the allocation of USM that starts at
  // `allocation` in the stream.
  static bool ReadsUsm(const PendingLaunch& launch, uint64_t allocation);
  // Waits, with no limit, for the reads of the allocation of USM that starts at `allocation` in
  // the stream, before `command` frees or writes it, and warns while it waits. The application
  // frees or writes the memory once the launches that use it ended, or the driver waits for them.
  // For a command enqueued to `queue`, whose key is `queueKey`, the reads on that queue precede
  // it, and it waits for those on the other queues through a barrier enqueued to `queue`; it
  // blocks only if the driver refuses the barrier.
  void WaitForUsmReads(uint64_t allocation,
                       const char* command,
                       cl_command_queue queue = nullptr,
                       GITSKey queueKey = 0);
  // In the player, gives the words of the bytes read that are addresses in the memory of the
  // replay the addresses of the stream, which the recorder dumped. Marks the object as not
  // compared if a word may be either of two addresses of the stream, and returns how many may.
  size_t MapToStreamAddresses(ObjectContents& contents);
  // Counts an entry with words that may be either of two addresses of the stream, and warns of
  // the first.
  void Ambiguous(size_t words, const std::string& entry);
  // Enqueues the prepared read, which does not block and waits for `after`.
  void EnqueueRead(cl_command_queue queue, cl_mem object, cl_event after, ObjectContents& contents);
  // Counts `bytes` against MaxPendingBytes and allocates them in `contents`, or marks the object
  // as not read. Returns whether it is read.
  bool Reserve(uint64_t bytes, ObjectContents& contents);
  // Whether all reads of the launch completed or failed; releases the events of those that did.
  bool HasCompleted(PendingLaunch& launch);
  // Writes the entries of the launches whose reads completed, the oldest of each queue first.
  void Poll();
  // Claims the queues no other thread has claimed, and returns them.
  std::vector<GITSKey> ClaimQueues();
  // Whether one of the reads of the launch reads the object.
  static bool ReadsObject(const PendingLaunch& launch, GITSKey object);
  // Writes the entries of the launches of the queue whose reads completed, the oldest first, and
  // stops at the first that did not complete. The queue is claimed by the thread.
  void PollQueue(GITSKey queue);
  // Writes the entries of all launches of the queue whose reads completed. Returns whether none
  // is left. The queue is claimed by the thread.
  bool DrainQueue(GITSKey queue);
  std::unique_ptr<PendingLaunch> Remove(GITSKey queue, const PendingLaunch* launch);
  // Flushes the queues that the application did not release.
  void Flush(const std::vector<GITSKey>& queues);
  // The queues of the launches with a read of the object.
  std::vector<GITSKey> QueuesReading(GITSKey object);
  // Writes the entries of the launches whose reads completed and, where the application may
  // learn that commands ended, waits for the reads of the objects it released.
  void Synchronized(bool waits);
  // Waits, with no limit, for the reads of the objects that the application released after the
  // launches that ended, and warns while it waits. In the recorder only: the player keeps the
  // memory of such an object until the driver deleted it, which the reference of the layer
  // delays.
  void WaitForReleasedReads();
  // The numbers of the launches whose reads read an object that the application released.
  std::string ReleasedLaunches();
  // Whether an event callback of the application may still run; releases the events of those
  // that ran.
  bool HasPendingCallbacks();
  // Writes the entries of a launch whose reads completed and releases what it holds.
  void Retire(PendingLaunch& launch);
  void WriteLaunch(const PendingLaunch& launch);

  // Where the rows of a read of a buffer were in the buffer, which aligns the words the player
  // gives the addresses of the stream (see MapToStreamAddresses).
  struct BufferRows {
    uint64_t Offset{};
    size_t RowPitch{};
    size_t SlicePitch{};
  };
  // The bytes of `rows` rows of `rowBytes` bytes, `rowPitch` apart, in `slices` slices,
  // `slicePitch` apart; the padding between the rows is not part of the contents. A pitch of
  // zero means no padding. The player maps the addresses in the rows of a buffer back, not
  // those of an image.
  void RecordRead(uint64_t key,
                  const char* command,
                  GITSKey object,
                  const uint8_t* memory,
                  size_t rowBytes,
                  size_t rows,
                  size_t slices,
                  size_t rowPitch,
                  size_t slicePitch,
                  uint64_t offset,
                  std::optional<BufferRows> buffer);
  // Whether a read blocks, so that its memory is filled; warns once of those that do not.
  bool IsBlockingRead(cl_bool blocking);
  // Whether a read fills memory of the host rather than shared virtual memory, which the stream
  // holds by address; warns once of those that do not.
  bool ReadsIntoHostMemory(bool inHostMemory);
  // The memory a read of the command filled and the layer records, or null if there is none.
  template <typename ReadCommand>
  const void* FilledReadMemory(const ReadCommand& command);
  // The region a map for reading of the command returned and the layer records, or null if
  // there is none.
  template <typename MapCommand>
  const void* MappedReadMemory(const MapCommand& command);
  // Records `memory`, what a command read of `region` of the image `image`, whose rows and
  // slices lie `rowPitch` and `slicePitch` apart.
  void RecordImageRead(uint64_t key,
                       const char* command,
                       const HandleArgument<cl_mem>& image,
                       const ArrayArgument<uint64_t>& region,
                       const void* memory,
                       size_t rowPitch,
                       size_t slicePitch);
  // Append and WriteRaw are called with m_Mutex held.
  void Append(const std::string& line);
  void WriteRaw(const std::string& name, const std::vector<uint8_t>& bytes);
  std::string KernelName(cl_kernel kernel);
  bool QueryImage(cl_mem image, size_t& elementSize, cl_mem_object_type& type);

  const DumpConfig m_Config;
  const PluginDriverFunctions m_Driver;
  const bool m_IsPlayer;
  const BitRange m_Kernels;

  // Guards what follows it. It is not held while a driver function is called, which may call
  // back into the application.
  std::mutex m_Mutex;
  std::ofstream m_File;
  // The memory objects set as arguments of each kernel, by argument index.
  std::map<cl_kernel, std::map<cl_uint, KernelArgument>> m_KernelArguments;
  // The addresses of USM set with CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL of each kernel, and those
  // of fine-grained shared virtual memory set with CL_KERNEL_EXEC_INFO_SVM_PTRS.
  std::map<cl_kernel, std::vector<KernelArgument>> m_KernelUsmPointers;
  std::map<cl_kernel, std::vector<KernelArgument>> m_KernelSvmPointers;
  // The allocations of fine-grained shared virtual memory, the size by the start in the stream.
  std::map<uint64_t, uint64_t> m_FineGrainedSvm;
  LaunchCounter m_Launches;
  std::atomic<bool> m_Stopped{false};
  std::atomic<bool> m_WarnedNonBlocking{false};
  std::atomic<bool> m_WarnedAllocationRead{false};

  // Held while the queues are flushed and while a queue is noted as released, so that no queue
  // is flushed after its release. Taken before m_PendingMutex when both are.
  std::mutex m_QueueMutex;
  // Guards what follows it. It is not held while a driver function is called or a file is
  // written, and is never taken with m_Mutex held.
  std::mutex m_PendingMutex;
  // By the key of the queue.
  std::map<GITSKey, PendingQueue> m_Pending;
  std::atomic<bool> m_HasPending{false};
  // The launches in m_Pending that read an object the application released.
  std::atomic<size_t> m_ReleasedLaunches{0};
  // References to the events that the application set callbacks for, in the recorder, until
  // the layer finds them ended.
  std::vector<cl_event> m_CallbackEvents;

  std::atomic<uint64_t> m_PendingBytes{0};
  std::atomic<uint64_t> m_SkippedLaunches{0};
  std::atomic<uint64_t> m_SkippedObjects{0};
  std::atomic<bool> m_WarnedOutOfOrder{false};
  std::atomic<bool> m_WarnedMemory{false};
  std::atomic<uint64_t> m_AmbiguousEntries{0};
};

} // namespace gits::opencl

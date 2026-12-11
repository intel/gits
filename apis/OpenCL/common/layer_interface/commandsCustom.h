// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "argumentCoders.h"
#include "command.h"
#include "commandSerializer.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

// The commands of a stream that are written by hand, with their layout in a stream and
// their serializers.

namespace gits::opencl {

// Stands in a stream for a call of a command that is not enabled for capture. A stream
// has one for each such call, at the position of the call, and holds the name of the
// command and none of its arguments.
class UnsupportedCommand : public Command {
public:
  UnsupportedCommand() : Command(CommandId::ID_META_UNSUPPORTED_COMMAND) {}
  UnsupportedCommand(uint32_t threadId, std::string name)
      : Command(CommandId::ID_META_UNSUPPORTED_COMMAND, threadId), m_Name(std::move(name)) {}

  const char* GetName() const override {
    return m_Name.c_str();
  }

  // Name of the command, in the stream as its length followed by its characters.
  std::string m_Name;
};

inline uint64_t GetSize(const UnsupportedCommand& command) {
  return GetSize(command.m_Key) + GetSize(command.m_ThreadId) + sizeof(uint64_t) +
         command.m_Name.size();
}

inline void Encode(const UnsupportedCommand& command, char* dest) {
  uint64_t offset = 0;
  Encode(dest, offset, command.m_Key);
  Encode(dest, offset, command.m_ThreadId);
  Encode(dest, offset, static_cast<uint64_t>(command.m_Name.size()));
  std::memcpy(dest + offset, command.m_Name.data(), command.m_Name.size());
}

inline void Decode(const char* src, UnsupportedCommand& command) {
  uint64_t offset = 0;
  Decode(src, offset, command.m_Key);
  Decode(src, offset, command.m_ThreadId);
  uint64_t length{};
  Decode(src, offset, length);
  command.m_Name.assign(src + offset, static_cast<size_t>(length));
}

class UnsupportedCommandSerializer : public stream::CommandSerializer {
public:
  explicit UnsupportedCommandSerializer(const UnsupportedCommand& command) {
    m_DataSize = GetSize(command);
    m_Data.reset(new char[static_cast<size_t>(m_DataSize)]);
    Encode(command, m_Data.get());
  }

  unsigned Id() const override {
    return static_cast<unsigned>(CommandId::ID_META_UNSUPPORTED_COMMAND);
  }
};

// Marks where a blocking call of an enqueue returned: a read, write, copy or map whose
// blocking_read, blocking_write, blocking_copy or blocking_map is not CL_FALSE. The enqueue
// is in the stream at its call, in the order in which its queue got the commands. The call
// waits in its thread until the command completed, which may take a command another thread
// makes meanwhile, such as the clSetUserEventStatus of an event the command waits for; the
// stream has this marker after the commands the other threads made while it waited, before
// the next command of the thread. The player enqueues the command without blocking and waits
// for it at the marker.
class BlockingCallReturnedCommand : public Command {
public:
  BlockingCallReturnedCommand() : Command(CommandId::ID_META_BLOCKING_CALL_RETURNED) {}
  BlockingCallReturnedCommand(uint32_t threadId, uint64_t callKey)
      : Command(CommandId::ID_META_BLOCKING_CALL_RETURNED, threadId), m_CallKey(callKey) {}

  const char* GetName() const override {
    return "BlockingCallReturnedCommand";
  }

  // The key of the enqueue whose call returned.
  uint64_t m_CallKey{};
};

inline uint64_t GetSize(const BlockingCallReturnedCommand& command) {
  return GetSize(command.m_Key) + GetSize(command.m_ThreadId) + GetSize(command.m_CallKey);
}

inline void Encode(const BlockingCallReturnedCommand& command, char* dest) {
  uint64_t offset = 0;
  Encode(dest, offset, command.m_Key);
  Encode(dest, offset, command.m_ThreadId);
  Encode(dest, offset, command.m_CallKey);
}

inline void Decode(const char* src, BlockingCallReturnedCommand& command) {
  uint64_t offset = 0;
  Decode(src, offset, command.m_Key);
  Decode(src, offset, command.m_ThreadId);
  Decode(src, offset, command.m_CallKey);
}

class BlockingCallReturnedCommandSerializer : public stream::CommandSerializer {
public:
  explicit BlockingCallReturnedCommandSerializer(const BlockingCallReturnedCommand& command) {
    m_DataSize = GetSize(command);
    m_Data.reset(new char[static_cast<size_t>(m_DataSize)]);
    Encode(command, m_Data.get());
  }

  unsigned Id() const override {
    return static_cast<unsigned>(CommandId::ID_META_BLOCKING_CALL_RETURNED);
  }
};

// An event of a command that may write host or shared memory of cl_intel_unified_shared_memory,
// which GITS holds in the recorder and in the player until no UsmMemoryUpdateCommand waits for it
// any longer (see usmMemoryService.h). It follows the command in the stream and is named by its
// own key: the player holds the event of the command that the application asked for, m_Event,
// with a reference of its own, or else enqueues a marker to the queue of the command, m_Queue.
// The application's releases of the event and of the queue thus do not end it. A later one with
// m_Released releases the event that the command of that key holds.
class UsmWriterEventCommand : public Command {
public:
  UsmWriterEventCommand() : Command(CommandId::ID_META_USM_WRITER_EVENT) {}
  explicit UsmWriterEventCommand(uint32_t threadId)
      : Command(CommandId::ID_META_USM_WRITER_EVENT, threadId) {}

  const char* GetName() const override {
    return "UsmWriterEventCommand";
  }

  // The key of the command whose event this one releases; 0 for one that holds an event.
  uint64_t m_Released{};
  HandleArgument<cl_command_queue> m_Queue;
  // Key 0 where the application asked for no event, or for one the recorder does not know.
  HandleArgument<cl_event> m_Event;
};

inline uint64_t GetSize(const UsmWriterEventCommand& command) {
  return GetSize(command.m_Key) + GetSize(command.m_ThreadId) + GetSize(command.m_Released) +
         GetSize(command.m_Queue) + GetSize(command.m_Event);
}

inline void Encode(const UsmWriterEventCommand& command, char* dest) {
  uint64_t offset = 0;
  Encode(dest, offset, command.m_Key);
  Encode(dest, offset, command.m_ThreadId);
  Encode(dest, offset, command.m_Released);
  Encode(dest, offset, command.m_Queue);
  Encode(dest, offset, command.m_Event);
}

inline void Decode(const char* src, UsmWriterEventCommand& command) {
  uint64_t offset = 0;
  Decode(src, offset, command.m_Key);
  Decode(src, offset, command.m_ThreadId);
  Decode(src, offset, command.m_Released);
  Decode(src, offset, command.m_Queue);
  Decode(src, offset, command.m_Event);
}

class UsmWriterEventCommandSerializer : public stream::CommandSerializer {
public:
  explicit UsmWriterEventCommandSerializer(const UsmWriterEventCommand& command) {
    m_DataSize = GetSize(command);
    m_Data.reset(new char[static_cast<size_t>(m_DataSize)]);
    Encode(command, m_Data.get());
  }

  unsigned Id() const override {
    return static_cast<unsigned>(CommandId::ID_META_USM_WRITER_EVENT);
  }
};

// What the host wrote to an allocation of host or shared memory of
// cl_intel_unified_shared_memory, which it writes without a command, since the memory was last
// known: the pages that changed, before the command after which a device may read or write the
// memory. A device may have written the memory too, if the application learnt that its commands
// ended in a way the recorder does not follow; m_WriterEvents then holds the keys of the
// UsmWriterEventCommands of those commands, whose events the player waits for before it writes
// the pages (see usmMemoryService.h).
class UsmMemoryUpdateCommand : public Command {
public:
  UsmMemoryUpdateCommand() : Command(CommandId::ID_META_USM_MEMORY_UPDATE) {}
  explicit UsmMemoryUpdateCommand(uint32_t threadId)
      : Command(CommandId::ID_META_USM_MEMORY_UPDATE, threadId) {}

  const char* GetName() const override {
    return "UsmMemoryUpdateCommand";
  }

  // Bytes at an offset from the start of the allocation.
  struct Region {
    uint64_t Offset{};
    ArrayArgument<uint8_t> Data;
  };

  // The address of the allocation when the stream was recorded, which the player knows
  // the allocation of the replay by.
  uint64_t m_Address{};
  // In the stream as their count followed by the keys.
  std::vector<uint64_t> m_WriterEvents;
  std::vector<Region> m_Regions;
};

inline uint64_t GetSize(const UsmMemoryUpdateCommand& command) {
  uint64_t size = GetSize(command.m_Key) + GetSize(command.m_ThreadId) +
                  GetSize(command.m_Address) + sizeof(uint64_t) +
                  command.m_WriterEvents.size() * sizeof(uint64_t) + sizeof(uint64_t);
  for (const auto& region : command.m_Regions) {
    size += GetSize(region.Offset) + GetSize(region.Data);
  }
  return size;
}

inline void Encode(const UsmMemoryUpdateCommand& command, char* dest) {
  uint64_t offset = 0;
  Encode(dest, offset, command.m_Key);
  Encode(dest, offset, command.m_ThreadId);
  Encode(dest, offset, command.m_Address);
  Encode(dest, offset, static_cast<uint64_t>(command.m_WriterEvents.size()));
  EncodeElements(dest, offset, command.m_WriterEvents);
  Encode(dest, offset, static_cast<uint64_t>(command.m_Regions.size()));
  for (const auto& region : command.m_Regions) {
    Encode(dest, offset, region.Offset);
    Encode(dest, offset, region.Data);
  }
}

inline void Decode(const char* src, UsmMemoryUpdateCommand& command) {
  uint64_t offset = 0;
  Decode(src, offset, command.m_Key);
  Decode(src, offset, command.m_ThreadId);
  Decode(src, offset, command.m_Address);
  uint64_t count{};
  Decode(src, offset, count);
  DecodeElements(src, offset, command.m_WriterEvents,
                 ElementBytes(count, sizeof(uint64_t)) / sizeof(uint64_t));
  Decode(src, offset, count);
  using Region = UsmMemoryUpdateCommand::Region;
  command.m_Regions.assign(ElementBytes(count, sizeof(Region)) / sizeof(Region), {});
  for (auto& region : command.m_Regions) {
    Decode(src, offset, region.Offset);
    Decode(src, offset, region.Data);
  }
}

class UsmMemoryUpdateCommandSerializer : public stream::CommandSerializer {
public:
  explicit UsmMemoryUpdateCommandSerializer(const UsmMemoryUpdateCommand& command) {
    m_DataSize = GetSize(command);
    m_Data.reset(new char[static_cast<size_t>(m_DataSize)]);
    Encode(command, m_Data.get());
  }

  unsigned Id() const override {
    return static_cast<unsigned>(CommandId::ID_META_USM_MEMORY_UPDATE);
  }
};

// The contents of a buffer, which the state restore of a subcapture writes: the bytes the buffer
// held when the range started, with the addresses of shared virtual memory and of unified shared
// memory in them those of the stream. The player gives those addresses the values of the replay,
// as it does for what the host writes to unified shared memory (see svmService.h), and copies the
// bytes to the buffer on m_Queue from a buffer of its own, which also a buffer the host may not
// write takes. The stream holds the bytes of the whole buffer.
class BufferContentsCommand : public Command {
public:
  BufferContentsCommand() : Command(CommandId::ID_META_BUFFER_CONTENTS) {}
  explicit BufferContentsCommand(uint32_t threadId)
      : Command(CommandId::ID_META_BUFFER_CONTENTS, threadId) {}

  const char* GetName() const override {
    return "BufferContentsCommand";
  }

  HandleArgument<cl_command_queue> m_Queue;
  HandleArgument<cl_mem> m_Buffer;
  ArrayArgument<uint8_t> m_Data;
};

inline uint64_t GetSize(const BufferContentsCommand& command) {
  return GetSize(command.m_Key) + GetSize(command.m_ThreadId) + GetSize(command.m_Queue) +
         GetSize(command.m_Buffer) + GetSize(command.m_Data);
}

inline void Encode(const BufferContentsCommand& command, char* dest) {
  uint64_t offset = 0;
  Encode(dest, offset, command.m_Key);
  Encode(dest, offset, command.m_ThreadId);
  Encode(dest, offset, command.m_Queue);
  Encode(dest, offset, command.m_Buffer);
  Encode(dest, offset, command.m_Data);
}

inline void Decode(const char* src, BufferContentsCommand& command) {
  uint64_t offset = 0;
  Decode(src, offset, command.m_Key);
  Decode(src, offset, command.m_ThreadId);
  Decode(src, offset, command.m_Queue);
  Decode(src, offset, command.m_Buffer);
  Decode(src, offset, command.m_Data);
}

class BufferContentsCommandSerializer : public stream::CommandSerializer {
public:
  explicit BufferContentsCommandSerializer(const BufferContentsCommand& command) {
    m_DataSize = GetSize(command);
    m_Data.reset(new char[static_cast<size_t>(m_DataSize)]);
    Encode(command, m_Data.get());
  }

  unsigned Id() const override {
    return static_cast<unsigned>(CommandId::ID_META_BUFFER_CONTENTS);
  }
};

} // namespace gits::opencl

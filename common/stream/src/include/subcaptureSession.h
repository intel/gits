// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandSerializer.h"
#include "crossApiObjects.h"
#include "restoredContents.h"
#include "streamHeader.h"
#include "streamWriter.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gits {
namespace stream {

// Subcapture state shared by the subcapture recorders of all APIs in a player. The subcapture
// of a stream recorded with several APIs is one stream, and its frames are those of the API that
// ends frames first: in an application rendering with one API and computing with another, only
// one of them presents.
class SubcaptureSession {
public:
  // An API taking part in a subcapture of a stream with several APIs.
  class Participant {
  public:
    virtual ~Participant() = default;
    // Called for every participant before any writes its state: the API completes the work whose
    // results other APIs read back, and throws for a state the subcapture cannot restore.
    virtual void PrepareRestoreState() {}
    // Writes the state of the API at the end of the frame before the range.
    virtual void RestoreState() = 0;
    // Advances the range of the API to the next frame.
    virtual void EndFrame() = 0;
  };

  // The session is never destroyed: the recorders close the stream when the player exits, in an
  // order that is not known.
  static SubcaptureSession& Get();
  SubcaptureSession(const SubcaptureSession&) = delete;
  SubcaptureSession& operator=(const SubcaptureSession&) = delete;

  // Whether the stream being replayed was recorded with several APIs, whose subcaptures the
  // session drives together.
  static bool IsShared();
  // Whether the subcapture of a stream with several APIs is a range of OpenCL kernel launches,
  // Common.Player.Subcapture.OpenCL.Launches, rather than of frames. OpenCL then ends the
  // frames of the session: the first at the first command of the range, unless the range
  // starts at the first launch, which holds the commands from the start of the stream, and the
  // next after its last launch. The frame ends of the other APIs do not end frames of the
  // session, so the range may start and end within their frames.
  static bool IsLaunchRange();
  // The frames of the session the subcapture holds, Common.Player.Subcapture.Frames, or for a
  // range of launches the frame of the session that the range is.
  static std::string Frames();
  // The frame of the session that the range of launches `launches` is.
  static std::string FramesOfLaunches(const std::string& launches);

  // The analysis file of `api` for a subcapture of `frames` of the stream in `streamDir`, or of
  // the range of launches for a range of launches. A stream with several APIs has an analysis
  // file per API.
  static std::string AnalysisFileName(const std::filesystem::path& streamDir,
                                      const std::string& frames,
                                      StreamHeader::Api api);
  // The analysis files of all APIs of the stream.
  static std::vector<std::string> AnalysisFileNames(const std::filesystem::path& streamDir,
                                                    const std::string& frames);
  // Whether the analysis file was written by a finished analysis pass and suits a recording pass
  // with Common.Player.Subcapture.Optimize set to `optimize`.
  static bool IsAnalysisUsable(const std::string& fileName, bool optimize);
  // Whether every API of the stream has a usable analysis file. All APIs decide on it, so that
  // they run the same pass.
  static bool IsAnalysisDone(const std::filesystem::path& streamDir,
                             const std::string& frames,
                             bool optimize);

  // Opens the subcapture stream on the first call; later calls share it.
  void Open(const std::filesystem::path& path, CompressionType compressionType);
  bool IsOpen() const {
    return m_Writer != nullptr;
  }
  const std::filesystem::path& GetPath() const {
    return m_Path;
  }
  // Ignored once the stream is closed.
  void Record(const CommandSerializer& serializer);
  // Returns whether this call closed the stream.
  bool Close();

  uint64_t CreateStateRestoreKey() {
    return ++m_NextStateRestoreKey;
  }
  uint64_t CreateStateRestoreObjectKey() {
    return ++m_NextStateRestoreObjectKey;
  }

  // Participants restore their state in increasing `restoreOrder`. A range starting at
  // `startFrame` restores the state at the end of the frame before it. Returns the frame being
  // replayed, which is past the first one for an API whose first command follows a frame end.
  uint32_t AddParticipant(Participant* participant, unsigned restoreOrder, uint32_t startFrame);
  void RemoveParticipant(Participant* participant);
  // Ends the frame for every participant, after restoring their state at the end of the frame
  // before the range. Throws when an API other than the one that ended the first frame ends one.
  // For a range of launches, only OpenCL ends frames; the call of another API does nothing.
  void EndFrame(StreamHeader::Api api);

  // Exports that the other API may import, identified by the key of the exporting command, of the
  // object `owner`. The exporting API restores an export only while that object exists.
  void AddExport(uint64_t exportKey, const ObjectId& owner);
  void RemoveExports(const ObjectId& owner);
  bool IsExportRestored(uint64_t exportKey) const;
  // The exporting API reports in PrepareRestoreState the exported objects whose contents it cannot
  // restore. It restores first, so it is prepared before the importing API, which checks them.
  void SetContentsNotRestored(const ObjectId& owner, std::string reason);
  // Why the contents of the object of export `exportKey` are not restored; nullptr when they are.
  const std::string* ContentsNotRestored(uint64_t exportKey) const;
  // The exporting API also reports, for each exported object it restores, which of its contents it
  // restores, as only the resources bound to it whose contents it reads back restore them.
  void SetRestoredContents(const ObjectId& owner, RestoredContents contents);
  // nullptr when the exporting API reported none for the object of export `exportKey`.
  const RestoredContents* GetRestoredContents(uint64_t exportKey) const;
  // The importing API reports in PrepareRestoreState the range of an object of export `exportKey`
  // that it relies on the exporting API to restore. The exporting API then fails its state restore
  // when it cannot restore a resource bound over that range.
  void RequireContents(uint64_t exportKey, ContentRange range);
  bool IsContentRequired(const ObjectId& owner, ContentRange range) const;

  // An API requires, once it tracks the command that made one of its objects from it, the object
  // of another API, such as the OpenGL buffer of an OpenCL memory object. The API that owns it
  // restores it with its contents, also where its analysis found no use of it.
  void RequireObject(const ObjectId& object);
  bool IsObjectRequired(const ObjectId& object) const;
  // The API that owns a required object reports in PrepareRestoreState that it cannot restore it.
  // It restores first, so it is prepared before the requiring API, which checks the object.
  void SetObjectNotRestored(const ObjectId& object, std::string reason);
  // Why the API that owns `object` does not restore it; nullptr when it does.
  const std::string* ObjectNotRestored(const ObjectId& object) const;
  // The layout in which the importing API hands an image back to the exporting API, identified by
  // the export of its object and its offset in that object. It is the OpenGL layout of
  // GL_EXT_semaphore that a semaphore signal names. The exporting API clears it when it releases
  // the image again, and reads it for an image released at the restore, whose layout it gives.
  void SetHandBackLayout(uint64_t exportKey, uint64_t offset, uint32_t layout);
  void ClearHandBackLayout(const ObjectId& owner, uint64_t offset);
  std::optional<uint32_t> GetHandBackLayout(const ObjectId& owner, uint64_t offset) const;

  // Binary semaphores whose payload one API exports and the other imports, identified by the key
  // of the exporting command. Both APIs signal and wait on the shared payload, so only their
  // operations together give its state. It starts as the state of the semaphore at its first
  // export; then the exporting API reports the state of its semaphore, the importing API that of
  // its import.
  void AddSemaphoreExport(uint64_t exportKey, const ObjectId& semaphore, bool signaled);
  void ImportSemaphore(uint64_t exportKey);
  void SetSemaphoreSignaled(const ObjectId& semaphore, bool signaled);
  void SetImportedSemaphoreSignaled(uint64_t exportKey, bool signaled);
  // Returns nullopt for a semaphore that no other API imported.
  std::optional<bool> GetImportedSemaphoreSignaled(const ObjectId& semaphore) const;

  static constexpr uint64_t STATE_RESTORE_KEY_MASK = uint64_t{1} << 63;

private:
  SubcaptureSession() = default;

  struct Entry {
    Participant* Value{};
    unsigned RestoreOrder{};
  };

  struct SharedSemaphore {
    bool Signaled{};
    bool Imported{};
  };
  // The owner of each export, by export key.
  std::unordered_map<uint64_t, ObjectId> m_Exports;
  // The reason the contents are not restored, by owner.
  std::unordered_map<ObjectId, std::string, ObjectIdHash> m_ContentsNotRestored;
  std::unordered_set<ObjectId, ObjectIdHash> m_RequiredObjects;
  // The reason the owning API does not restore a required object, by object.
  std::unordered_map<ObjectId, std::string, ObjectIdHash> m_ObjectsNotRestored;
  // By owner.
  std::unordered_map<ObjectId, RestoredContents, ObjectIdHash> m_RestoredContents;
  // By owner and offset.
  std::map<std::pair<ObjectId, uint64_t>, uint32_t> m_HandBackLayouts;
  std::unordered_map<uint64_t, ObjectId> m_SemaphoreExports;
  std::unordered_map<ObjectId, SharedSemaphore, ObjectIdHash> m_SharedSemaphores;

  std::unique_ptr<StreamWriter> m_Writer;
  std::filesystem::path m_Path;
  bool m_Closed{};
  uint64_t m_NextStateRestoreKey{STATE_RESTORE_KEY_MASK};
  uint64_t m_NextStateRestoreObjectKey{STATE_RESTORE_KEY_MASK};
  std::vector<Entry> m_Participants;
  uint32_t m_StartFrame{1};
  uint32_t m_CurrentFrame{1};
  StreamHeader::Api m_FrameApi{StreamHeader::Api::API_NOT_SET};
};

} // namespace stream
} // namespace gits

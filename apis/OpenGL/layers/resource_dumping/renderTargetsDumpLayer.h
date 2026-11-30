// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "bit_range.h"
#include "layerAuto.h"

#include <filesystem>
#include <map>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace gits::opengl {

class RenderTargetsDumpLayer : public Layer {
public:
  RenderTargetsDumpLayer(const BitRange& frames, const BitRange& draws);
  ~RenderTargetsDumpLayer() override;

  void Post(Command& command) override;
  void Post(glDeleteTexturesCommand& command) override;
  void Post(glDeleteTexturesEXTCommand& command) override;
  void Post(glDeleteRenderbuffersCommand& command) override;
  void Post(glDeleteRenderbuffersEXTCommand& command) override;
  void Post(glDeleteRenderbuffersOESCommand& command) override;
  void Post(glBindTextureCommand& command) override;
  void Post(glBindTextureEXTCommand& command) override;
  void Post(glBindMultiTextureEXTCommand& command) override;
  void Post(glCreateTexturesCommand& command) override;
  void Pre(glTextureViewCommand& command) override;
  void Post(glTextureViewCommand& command) override;
  void Pre(glTextureViewEXTCommand& command) override;
  void Post(glTextureViewEXTCommand& command) override;
  void Pre(glTextureViewOESCommand& command) override;
  void Post(glTextureViewOESCommand& command) override;

  // EXT DSA calls can establish an unused texture name's target, even on a query.
#define GITS_TRACK_EXT_TEXTURE_TARGET(function)                                                    \
  void Pre(function##Command& command) override {                                                  \
    CheckTextureNameBeforeCall(command, command.m_texture.Value);                                  \
  }                                                                                                \
  void Post(function##Command& command) override {                                                 \
    RememberCreatedTextureTarget(command, command.m_texture.Value, command.m_target.Value);        \
  }
  GITS_TRACK_EXT_TEXTURE_TARGET(glCompressedTextureImage1DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glCompressedTextureImage2DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glCompressedTextureImage3DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glCompressedTextureSubImage1DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glCompressedTextureSubImage2DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glCompressedTextureSubImage3DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glCopyTextureImage1DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glCopyTextureImage2DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glCopyTextureSubImage1DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glCopyTextureSubImage2DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glCopyTextureSubImage3DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glGenerateTextureMipmapEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glGetTextureLevelParameterfvEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glGetTextureLevelParameterivEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glGetTextureParameterIivEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glGetTextureParameterIuivEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glGetTextureParameterfvEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glGetTextureParameterivEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureImage1DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureImage2DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureImage3DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureParameterIivEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureParameterIuivEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureParameterfEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureParameterfvEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureParameteriEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureParameterivEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureRenderbufferEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureStorage1DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureStorage2DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureStorage3DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureSubImage1DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureSubImage2DEXT)
  GITS_TRACK_EXT_TEXTURE_TARGET(glTextureSubImage3DEXT)
#undef GITS_TRACK_EXT_TEXTURE_TARGET

private:
  struct DrawTarget;
  void RememberDeleted(GLenum type, const std::vector<GLuint>& names);
  void RememberTextureTarget(const Command& command, GLuint name, GLenum target);
  void RememberTextureBinding(const Command& command, GLuint name, GLenum target);
  void CheckTextureNameBeforeCall(const Command& command, GLuint name);
  void RememberCreatedTextureTarget(const Command& command, GLuint name, GLenum target);
  // Return nullptr on success or a static failure reason.
  static const char* SelectTarget(std::pair<int, int> version, DrawTarget& target);
  const char* ResolveTargetSize(std::pair<int, int> version, DrawTarget& target) const;
  static const char* ReadTarget(const DrawTarget& target,
                                std::pair<int, int> version,
                                uint8_t* pixels);
  bool Dump(GITSKey key, std::pair<int, int> version);

  BitRange m_Frames;
  BitRange m_Draws;
  std::filesystem::path m_DumpPath;
  std::set<std::tuple<uint64_t, GLenum, GLuint>> m_DeletedNames;
  std::map<std::pair<uint64_t, GLuint>, GLenum> m_TextureTargets;
  bool m_TextureNameWasUnused{};
  unsigned m_Frame{1};
  unsigned m_Draw{};
  unsigned m_FrameEndSubscription{};
  unsigned m_PlaybackEndSubscription{};
  uint64_t m_Matched{};
  uint64_t m_Written{};
};

} // namespace gits::opengl

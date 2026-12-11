// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "renderTargetsDumpLayer.h"

#include "configurator.h"
#include "framebufferImage.h"
#include "glContextQueries.h"
#include "glDispatchAuto.h"
#include "glxDrawableService.h"
#include "log.h"
#include "messageBus.h"
#include "shareGroupService.h"
#include "systemApi.h"
#include "threadContextService.h"

#include <iomanip>
#include <limits>
#include <sstream>
#include <string_view>

namespace gits::opengl {

namespace {

using screenshot_detail::Real;

bool IsDraw(CommandId id) {
  switch (id) {
  case CommandId::ID_GLDRAWARRAYS:
  case CommandId::ID_GLDRAWARRAYSEXT:
  case CommandId::ID_GLDRAWARRAYSINDIRECT:
  case CommandId::ID_GLDRAWARRAYSINSTANCED:
  case CommandId::ID_GLDRAWARRAYSINSTANCEDANGLE:
  case CommandId::ID_GLDRAWARRAYSINSTANCEDARB:
  case CommandId::ID_GLDRAWARRAYSINSTANCEDEXT:
  case CommandId::ID_GLDRAWARRAYSINSTANCEDNV:
  case CommandId::ID_GLDRAWARRAYSINSTANCEDBASEINSTANCE:
  case CommandId::ID_GLDRAWARRAYSINSTANCEDBASEINSTANCEEXT:
  case CommandId::ID_GLDRAWELEMENTARRAYAPPLE:
  case CommandId::ID_GLDRAWELEMENTARRAYATI:
  case CommandId::ID_GLDRAWELEMENTS:
  case CommandId::ID_GLDRAWELEMENTSBASEVERTEX:
  case CommandId::ID_GLDRAWELEMENTSBASEVERTEXEXT:
  case CommandId::ID_GLDRAWELEMENTSBASEVERTEXOES:
  case CommandId::ID_GLDRAWELEMENTSINDIRECT:
  case CommandId::ID_GLDRAWELEMENTSINSTANCED:
  case CommandId::ID_GLDRAWELEMENTSINSTANCEDANGLE:
  case CommandId::ID_GLDRAWELEMENTSINSTANCEDARB:
  case CommandId::ID_GLDRAWELEMENTSINSTANCEDEXT:
  case CommandId::ID_GLDRAWELEMENTSINSTANCEDNV:
  case CommandId::ID_GLDRAWELEMENTSINSTANCEDBASEINSTANCE:
  case CommandId::ID_GLDRAWELEMENTSINSTANCEDBASEINSTANCEEXT:
  case CommandId::ID_GLDRAWELEMENTSINSTANCEDBASEVERTEX:
  case CommandId::ID_GLDRAWELEMENTSINSTANCEDBASEVERTEXEXT:
  case CommandId::ID_GLDRAWELEMENTSINSTANCEDBASEVERTEXOES:
  case CommandId::ID_GLDRAWELEMENTSINSTANCEDBASEVERTEXBASEINSTANCE:
  case CommandId::ID_GLDRAWELEMENTSINSTANCEDBASEVERTEXBASEINSTANCEEXT:
  case CommandId::ID_GLDRAWMESHARRAYSSUN:
  case CommandId::ID_GLDRAWMESHTASKSEXT:
  case CommandId::ID_GLDRAWMESHTASKSNV:
  case CommandId::ID_GLDRAWMESHTASKSINDIRECTEXT:
  case CommandId::ID_GLDRAWMESHTASKSINDIRECTNV:
  case CommandId::ID_GLDRAWRANGEELEMENTARRAYAPPLE:
  case CommandId::ID_GLDRAWRANGEELEMENTARRAYATI:
  case CommandId::ID_GLDRAWRANGEELEMENTS:
  case CommandId::ID_GLDRAWRANGEELEMENTSEXT:
  case CommandId::ID_GLDRAWRANGEELEMENTSBASEVERTEX:
  case CommandId::ID_GLDRAWRANGEELEMENTSBASEVERTEXEXT:
  case CommandId::ID_GLDRAWRANGEELEMENTSBASEVERTEXOES:
  case CommandId::ID_GLMULTIDRAWARRAYS:
  case CommandId::ID_GLMULTIDRAWARRAYSEXT:
  case CommandId::ID_GLMULTIDRAWARRAYSINDIRECT:
  case CommandId::ID_GLMULTIDRAWARRAYSINDIRECTAMD:
  case CommandId::ID_GLMULTIDRAWARRAYSINDIRECTEXT:
  case CommandId::ID_GLMULTIDRAWELEMENTARRAYAPPLE:
  case CommandId::ID_GLMULTIDRAWELEMENTSBASEVERTEX:
  case CommandId::ID_GLMULTIDRAWELEMENTSBASEVERTEXEXT:
  case CommandId::ID_GLMULTIDRAWELEMENTSINDIRECT:
  case CommandId::ID_GLMULTIDRAWELEMENTSINDIRECTAMD:
  case CommandId::ID_GLMULTIDRAWELEMENTSINDIRECTEXT:
  case CommandId::ID_GLMULTIDRAWMESHTASKSINDIRECTEXT:
  case CommandId::ID_GLMULTIDRAWMESHTASKSINDIRECTNV:
  case CommandId::ID_GLMULTIDRAWMESHTASKSINDIRECTCOUNTEXT:
  case CommandId::ID_GLMULTIDRAWMESHTASKSINDIRECTCOUNTNV:
  case CommandId::ID_GLMULTIDRAWRANGEELEMENTARRAYAPPLE:
  case CommandId::ID_GLDRAWTRANSFORMFEEDBACK:
  case CommandId::ID_GLDRAWTRANSFORMFEEDBACKEXT:
  case CommandId::ID_GLDRAWTRANSFORMFEEDBACKNV:
  case CommandId::ID_GLDRAWTRANSFORMFEEDBACKINSTANCED:
  case CommandId::ID_GLDRAWTRANSFORMFEEDBACKINSTANCEDEXT:
  case CommandId::ID_GLDRAWTRANSFORMFEEDBACKSTREAM:
  case CommandId::ID_GLDRAWTRANSFORMFEEDBACKSTREAMINSTANCED:
    return true;
  default:
    return false;
  }
}

GLint GetInteger(GLenum parameter) {
  GLint value = 0;
  Real(g_DispatchTable.glGetIntegerv)(parameter, &value);
  return value;
}

bool IsCompilingDisplayList(std::pair<int, int> version) {
  return version.first != 0 && CompatibilityContext(version) && GetInteger(GL_LIST_INDEX) != 0;
}

uint64_t CurrentShareGroup() {
  return ShareGroupService::Get().GroupFor(CurrentContext());
}

GLenum FirstDrawBuffer() {
  const GLint count = GetInteger(GL_MAX_DRAW_BUFFERS);
  for (GLint i = 0; i < count; ++i) {
    const auto buffer = static_cast<GLenum>(GetInteger(GL_DRAW_BUFFER0 + i));
    if (buffer != GL_NONE) {
      return buffer;
    }
  }
  return GL_NONE;
}

GLenum DefaultColorBuffer(GLenum drawBuffer) {
  // glDrawBuffer can select multiple buffers with one enum; glReadBuffer needs an individual one.
  switch (drawBuffer) {
  case GL_FRONT:
  case GL_FRONT_AND_BACK:
  case GL_LEFT:
    return GL_FRONT_LEFT;
  case GL_BACK:
    return GL_BACK_LEFT;
  case GL_RIGHT:
    return GL_FRONT_RIGHT;
  default:
    return drawBuffer;
  }
}

const char* DefaultFramebufferSize(GLint& width, GLint& height) {
  const auto current =
      ThreadContextService::Capture(ThreadContextService::Get().CurrentEntryPoint());
  if (current.EntryPoint == ThreadContextService::MakeCurrentEntryPoint::Glx) {
    if (current.Drawable == 0 || current.Drawable != current.ReadDrawable) {
      return "the current draw and read drawables differ or are missing";
    }
    auto* display = GlxDrawableService::Get().GetDisplay();
    const auto query = Real(g_DispatchTable.glXQueryDrawable);
    unsigned drawableWidth = 0;
    unsigned drawableHeight = 0;
    query(display, current.Drawable, GLX_WIDTH, &drawableWidth);
    query(display, current.Drawable, GLX_HEIGHT, &drawableHeight);
    constexpr auto maxSize = static_cast<unsigned>(std::numeric_limits<GLint>::max());
    if (drawableWidth > maxSize || drawableHeight > maxSize) {
      return "the current drawable has an unsupported size";
    }
    width = static_cast<GLint>(drawableWidth);
    height = static_cast<GLint>(drawableHeight);
  } else {
    if (current.Dc == nullptr || current.Dc != current.ReadDc) {
      return "the current draw and read DCs differ or are missing";
    }
    if (!GetWindowClientSize(current.Dc, width, height)) {
      return "the current draw DC is not a window with a readable client area";
    }
  }
  return nullptr;
}

std::string ColorOutputName(GLuint framebuffer, GLenum buffer) {
  std::ostringstream name;
  if (framebuffer == 0) {
    name << "default framebuffer buffer 0x" << std::uppercase << std::hex << buffer;
  } else {
    name << "color attachment " << buffer - GL_COLOR_ATTACHMENT0;
  }
  return name.str();
}

std::string ColorComponentTypeName(GLenum type) {
  switch (type) {
  case GL_FLOAT:
    return "GL_FLOAT";
  case GL_INT:
    return "GL_INT";
  case GL_UNSIGNED_INT:
    return "GL_UNSIGNED_INT";
  case GL_SIGNED_NORMALIZED:
    return "GL_SIGNED_NORMALIZED";
  case GL_UNSIGNED_NORMALIZED:
    return "GL_UNSIGNED_NORMALIZED";
  default: {
    std::ostringstream name;
    name << "0x" << std::uppercase << std::hex << type;
    return name.str();
  }
  }
}

class ScopedDrawReadback {
public:
  ScopedDrawReadback(GLuint framebuffer, GLenum buffer)
      : m_SavedFramebuffer(static_cast<GLuint>(GetInteger(GL_READ_FRAMEBUFFER_BINDING))) {
    Real(g_DispatchTable.glBindFramebuffer)(GL_READ_FRAMEBUFFER, framebuffer);
    m_SavedReadBuffer = static_cast<GLenum>(GetInteger(GL_READ_BUFFER));
    Real(g_DispatchTable.glReadBuffer)(buffer);
  }

  ScopedDrawReadback(const ScopedDrawReadback&) = delete;
  ScopedDrawReadback& operator=(const ScopedDrawReadback&) = delete;

  ~ScopedDrawReadback() {
    const auto setPack = Real(g_DispatchTable.glPixelStorei);
    if (m_ReverseRowOrder != 0) {
      setPack(GL_PACK_REVERSE_ROW_ORDER_ANGLE, m_ReverseRowOrder);
    }
    if (m_InvertRows != 0) {
      setPack(GL_PACK_INVERT_MESA, m_InvertRows);
    }
    // The read selector belongs to the target framebuffer, which is still bound.
    Real(g_DispatchTable.glReadBuffer)(m_SavedReadBuffer);
    Real(g_DispatchTable.glBindFramebuffer)(GL_READ_FRAMEBUFFER, m_SavedFramebuffer);
  }

  void SetNormalPackRowOrder(const CurrentContextExtensions& extensions) {
    m_InvertRows = extensions.Has("GL_MESA_pack_invert") ? GetInteger(GL_PACK_INVERT_MESA) : 0;
    m_ReverseRowOrder = extensions.Has("GL_ANGLE_pack_reverse_row_order")
                            ? GetInteger(GL_PACK_REVERSE_ROW_ORDER_ANGLE)
                            : 0;
    const auto setPack = Real(g_DispatchTable.glPixelStorei);
    if (m_InvertRows != 0) {
      setPack(GL_PACK_INVERT_MESA, 0);
    }
    if (m_ReverseRowOrder != 0) {
      setPack(GL_PACK_REVERSE_ROW_ORDER_ANGLE, 0);
    }
  }

private:
  GLuint m_SavedFramebuffer;
  GLenum m_SavedReadBuffer;
  GLint m_InvertRows{};
  GLint m_ReverseRowOrder{};
};

} // namespace

struct RenderTargetsDumpLayer::DrawTarget {
  GLuint Framebuffer{};
  GLenum Buffer{};
  GLenum ObjectType{};
  GLenum ComponentType{};
  GLint RedBits{};
  GLint GreenBits{};
  GLint BlueBits{};
  GLint AlphaBits{};
  GLint Width{};
  GLint Height{};

  GLint GetAttachmentParameter(GLenum parameter) const {
    GLint value = 0;
    Real(g_DispatchTable.glGetFramebufferAttachmentParameteriv)(GL_DRAW_FRAMEBUFFER, Buffer,
                                                                parameter, &value);
    return value;
  }
};

RenderTargetsDumpLayer::RenderTargetsDumpLayer(const BitRange& frames, const BitRange& draws)
    : Layer("RenderTargetsDump"), m_Frames(frames), m_Draws(draws) {
  GITS_ASSERT(!frames.empty() && !draws.empty(),
              "OpenGL.Player.RenderTargetsDump is enabled. Specify both Frames and Draws "
              "or set OpenGL.Player.RenderTargetsDump.Enabled to false.");

  const auto& player = Configurator::Get().common.player;
  m_DumpPath = player.outputDir.empty() ? player.streamDir / "gitsScreenshots" / "gitsPlayer"
                                        : player.outputDir;
  std::filesystem::create_directories(m_DumpPath);
  m_FrameEndSubscription = MessageBus::get().subscribe(
      {PUBLISHER_PLAYER, TOPIC_FRAME_END}, [this](Topic, const MessagePtr& message) {
        m_Frame = static_cast<const FrameEndMessage&>(*message).getFrameNumber() + 1;
        m_Draw = 0;
      });
  m_PlaybackEndSubscription =
      MessageBus::get().subscribe({PUBLISHER_PLAYER, TOPIC_END}, [this](Topic, const MessagePtr&) {
        if (m_Matched == 0) {
          LOG_ERROR << "OpenGL draw dump failed: no draws matched the requested frame and draw "
                       "ranges";
        } else if (m_Written != m_Matched) {
          LOG_ERROR << "OpenGL draw dump incomplete: wrote " << m_Written << " of " << m_Matched
                    << " matched draws; " << m_Matched - m_Written << " failed";
        }
      });
}

RenderTargetsDumpLayer::~RenderTargetsDumpLayer() {
  MessageBus::get().unsubscribe(m_FrameEndSubscription);
  MessageBus::get().unsubscribe(m_PlaybackEndSubscription);
}

void RenderTargetsDumpLayer::Post(Command& command) {
  if (command.m_Skip || (command.m_Key & STATE_RESTORE_KEY_MASK) != 0 || !m_Frames[m_Frame] ||
      !IsDraw(command.GetId())) {
    return;
  }
  const auto version = CurrentContextGLVersion();
  if (IsCompilingDisplayList(version)) {
    return;
  }
  if (m_Draws[++m_Draw]) {
    ++m_Matched;
    if (Dump(command.m_Key, version)) {
      ++m_Written;
    }
  }
}

void RenderTargetsDumpLayer::Post(glDeleteTexturesCommand& command) {
  if (!command.m_Skip) {
    RememberDeleted(GL_TEXTURE, command.m_textures.Value);
  }
}

void RenderTargetsDumpLayer::Post(glDeleteTexturesEXTCommand& command) {
  if (!command.m_Skip) {
    RememberDeleted(GL_TEXTURE, command.m_textures.Value);
  }
}

void RenderTargetsDumpLayer::Post(glDeleteRenderbuffersCommand& command) {
  if (!command.m_Skip) {
    RememberDeleted(GL_RENDERBUFFER, command.m_renderbuffers.Value);
  }
}

void RenderTargetsDumpLayer::Post(glDeleteRenderbuffersEXTCommand& command) {
  if (!command.m_Skip) {
    RememberDeleted(GL_RENDERBUFFER, command.m_renderbuffers.Value);
  }
}

void RenderTargetsDumpLayer::Post(glDeleteRenderbuffersOESCommand& command) {
  if (!command.m_Skip) {
    RememberDeleted(GL_RENDERBUFFER, command.m_renderbuffers.Value);
  }
}

void RenderTargetsDumpLayer::RememberDeleted(GLenum type, const std::vector<GLuint>& names) {
  if (names.empty()) {
    return;
  }
  const auto group = CurrentShareGroup();
  for (GLuint name : names) {
    if (name != 0) {
      m_DeletedNames.emplace(group, type, name);
      if (type == GL_TEXTURE) {
        m_TextureTargets.erase({group, name});
      }
    }
  }
}

void RenderTargetsDumpLayer::RememberTextureTarget(const Command& command,
                                                   GLuint name,
                                                   GLenum target) {
  if (command.m_Skip || name == 0) {
    return;
  }
  const auto key = std::pair{CurrentShareGroup(), name};
  // Don't cache a rejected bind of an unused name, or replace an existing target.
  if (!m_TextureTargets.contains(key) && Real(g_DispatchTable.glIsTexture)(name)) {
    m_TextureTargets.emplace(key, target);
  }
}

void RenderTargetsDumpLayer::Post(glBindTextureCommand& command) {
  RememberTextureBinding(command, command.m_texture.Value, command.m_target.Value);
}

void RenderTargetsDumpLayer::Post(glBindTextureEXTCommand& command) {
  RememberTextureBinding(command, command.m_texture.Value, command.m_target.Value);
}

void RenderTargetsDumpLayer::Post(glBindMultiTextureEXTCommand& command) {
  RememberTextureBinding(command, command.m_texture.Value, command.m_target.Value);
}

void RenderTargetsDumpLayer::RememberTextureBinding(const Command& command,
                                                    GLuint name,
                                                    GLenum target) {
  if (command.m_Skip || name == 0) {
    return;
  }
  if (IsCompilingDisplayList(CurrentContextGLVersion()) && GetInteger(GL_LIST_MODE) == GL_COMPILE) {
    return;
  }
  RememberTextureTarget(command, name, target);
}

void RenderTargetsDumpLayer::Post(glCreateTexturesCommand& command) {
  for (GLuint name : command.m_textures.Value) {
    RememberTextureTarget(command, name, command.m_target.Value);
  }
}

void RenderTargetsDumpLayer::CheckTextureNameBeforeCall(const Command& command, GLuint name) {
  m_TextureNameWasUnused = !command.m_Skip && name != 0 && !Real(g_DispatchTable.glIsTexture)(name);
}

void RenderTargetsDumpLayer::RememberCreatedTextureTarget(const Command& command,
                                                          GLuint name,
                                                          GLenum target) {
  // An existing texture still passes glIsTexture after a rejected call.
  if (!command.m_Skip && m_TextureNameWasUnused && Real(g_DispatchTable.glIsTexture)(name)) {
    const bool cubeFace =
        target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
    // Confirmed creation supersedes any target cached by a rejected bind.
    m_TextureTargets.insert_or_assign({CurrentShareGroup(), name},
                                      cubeFace ? GL_TEXTURE_CUBE_MAP : target);
  }
}

void RenderTargetsDumpLayer::Pre(glTextureViewCommand& command) {
  CheckTextureNameBeforeCall(command, command.m_texture.Value);
}

void RenderTargetsDumpLayer::Post(glTextureViewCommand& command) {
  RememberCreatedTextureTarget(command, command.m_texture.Value, command.m_target.Value);
}

void RenderTargetsDumpLayer::Pre(glTextureViewEXTCommand& command) {
  CheckTextureNameBeforeCall(command, command.m_texture.Value);
}

void RenderTargetsDumpLayer::Post(glTextureViewEXTCommand& command) {
  RememberCreatedTextureTarget(command, command.m_texture.Value, command.m_target.Value);
}

void RenderTargetsDumpLayer::Pre(glTextureViewOESCommand& command) {
  CheckTextureNameBeforeCall(command, command.m_texture.Value);
}

void RenderTargetsDumpLayer::Post(glTextureViewOESCommand& command) {
  RememberCreatedTextureTarget(command, command.m_texture.Value, command.m_target.Value);
}

const char* RenderTargetsDumpLayer::SelectTarget(std::pair<int, int> version, DrawTarget& target) {
  if (!GlVersionAtLeast(version, 3, 0)) {
    return "requires a current OpenGL 3.0 or newer context";
  }
  target.Framebuffer = static_cast<GLuint>(GetInteger(GL_DRAW_FRAMEBUFFER_BINDING));
  auto& table = g_DispatchTable;
  if (Real(table.glCheckFramebufferStatus)(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
    return "the draw framebuffer is incomplete";
  }
  if (GetInteger(GL_SAMPLE_BUFFERS) != 0) {
    return "multisampled framebuffers are not supported";
  }

  const GLenum drawBuffer = FirstDrawBuffer();
  if (drawBuffer == GL_NONE) {
    return "the draw framebuffer has no active color output";
  }
  target.Buffer = target.Framebuffer == 0 ? DefaultColorBuffer(drawBuffer) : drawBuffer;
  target.ObjectType =
      static_cast<GLenum>(target.GetAttachmentParameter(GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE));
  if (target.ObjectType == GL_NONE) {
    return "the selected color buffer does not exist";
  }
  target.ComponentType =
      static_cast<GLenum>(target.GetAttachmentParameter(GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE));
  target.RedBits = target.GetAttachmentParameter(GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE);
  target.GreenBits = target.GetAttachmentParameter(GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE);
  target.BlueBits = target.GetAttachmentParameter(GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE);
  target.AlphaBits = target.GetAttachmentParameter(GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE);
  return nullptr;
}

const char* RenderTargetsDumpLayer::ResolveTargetSize(std::pair<int, int> version,
                                                      DrawTarget& target) const {
  if (target.Framebuffer == 0) {
    return DefaultFramebufferSize(target.Width, target.Height);
  }
  if (!GlVersionAtLeast(version, 4, 5) &&
      (!GlVersionAtLeast(version, 3, 2) ||
       !CurrentContextHasExtension(version, "GL_ARB_direct_state_access"))) {
    return "offscreen attachments require OpenGL 4.5 or GL_ARB_direct_state_access";
  }
  const auto type = target.ObjectType;
  if (type != GL_TEXTURE && type != GL_RENDERBUFFER) {
    return "the selected color output has no texture or renderbuffer attached";
  }
  const auto object =
      static_cast<GLuint>(target.GetAttachmentParameter(GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME));
  auto& table = g_DispatchTable;
  // An unbound framebuffer can retain a deleted attachment even after its name is reused.
  const auto group = CurrentShareGroup();
  if (m_DeletedNames.contains({group, type, object}) ||
      !(type == GL_TEXTURE ? Real(table.glIsTexture)(object)
                           : Real(table.glIsRenderbuffer)(object))) {
    return "the attachment's object name was deleted or reused; its size cannot be queried safely";
  }
  if (type == GL_TEXTURE) {
    if (target.GetAttachmentParameter(GL_FRAMEBUFFER_ATTACHMENT_LAYERED) != GL_FALSE ||
        target.GetAttachmentParameter(GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE) != GL_NONE) {
      return "layered and cube-map attachments are not supported";
    }
    // Some drivers reject the GL_TEXTURE_TARGET query even with direct state access.
    const auto textureTarget = m_TextureTargets.find({group, object});
    if (textureTarget == m_TextureTargets.end()) {
      return "the attachment's texture target is unknown";
    }
    const GLint level = target.GetAttachmentParameter(GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL);
    const auto getLevel = Real(table.glGetTextureLevelParameteriv);
    getLevel(object, level, GL_TEXTURE_WIDTH, &target.Width);
    if (textureTarget->second == GL_TEXTURE_1D_ARRAY) {
      target.Height = 1;
    } else {
      getLevel(object, level, GL_TEXTURE_HEIGHT, &target.Height);
    }
  } else {
    const auto getRenderbuffer = Real(table.glGetNamedRenderbufferParameteriv);
    getRenderbuffer(object, GL_RENDERBUFFER_WIDTH, &target.Width);
    getRenderbuffer(object, GL_RENDERBUFFER_HEIGHT, &target.Height);
  }
  return nullptr;
}

const char* RenderTargetsDumpLayer::ReadTarget(const DrawTarget& target,
                                               std::pair<int, int> version,
                                               uint8_t* pixels) {
  auto& table = g_DispatchTable;
  const CurrentContextExtensions extensions(version);
  if (CompatibilityContext(version)) {
    const bool imaging = extensions.Has("GL_ARB_imaging");
    const auto isEnabled = Real(table.glIsEnabled);
    if ((imaging || extensions.Has("GL_EXT_histogram")) &&
        (isEnabled(GL_HISTOGRAM) || isEnabled(GL_MINMAX))) {
      return "histogram or min/max pixel transfer is enabled; readback would change replay state";
    }
    if ((imaging || extensions.Has("GL_EXT_convolution")) &&
        (isEnabled(GL_CONVOLUTION_2D) || isEnabled(GL_SEPARABLE_2D))) {
      return "2D convolution pixel transfer is enabled";
    }
  }
  ScopedDrawReadback readback(target.Framebuffer, target.Buffer);
  if (Real(table.glCheckFramebufferStatus)(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
    return "the read framebuffer is incomplete";
  }
  readback.SetNormalPackRowOrder(extensions);
  ReadFramebufferPixels(
      table, version, true,
      [&](GLuint buffer) { Real(table.glBindBuffer)(GL_PIXEL_PACK_BUFFER, buffer); }, target.Width,
      target.Height, pixels);
  return nullptr;
}

bool RenderTargetsDumpLayer::Dump(GITSKey key, std::pair<int, int> version) {
  std::ostringstream labelStream;
  labelStream << "OpenGL RenderTargetsDump: frame " << m_Frame << ", draw " << m_Draw << " (key "
              << key << ')';
  const auto label = labelStream.str();
  const auto fail = [&label](std::string_view reason) {
    LOG_ERROR << label << " not dumped: " << reason;
    return false;
  };
  DrawTarget target;
  if (const char* reason = SelectTarget(version, target)) {
    return fail(reason);
  }
  if (target.ComponentType != GL_UNSIGNED_NORMALIZED || target.RedBits > 8 ||
      target.GreenBits > 8 || target.BlueBits > 8 || target.AlphaBits > 8) {
    std::ostringstream reason;
    reason << ColorOutputName(target.Framebuffer, target.Buffer) << " has component type "
           << ColorComponentTypeName(target.ComponentType) << " and RGBA bit widths "
           << target.RedBits << '/' << target.GreenBits << '/' << target.BlueBits << '/'
           << target.AlphaBits << "; expected unsigned normalized components of up to 8 bits";
    return fail(reason.str());
  }
  if (const char* reason = ResolveTargetSize(version, target)) {
    return fail(reason);
  }
  if (target.Width <= 0 || target.Height <= 0 ||
      static_cast<uint64_t>(target.Width) * target.Height * 4 > std::numeric_limits<int>::max()) {
    return fail("the color output has an unsupported size");
  }

  std::vector<uint8_t> pixels(static_cast<size_t>(target.Width) * target.Height * 4);
  if (const char* reason = ReadTarget(target, version, pixels.data())) {
    return fail(reason);
  }

  std::ostringstream name;
  name << "frame" << std::setfill('0') << std::setw(8) << m_Frame << "_draw" << std::setw(8)
       << m_Draw;
  const auto path = m_DumpPath / name.str();
  if (!WriteFramebufferImage(path, ImageFormat::PNG, target.Width, target.Height, pixels)) {
    LOG_ERROR << label << " failed to write " << path.string() << ".png";
    return false;
  }
  LOG_INFO << label << " wrote " << path.string() << ".png (" << target.Width << 'x'
           << target.Height << ", " << ColorOutputName(target.Framebuffer, target.Buffer) << ')';
  return true;
}

} // namespace gits::opengl

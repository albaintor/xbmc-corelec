/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererVideoProcessorGLES.h"

#include "ServiceBroker.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "cores/VideoPlayer/DVDCodecs/Video/AddonVideoProcessor.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecProcessor.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/EGLFence.h"
#include "utils/GLUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
#if defined(HAS_LIBAMCODEC)
#include "windowing/amlogic/WinSystemAmlogicGLESContext.h"
#else
#include "windowing/linux/WinSystemEGL.h"
#endif

#include <algorithm>
#include <limits>
#include <utility>

#include <drm_fourcc.h>

using namespace KODI::UTILS::EGL;

namespace
{
#if defined(HAS_LIBAMCODEC)
using CWinSystem = KODI::WINDOWING::AML::CWinSystemAmlogicGLESContext;
#else
using CWinSystem = KODI::WINDOWING::LINUX::CWinSystemEGL;
#endif

void BindFiltered(GLuint texture, GLint filter)
{
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}
} // namespace

void CRendererVideoProcessorGLES::Register()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_VIDEOPROCESSOR)->SetVisible(true);
  CDVDVideoCodecProcessor::Register(Describe);
  VIDEOPLAYER::CRendererFactory::RegisterRenderer(
      "addon_processor",
      [](CVideoBuffer* buffer) -> CBaseRenderer*
      {
        return dynamic_cast<CVideoBufferProcessed*>(buffer) ? new CRendererVideoProcessorGLES()
                                                            : nullptr;
      });
}

bool CRendererVideoProcessorGLES::Describe(const VideoPicture& picture,
                                           VIDEO_PROCESSOR_STREAM& stream)
{
  stream.graphics = VIDEO_PROCESSOR_GRAPHICS_GLES;
#if !defined(HAS_LIBAMCODEC) // the graphics layer is SDR
  stream.display.hdr = CServiceBroker::GetWinSystem()->IsHDRDisplaySettingEnabled();
#endif

  auto* drm = dynamic_cast<CVideoBufferDRMPRIME*>(picture.videoBuffer);
  if (!drm)
    return CDVDVideoCodecProcessor::DescribePlanar(picture, stream);

  if (!drm->AcquireDescriptor())
    return false;

  const uint32_t fourcc = drm->IsValid() ? drm->GetDescriptor()->layers[0].format : 0;
  const bool supported =
      (fourcc == DRM_FORMAT_YUV420 || fourcc == DRM_FORMAT_NV12 || fourcc == DRM_FORMAT_P010) &&
      CanImport(*drm);
  drm->ReleaseDescriptor();

  // The decoder puts a pair of views side by side
  if (drm->GetWidth() == 2 * picture.iWidth)
  {
    stream.decoded.width = drm->GetWidth();
    stream.decoded.stereo = VIDEO_PROCESSOR_STEREO_LEFT_RIGHT;
  }

  stream.layout = fourcc == DRM_FORMAT_YUV420 ? VIDEO_PROCESSOR_LAYOUT_PLANAR
                                              : VIDEO_PROCESSOR_LAYOUT_SEMI_PLANAR;
  stream.bit_depth = fourcc == DRM_FORMAT_P010 ? 10 : 8;
  return supported;
}

bool CRendererVideoProcessorGLES::CanImport(const CVideoBufferDRMPRIME& buffer)
{
  const auto* winSystem = dynamic_cast<CWinSystem*>(CServiceBroker::GetWinSystem());
  return winSystem && CDRMPRIMETextureYUV::CanImport(winSystem->GetEGLDisplay(), buffer);
}

CRendererVideoProcessorGLES::CRendererVideoProcessorGLES() = default;

CRendererVideoProcessorGLES::~CRendererVideoProcessorGLES()
{
  glFinish(); // before the decoder gets its buffers back
  for (int i = 0; i < NUM_BUFFERS; ++i)
    DeleteTexture(i);

  // renderer destruction runs on the render thread with the GL context current
  if (m_processor)
    m_processor->ReleaseGraphics();
  m_texturePool.ReleaseAll();
  for (const Upload& upload : m_uploads)
    glDeleteTextures(3, upload.planes);
}

bool CRendererVideoProcessorGLES::Configure(const VideoPicture& picture,
                                            float fps,
                                            unsigned int orientation)
{
  const auto* buffer = dynamic_cast<CVideoBufferProcessed*>(picture.videoBuffer);
  const auto* winSystem = dynamic_cast<CWinSystem*>(CServiceBroker::GetWinSystem());
  if (!buffer || !winSystem)
    return false;

  m_processor = buffer->processor;
  m_sampleStart = {};
  m_drawn = m_originals = 0;
  const VIDEO_PROCESSOR_STREAM& stream = m_processor->GetStream();
  m_planar = stream.layout == VIDEO_PROCESSOR_LAYOUT_PLANAR;
  m_textureBits = m_planar ? static_cast<int>(stream.bit_depth) : 8;

  m_texturePool.Init(winSystem->GetEGLDisplay());
  for (auto& fence : m_fences)
    fence = std::make_unique<CEGLFence>(winSystem->GetEGLDisplay());

  // For each eye its own view of a 3D picture
  m_iFlags = GetFlagsStereoMode(picture.stereoMode);
  return CLinuxRendererGLES::Configure(picture, fps, orientation);
}

bool CRendererVideoProcessorGLES::ConfigChanged(const VideoPicture& picture)
{
  const auto* buffer = dynamic_cast<CVideoBufferProcessed*>(picture.videoBuffer);
  return !buffer || buffer->processor != m_processor;
}

#if defined(HAS_LIBAMCODEC)
bool CRendererVideoProcessorGLES::HasOwnRate() const
{
  return m_processor && m_processor->HasOwnRate();
}
#endif

EShaderFormat CRendererVideoProcessorGLES::GetShaderFormat()
{
  // SHADER_YV12_10 only selects sampling of the red channel, UploadTexture() sets the depth
  return m_planar ? SHADER_YV12_10 : SHADER_NV12_RRG;
}

bool CRendererVideoProcessorGLES::CreateTexture(int index)
{
  DeleteTexture(index);

  YuvImage& image = m_buffers[index].image;
  image = {};
  image.width = m_sourceWidth;
  image.height = m_sourceHeight;
  image.cshift_x = image.cshift_y = 1;

  for (int i = 0; i < YuvImage::MAX_PLANES; ++i)
  {
    CYuvPlane& plane = m_buffers[index].fields[FIELD_FULL][i];
    plane = {};
    plane.texwidth = m_sourceWidth >> (i ? 1 : 0);
    plane.texheight = m_sourceHeight >> (i ? 1 : 0);
    plane.pixpertex_x = plane.pixpertex_y = 1;
  }
  // RenderUpdate() skips a buffer without a texture, UploadTexture() sets the real one
  m_buffers[index].fields[FIELD_FULL][0].id = std::numeric_limits<GLuint>::max();
  return true;
}

void CRendererVideoProcessorGLES::DeleteTexture(int index)
{
  ReleaseBuffer(index);
  for (CYuvPlane& plane : m_buffers[index].fields[FIELD_FULL])
    plane.id = 0;
}

void CRendererVideoProcessorGLES::SetProcessorPresentation(int index, double position, uint64_t tick)
{
  m_clockIndex = index;
  m_clockPosition = position;
  m_clockTick = tick;
}

bool CRendererVideoProcessorGLES::UploadTexture(int index)
{
  CPictureBuffer& buf = m_buffers[index];
  const auto* buffer = dynamic_cast<CVideoBufferProcessed*>(buf.videoBuffer);
  if (!buffer)
    return false;

  CalculateTextureSourceRects(index, YuvImage::MAX_PLANES);

  // Shown again, for the other eye or while paused
  const bool clocked = buffer->displayClockDuration > 0.0 && m_clockIndex == index;
  if (buf.loaded && m_renderedIndex == index && (!clocked || m_renderedTick == m_clockTick))
    return true;

  VIDEO_PROCESSOR_TEXTURES current = {};
  VIDEO_PROCESSOR_TEXTURES next = {};
  if (!GetTextures(*buffer->current, current))
    return false;
  const bool complete = !buffer->next || GetTextures(*buffer->next, next);

  // They have the filter of the scaling method when they were shown unprocessed
  for (const VIDEO_PROCESSOR_TEXTURES* textures : {&current, &next})
  {
    for (const uintptr_t plane : textures->planes)
    {
      if (plane)
        BindFiltered(static_cast<GLuint>(plane), GL_LINEAR);
    }
  }
  glBindTexture(GL_TEXTURE_2D, 0);

  const double position = clocked ? m_clockPosition : buffer->position;
  const bool endpoint = clocked && complete && buffer->next && position >= 0.999;
  // Even a failed add-on render can have submitted GPU reads of the source.
  m_rendered[index] = true;
  VIDEO_PROCESSOR_TEXTURES output = endpoint ? next : current;
  const bool rendered =
      complete && m_processor->Render(current, buffer->next ? &next : nullptr, position, output);
  VerifyGLState();
  // The display stays in the mode of the output, and no shader converts the source to it
  if (!rendered &&
      (m_processor->GetOutput().format.stereo != m_processor->GetStream().decoded.stereo ||
       (m_passthroughHDR &&
        buffer->output.color_transfer != buffer->current->picture.color_transfer)))
    return false;

  if (!m_planar)
    output.planes[2] = output.planes[1];
  SetBufferColor(buf, rendered ? buffer->output
                               : endpoint ? buffer->next->picture : buffer->current->picture);

  const GLint filter = m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR;
  for (int i = 0; i < YuvImage::MAX_PLANES; ++i)
  {
    buf.fields[FIELD_FULL][i].id = static_cast<GLuint>(output.planes[i]);
    BindFiltered(buf.fields[FIELD_FULL][i].id, filter);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  VerifyGLState();

  buf.m_srcTextureBits = rendered ? 8 : m_textureBits;
  buf.loaded = true;
  m_renderedIndex = index;
  m_renderedTick = clocked ? m_clockTick : 0;
  // Count each video output once, even when both eyes are drawn.
  const auto now = std::chrono::steady_clock::now();
  if (!m_drawn)
    m_sampleStart = now;
  const double seconds = std::chrono::duration<double>(now - m_sampleStart).count();
  if (seconds >= 5.0)
  {
    CLog::Log(LOGINFO,
              "Video processor source={:.3f} target={:.3f} mode={:.3f} draws/s={:.2f} originals={}",
              m_processor->GetStream().decoded.fps, m_processor->GetOutput().format.fps,
              CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS(), m_drawn / seconds,
              m_originals);
    m_sampleStart = now;
    m_drawn = m_originals = 0;
  }
  ++m_drawn;
  if (!rendered)
    ++m_originals;
  return true;
}

bool CRendererVideoProcessorGLES::GetTextures(const VideoProcessorSource& source,
                                              VIDEO_PROCESSOR_TEXTURES& textures)
{
  textures.id = source.id;
  textures.pts = source.picture.pts;
  textures.max_cll = source.GetMaxCll();
  textures.max_fall = source.GetMaxFall();
  textures.scale = m_textureBits > 8 ? 65535.0f / static_cast<float>((1 << m_textureBits) - 1) : 1;

  const CDRMPRIMETextureYUV* texture = nullptr;
  if (auto* drm = dynamic_cast<CVideoBufferDRMPRIME*>(source.picture.videoBuffer))
  {
    texture = m_texturePool.GetYUV(drm);
    for (int i = 0; texture && i < texture->GetNumPlanes(); ++i)
      textures.planes[i] = texture->GetTexture(i);
#if defined(HAS_LIBAMCODEC)
    if (!texture || !texture->GetPackedBytes(1))
#endif
      return texture != nullptr;
  }

  // Replace the older one of the two
  auto upload = std::ranges::find(m_uploads, source.id, &Upload::id);
  if (upload == m_uploads.end())
  {
    upload = std::ranges::min_element(m_uploads, {}, &Upload::id);
#if defined(HAS_LIBAMCODEC)
    if (texture ? !Unpack(*texture, *upload) : !UploadSource(source, *upload))
      return false;
    upload->id = source.id;
#else
    if (!UploadSource(source, *upload))
      return false;
#endif
  }
  for (int i = 0; i < YuvImage::MAX_PLANES; ++i)
  {
    if (upload->planes[i])
      textures.planes[i] = upload->planes[i];
  }
  return true;
}

#if defined(HAS_LIBAMCODEC)
bool CRendererVideoProcessorGLES::Unpack(const CDRMPRIMETextureYUV& texture, Upload& upload)
{
  const bool deep = texture.GetSourceFormat() == DRM_FORMAT_P010;
  for (int i = 0; i < texture.GetNumPlanes(); ++i)
  {
    if (texture.GetPackedBytes(i) == 0)
      continue;
    const CPackedPlaneGLES::Plane plane = {texture.GetTexture(i),
                                           texture.GetPackedBytes(i),
                                           deep && i > 0 ? 4 : 2,
                                           deep,
                                           texture.GetTextureSize().Width() >> (i ? 1 : 0),
                                           texture.GetTextureSize().Height() >> (i ? 1 : 0)};
    if (!m_packedPlane.Unpack(plane, upload.planes[i]))
      return false;
  }
  return true;
}
#endif

bool CRendererVideoProcessorGLES::UploadSource(const VideoProcessorSource& source, Upload& upload)
{
  uint8_t* data[YuvImage::MAX_PLANES] = {};
  int strides[YuvImage::MAX_PLANES] = {};
  source.picture.videoBuffer->GetPlanes(data);
  source.picture.videoBuffer->GetStrides(strides);

#if defined(GL_R16_EXT)
  const GLint internalFormat = m_textureBits > 8 ? GL_R16_EXT : GL_LUMINANCE;
#else
  const GLint internalFormat = GL_LUMINANCE;
#endif
  const GLenum format = m_textureBits > 8 ? GL_RED : GL_LUMINANCE;
  const GLenum type = m_textureBits > 8 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;

  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  for (int i = 0; i < YuvImage::MAX_PLANES; ++i)
  {
    if (!data[i])
      return false;

    CYuvPlane plane;
    plane.texwidth = i ? (source.picture.iWidth + 1) / 2 : source.picture.iWidth;
    plane.texheight = i ? (source.picture.iHeight + 1) / 2 : source.picture.iHeight;
    if (!upload.planes[i])
    {
      glGenTextures(1, &upload.planes[i]);
      BindFiltered(upload.planes[i], GL_LINEAR);
      glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, plane.texwidth, plane.texheight, 0, format,
                   type, nullptr);
    }
    plane.id = upload.planes[i];
    LoadPlane(plane, format, plane.texwidth, plane.texheight, strides[i], m_textureBits > 8 ? 2 : 1,
              data[i]);
  }
  VerifyGLState();

  upload.id = source.id;
  return true;
}

void CRendererVideoProcessorGLES::AfterRenderHook(int index)
{
  // No fence before the frame is complete: it can make the driver draw what there is so far, without
  // the GUI and maybe into a buffer that is still on the display
  m_rendered[index] = true;
}

bool CRendererVideoProcessorGLES::NeedBuffer(int index)
{
  // Called between two frames
  if (std::exchange(m_rendered[index], false))
  {
    m_fences[index]->DestroyFence();
    m_fences[index]->CreateFence();
    glFlush(); // it has to be signaled without a next frame
  }
  return m_fences[index] && !m_fences[index]->IsSignaled();
}

void CRendererVideoProcessorGLES::ReleaseBuffer(int index)
{
  if (m_renderedIndex == index)
    m_renderedIndex = -1;
  if (m_clockIndex == index)
    m_clockIndex = -1;
  // Called for a buffer that is still needed when the GUI is not rendered
  if (m_rendered[index] || (m_fences[index] && !m_fences[index]->IsSignaled()))
    glFinish();
  m_rendered[index] = false;
  if (m_fences[index])
    m_fences[index]->DestroyFence();
  CLinuxRendererGLES::ReleaseBuffer(index);
}

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DRMPRIMEEGL.h"
#if defined(HAS_LIBAMCODEC)
#include "PackedPlaneGLES.h"
#endif
#include "cores/VideoPlayer/VideoRenderers/LinuxRendererGLES.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>

namespace KODI::UTILS::EGL
{
class CEGLFence;
}

class CAddonVideoProcessor;
struct VIDEO_PROCESSOR_STREAM;
struct VIDEO_PROCESSOR_TEXTURES;
struct VideoProcessorSource;

/*!
 * \brief Shows the pictures that a video processing add-on renders from its source pictures.
 */
class CRendererVideoProcessorGLES : public CLinuxRendererGLES
{
public:
  static void Register();
  static bool Describe(const VideoPicture& picture, VIDEO_PROCESSOR_STREAM& stream);
  static bool CanImport(const CVideoBufferDRMPRIME& buffer);

  CRendererVideoProcessorGLES();
  ~CRendererVideoProcessorGLES() override;

  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override;
#if defined(HAS_LIBAMCODEC)
  bool IsProcessed() const override { return true; }
  bool HasOwnRate() const override;
#endif
  bool ConfigChanged(const VideoPicture& picture) override;
  void ReleaseBuffer(int index) override;
  bool NeedBuffer(int index) override;
  void SetProcessorPresentation(int index, double position, uint64_t tick) override;

protected:
  bool CreateTexture(int index) override;
  void DeleteTexture(int index) override;
  bool UploadTexture(int index) override;
  void AfterRenderHook(int index) override;
  EShaderFormat GetShaderFormat() override;

private:
  struct Upload
  {
    uint64_t id{0};
    GLuint planes[3]{};
  };

  bool GetTextures(const VideoProcessorSource& source, VIDEO_PROCESSOR_TEXTURES& textures);
  bool UploadSource(const VideoProcessorSource& source, Upload& upload);
#if defined(HAS_LIBAMCODEC)
  bool Unpack(const CDRMPRIMETextureYUV& texture, Upload& upload);
#endif

  std::shared_ptr<CAddonVideoProcessor> m_processor;
  bool m_planar{true};
  int m_textureBits{8}; //!< depth of source textures that need scaling, otherwise 8
  std::chrono::steady_clock::time_point m_sampleStart{};
  unsigned int m_drawn{0};
  unsigned int m_originals{0};
  int m_clockIndex{-1};
  double m_clockPosition{0.0};
  uint64_t m_clockTick{0};
  uint64_t m_renderedTick{0};
  int m_renderedIndex{-1}; //!< the add-on only keeps the textures of its latest picture

  //! The current and the next picture of a software decoder, or unpacked
  std::array<Upload, 2> m_uploads;
#if defined(HAS_LIBAMCODEC)
  CPackedPlaneGLES m_packedPlane;
#endif
  CDRMPRIMETexturePool m_texturePool;
  std::array<std::unique_ptr<KODI::UTILS::EGL::CEGLFence>, NUM_BUFFERS> m_fences;
  std::array<bool, NUM_BUFFERS> m_rendered{}; //!< since its fence
};

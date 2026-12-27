/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDVideoCodec.h"
#include "VideoProcessorSchedule.h"
#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/video_processor.h"
#include "cores/FFmpeg.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>

class CAddonVideoProcessor;

/*!
 * \brief A decoded picture, kept as long as an output picture needs it.
 */
struct VideoProcessorSource
{
  VideoProcessorSource() { picture.Reset(); }

  unsigned int GetMaxCll() const
  {
    return picture.hasLightMetadata ? picture.lightMetadata.MaxCLL : 0;
  }
  unsigned int GetMaxFall() const
  {
    return picture.hasLightMetadata ? picture.lightMetadata.MaxFALL : 0;
  }

  VideoPicture picture;
  uint64_t id{0};
};

/*!
 * \brief A picture that the add-ons render when it is due.
 *
 * It is its own pool, which deletes it with the last reference.
 */
class CVideoBufferProcessed : public CVideoBuffer, public IVideoBufferPool
{
public:
  CVideoBufferProcessed() : CVideoBuffer(0) { output.Reset(); }
  CVideoBuffer* Get() override { return this; }
  void Return(int id) override {}

  std::shared_ptr<CAddonVideoProcessor> processor;
  std::shared_ptr<const VideoProcessorSource> current;
  std::shared_ptr<const VideoProcessorSource> next; //!< not set when there is none
  double position{0.0};
  double displayClockDuration{0.0}; //!< source interval sampled by the display, 0 for scheduled outputs
  VideoPicture output; //!< the parameters of what the add-ons render
};

/*!
 * \brief Puts the video processing add-ons behind the decoder of a stream.
 *
 * Pictures that the add-ons or the renderer cannot process pass through unchanged.
 */
class CDVDVideoCodecProcessor : public CDVDVideoCodec
{
public:
  /*!
   * \brief Set the graphics system, layout and depth of a picture, and whether PQ can be shown.
   * \return false when the renderer cannot give its planes to an add-on
   */
  using Describe = bool (*)(const VideoPicture& picture, VIDEO_PROCESSOR_STREAM& stream);
  static bool DescribePlanar(const VideoPicture& picture, VIDEO_PROCESSOR_STREAM& stream);

  static void Register(Describe describe);

  CDVDVideoCodecProcessor(CProcessInfo& processInfo, Describe describe)
    : CDVDVideoCodec(processInfo),
      m_describe(describe)
  {
  }

  bool Open(CDVDStreamInfo& hints, CDVDCodecOptions& options) override;
  bool AddData(const DemuxPacket& packet) override;
  void Reset() override;
  VCReturn GetPicture(VideoPicture* picture) override;
  void SetSpeed(int speed) override;
  const char* GetName() override { return m_name.c_str(); }
  unsigned GetConvergeCount() override { return m_decoder->GetConvergeCount(); }
  unsigned GetAllowedReferences() override;
  int GetDataLevel() const override { return m_decoder->GetDataLevel(); }
  void SetCodecControl(int flags) override { m_decoder->SetCodecControl(flags); }
  void Reopen() override;
  double GetOutputFps() const override { return m_outputFps; }
  bool GetCodecStats(double& pts, int& droppedFrames, int& skippedPics) override
  {
    return m_decoder->GetCodecStats(pts, droppedFrames, skippedPics);
  }

private:
  VCReturn Fetch();
  VCReturn Process(VideoPicture* picture);
  bool IsPrefetched() const;
  void Clear();
  void UpdateOutputFps(const VideoPicture& picture);
  VIDEO_PROCESSOR_STEREO GetStereo(const VideoPicture& picture) const;
  bool IsOpenFor(const VideoPicture& picture) const;
  bool OpenProcessor(const VideoPicture& picture);
  void SetStream(const VideoPicture& picture, VIDEO_PROCESSOR_STREAM& stream) const;
#if defined(HAS_LIBAMCODEC)
  void OpenExpected(const CDVDStreamInfo& hints);
#endif
  bool IsPair() const;
  void Submit(const std::shared_ptr<VideoProcessorSource>& source);
  void Output(VideoPicture* picture);

  const Describe m_describe;
  std::unique_ptr<CDVDVideoCodec> m_decoder;
  std::string m_name;
  const char* m_codec{nullptr};
  FFmpegExtraData m_extraData;
  std::string m_stereoMode;
  double m_sourceFps{0.0};
  double m_outputFps{0.0}; //!< of the last picture that was returned, 0 for the source rate

  VideoProcessorSource m_format; //!< the picture that the add-ons were last opened for
  VIDEO_PROCESSOR_STEREO m_stereo{VIDEO_PROCESSOR_STEREO_NONE}; //!< and its 3D mode
  std::shared_ptr<CAddonVideoProcessor> m_processor;
  std::shared_ptr<CAddonVideoProcessor> m_expected; //!< opened before the first picture
  std::optional<CVideoProcessorSchedule> m_schedule; //!< set when the output rate differs
  std::shared_ptr<VideoProcessorSource> m_current;
  std::shared_ptr<VideoProcessorSource> m_next;
  bool m_paired{false};
  bool m_displayClocked{false};
  std::deque<VideoPicture> m_prefetched; //!< the outputs until enough of them are ahead
  bool m_started{false};
  bool m_offered{false}; //!< the add-ons have seen the packet that the decoder has no room for
  uint64_t m_lastId{0};
  bool m_interlaced{false};
  bool m_timed{false}; //!< the pictures have timestamps, which the output rate needs
  bool m_normalSpeed{true};
};

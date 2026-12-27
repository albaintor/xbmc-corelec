/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDVideoCodecProcessor.h"

#include "AddonVideoProcessor.h"
#include "DVDStreamInfo.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "rendering/RenderSystemTypes.h"
#include "utils/HDRCapabilities.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
#if defined(TARGET_LINUX) || defined(TARGET_FREEBSD)
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#endif
#if defined(HAS_LIBAMCODEC)
#include "utils/AMLUtils.h"
#endif

#include <algorithm>
#include <climits>
#include <utility>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/pixdesc.h>
}

namespace
{
VIDEO_PROCESSOR_COLOR GetColor(const VideoPicture& picture)
{
  VIDEO_PROCESSOR_COLOR color = {};
  color.space = static_cast<INPUTSTREAM_COLORSPACE>(picture.color_space);
  color.range =
      picture.color_range ? INPUTSTREAM_COLORRANGE_FULLRANGE : INPUTSTREAM_COLORRANGE_LIMITED;
  color.primaries = static_cast<INPUTSTREAM_COLORPRIMARIES>(picture.color_primaries);
  color.transfer = static_cast<INPUTSTREAM_COLORTRC>(picture.color_transfer);
  const AVMasteringDisplayMetadata& display = picture.displayMetadata;
  if (picture.hasDisplayMetadata && display.has_primaries)
  {
    color.mastering.primary_r_chromaticity_x = av_q2d(display.display_primaries[0][0]);
    color.mastering.primary_r_chromaticity_y = av_q2d(display.display_primaries[0][1]);
    color.mastering.primary_g_chromaticity_x = av_q2d(display.display_primaries[1][0]);
    color.mastering.primary_g_chromaticity_y = av_q2d(display.display_primaries[1][1]);
    color.mastering.primary_b_chromaticity_x = av_q2d(display.display_primaries[2][0]);
    color.mastering.primary_b_chromaticity_y = av_q2d(display.display_primaries[2][1]);
    color.mastering.white_point_chromaticity_x = av_q2d(display.white_point[0]);
    color.mastering.white_point_chromaticity_y = av_q2d(display.white_point[1]);
  }
  if (picture.hasDisplayMetadata && display.has_luminance)
  {
    color.mastering.luminance_max = av_q2d(display.max_luminance);
    color.mastering.luminance_min = av_q2d(display.min_luminance);
  }
  if (picture.hasLightMetadata)
  {
    color.max_cll = picture.lightMetadata.MaxCLL;
    color.max_fall = picture.lightMetadata.MaxFALL;
  }
  return color;
}

void SetColor(VideoPicture& picture, const VIDEO_PROCESSOR_COLOR& color)
{
  picture.color_space = static_cast<AVColorSpace>(color.space);
  picture.color_range = color.range == INPUTSTREAM_COLORRANGE_FULLRANGE;
  picture.color_primaries = static_cast<AVColorPrimaries>(color.primaries);
  picture.m_originalColorPrimaries = picture.color_primaries;
  picture.color_transfer = static_cast<AVColorTransferCharacteristic>(color.transfer);

  const bool pq = picture.color_transfer == AVCOL_TRC_SMPTE2084;
  const bool hlg = picture.color_transfer == AVCOL_TRC_ARIB_STD_B67;
  picture.hdrType = pq    ? StreamHdrType::HDR_TYPE_HDR10
                    : hlg ? StreamHdrType::HDR_TYPE_HLG
                          : StreamHdrType::HDR_TYPE_NONE;
  picture.hdrTypeAlt = StreamHdrType::HDR_TYPE_NONE;
  picture.doviRpu.reset();

  const INPUTSTREAM_MASTERING_METADATA& mastering = color.mastering;
  AVMasteringDisplayMetadata& display = picture.displayMetadata;
  display = {};
  display.has_primaries = pq && mastering.primary_r_chromaticity_x > 0.0;
  display.display_primaries[0][0] = av_d2q(mastering.primary_r_chromaticity_x, INT_MAX);
  display.display_primaries[0][1] = av_d2q(mastering.primary_r_chromaticity_y, INT_MAX);
  display.display_primaries[1][0] = av_d2q(mastering.primary_g_chromaticity_x, INT_MAX);
  display.display_primaries[1][1] = av_d2q(mastering.primary_g_chromaticity_y, INT_MAX);
  display.display_primaries[2][0] = av_d2q(mastering.primary_b_chromaticity_x, INT_MAX);
  display.display_primaries[2][1] = av_d2q(mastering.primary_b_chromaticity_y, INT_MAX);
  display.white_point[0] = av_d2q(mastering.white_point_chromaticity_x, INT_MAX);
  display.white_point[1] = av_d2q(mastering.white_point_chromaticity_y, INT_MAX);
  display.has_luminance = pq && mastering.luminance_max > 0.0;
  display.max_luminance = av_d2q(mastering.luminance_max, INT_MAX);
  display.min_luminance = av_d2q(mastering.luminance_min, INT_MAX);
  picture.hasDisplayMetadata = display.has_primaries || display.has_luminance;
  picture.hasLightMetadata = pq && color.max_cll > 0;
  picture.lightMetadata.MaxCLL = color.max_cll;
  picture.lightMetadata.MaxFALL = color.max_fall;
}

bool IsInterlaced(const VideoPicture& picture)
{
  return picture.iFlags & (DVP_FLAG_INTERLACED | DVP_FLAG_DEINTERLACED);
}

// Renderers guess an unknown matrix from the size, which the add-on can change
void SetUnknownMatrix(VideoPicture& picture)
{
  if (picture.color_space == AVCOL_SPC_UNSPECIFIED)
    picture.color_space =
        picture.iWidth > 1024 || picture.iHeight >= 600 ? AVCOL_SPC_BT709 : AVCOL_SPC_BT470BG;
}

bool IsSameStream(const VIDEO_PROCESSOR_STREAM& a, const VIDEO_PROCESSOR_STREAM& b)
{
  return a.graphics == b.graphics && a.device == b.device && a.layout == b.layout &&
         a.bit_depth == b.bit_depth && a.decoded.width == b.decoded.width &&
         a.decoded.height == b.decoded.height && a.decoded.stereo == b.decoded.stereo &&
         a.decoded.fps == b.decoded.fps &&
         CVideoProcessorChain::IsSameColor(a.decoded.color, b.decoded.color) &&
         a.display.width == b.display.width && a.display.height == b.display.height &&
         a.display.fps == b.display.fps && a.display.hdr == b.display.hdr &&
         a.display.max_luminance == b.display.max_luminance &&
         a.display.max_average_luminance == b.display.max_average_luminance &&
         a.display.min_luminance == b.display.min_luminance;
}
} // namespace

bool CDVDVideoCodecProcessor::DescribePlanar(const VideoPicture& picture,
                                             VIDEO_PROCESSOR_STREAM& stream)
{
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(picture.videoBuffer->GetFormat());
  if (!desc || desc->nb_components != 3 || desc->log2_chroma_w != 1 || desc->log2_chroma_h != 1 ||
      desc->flags != AV_PIX_FMT_FLAG_PLANAR || desc->comp[2].plane != 2)
    return false;
  stream.layout = VIDEO_PROCESSOR_LAYOUT_PLANAR;
  stream.bit_depth = desc->comp[0].depth;
  return true;
}

void CDVDVideoCodecProcessor::Register(Describe describe)
{
  // Named to come before the decoders, which it opens itself
  CDVDFactoryCodec::RegisterHWVideoCodec(
      "addon_processor",
      [describe](CProcessInfo& processInfo) -> std::unique_ptr<CDVDVideoCodec>
      {
        if (CAddonVideoProcessor::GetEnabled().empty())
          return nullptr;
        return std::make_unique<CDVDVideoCodecProcessor>(processInfo, describe);
      });
}

bool CDVDVideoCodecProcessor::Open(CDVDStreamInfo& hints, CDVDCodecOptions& options)
{
  if (hints.stills || (hints.codecOptions & CODEC_UNPROCESSED))
    return false;

  hints.codecOptions |= CODEC_UNPROCESSED;
  m_decoder = CDVDFactoryCodec::CreateVideoCodec(hints, m_processInfo);
  hints.codecOptions &= ~CODEC_UNPROCESSED;
  if (!m_decoder)
    return false;

  m_name = std::string(m_decoder->GetName()) + "+processor";
  m_codec = avcodec_get_name(hints.codec);
  m_extraData = hints.extradata;
  m_stereoMode = hints.stereo_mode;
  if (hints.fpsrate > 0 && hints.fpsscale > 0)
    m_sourceFps = static_cast<double>(hints.fpsrate) / hints.fpsscale;
#if defined(HAS_LIBAMCODEC)
  OpenExpected(hints);
#endif
  return true;
}

#if defined(HAS_LIBAMCODEC)
void CDVDVideoCodecProcessor::OpenExpected(const CDVDStreamInfo& hints)
{
  // The hardware is barely fast enough for MVC, and takes up to three seconds of film before it
  // delivers a picture. An add-on that leaves packets out has to see these too, or it needs several
  // seconds to make up for them.
  if ((hints.codec_tag != MKTAG('A', 'M', 'V', 'C') &&
       hints.codec_tag != MKTAG('M', 'V', 'C', '1')) ||
      hints.width <= 0 || hints.height <= 0 || m_sourceFps <= 0.0)
    return;

  // A picture that the video layer converts does not go to add-ons
  const AMLVideoOutput output = aml_video_output(hints);
  if (output.hdrType != hints.hdrType || output.colorTransfer != hints.colorTransferCharacteristic)
    return;

  // As the decoder and the renderer describe a pair of views
  VideoPicture picture;
  picture.iWidth = hints.width;
  picture.iHeight = hints.height;
  picture.color_space = output.colorSpace;
  SetUnknownMatrix(picture);
  picture.color_range = hints.colorRange == AVCOL_RANGE_JPEG;
  picture.color_primaries = output.colorPrimaries;
  picture.color_transfer = output.colorTransfer;

  VIDEO_PROCESSOR_STREAM stream = {};
  stream.graphics = VIDEO_PROCESSOR_GRAPHICS_GLES;
  stream.layout = VIDEO_PROCESSOR_LAYOUT_PLANAR;
  stream.bit_depth = 8;
  stream.decoded.width = 2 * hints.width;
  stream.decoded.height = hints.height;
  stream.decoded.stereo = VIDEO_PROCESSOR_STEREO_LEFT_RIGHT;
  SetStream(picture, stream);
  m_expected = CAddonVideoProcessor::Create(stream);
}
#endif

void CDVDVideoCodecProcessor::Clear()
{
  m_current.reset();
  m_next.reset();
  m_paired = false;
  m_prefetched.clear();
  m_started = false;
  m_offered = false;
  if (m_processor)
    m_processor->Reset();
  if (m_expected)
    m_expected->Reset();
}

bool CDVDVideoCodecProcessor::AddData(const DemuxPacket& packet)
{
  CAddonVideoProcessor* const processor = m_processor ? m_processor.get() : m_expected.get();
  if (processor && m_normalSpeed && !m_offered && packet.iSize > 0)
  {
    if (!processor->Decode({packet.pData, static_cast<size_t>(packet.iSize), packet.pts}))
      return true;
    m_offered = true;
  }
  if (!m_decoder->AddData(packet))
    return false;
  m_offered = false;
  return true;
}

void CDVDVideoCodecProcessor::Reset()
{
  Clear();
  m_decoder->Reset();
}

void CDVDVideoCodecProcessor::Reopen()
{
  Clear();
  m_expected.reset(); // the decoder changes
  m_decoder->Reopen();
}

void CDVDVideoCodecProcessor::SetSpeed(int speed)
{
  m_normalSpeed = speed == DVD_PLAYSPEED_NORMAL || speed == DVD_PLAYSPEED_PAUSE ||
                  m_processInfo.IsTempoAllowed(static_cast<float>(speed) / DVD_PLAYSPEED_NORMAL);
  if (m_paired && !m_normalSpeed)
  {
    m_current = std::move(m_next);
    m_paired = false;
  }
  m_decoder->SetSpeed(speed);
}

unsigned CDVDVideoCodecProcessor::GetAllowedReferences()
{
  if (!m_processor)
    return 0; // the limit is for converted pictures, the video layer has its own

  // The limit is for the pictures of the decoder, and several outputs use the same ones
  const unsigned allowed = m_decoder->GetAllowedReferences();
  if (m_displayClocked)
    return std::min(allowed, 6u);
  return static_cast<unsigned>(allowed * std::max(1.0, m_outputFps / m_sourceFps));
}

void CDVDVideoCodecProcessor::UpdateOutputFps(const VideoPicture& picture)
{
  if (const auto* buffer = dynamic_cast<const CVideoBufferProcessed*>(picture.videoBuffer))
  {
    const double fps = buffer->processor->GetOutput().format.fps;
    m_outputFps = m_timed && fps != m_sourceFps ? fps : 0.0;
  }
  else if (!(picture.iFlags & DVP_FLAG_DROPPED))
    m_outputFps = 0.0;
}

VIDEO_PROCESSOR_STEREO CDVDVideoCodecProcessor::GetStereo(const VideoPicture& picture) const
{
  // In the order of CVideoPlayerVideo: the decoder, the user and the stream
  if (picture.stereoMode.empty())
  {
    const int mode = m_processInfo.GetVideoSettings().m_StereoMode;
    if (mode == static_cast<int>(RenderStereoMode::SPLIT_VERTICAL))
      return VIDEO_PROCESSOR_STEREO_LEFT_RIGHT;
    if (mode == static_cast<int>(RenderStereoMode::SPLIT_HORIZONTAL))
      return VIDEO_PROCESSOR_STEREO_TOP_BOTTOM;
  }

  const std::string& mode = picture.stereoMode.empty() ? m_stereoMode : picture.stereoMode;
  if (mode == "left_right" || mode == "right_left")
    return VIDEO_PROCESSOR_STEREO_LEFT_RIGHT;
  if (mode == "top_bottom" || mode == "bottom_top")
    return VIDEO_PROCESSOR_STEREO_TOP_BOTTOM;
  return VIDEO_PROCESSOR_STEREO_NONE;
}

bool CDVDVideoCodecProcessor::IsOpenFor(const VideoPicture& picture) const
{
  const VideoPicture& format = m_format.picture;
  return picture.videoBuffer && picture.videoBuffer->GetFormat() == format.pixelFormat &&
         format.IsSameParams(picture) && format.color_space == picture.color_space &&
         format.color_range == picture.color_range && format.colorBits == picture.colorBits &&
         m_stereo == GetStereo(picture);
}

void CDVDVideoCodecProcessor::SetStream(const VideoPicture& picture,
                                        VIDEO_PROCESSOR_STREAM& stream) const
{
  stream.codec = m_codec;
  stream.extra_data = m_extraData.GetData();
  stream.extra_data_size = m_extraData.GetSize();
  stream.decoded.fps = m_sourceFps;
  stream.decoded.color = GetColor(picture);

  const CWinSystemBase& winSystem = *CServiceBroker::GetWinSystem();
  const RESOLUTION_INFO mode = winSystem.GetGfxContext().GetResInfo();
  stream.display.width = static_cast<unsigned int>(mode.iScreenWidth);
  stream.display.height = static_cast<unsigned int>(mode.iScreenHeight);
  stream.display.fps = mode.fRefreshRate;
  const CHDRCapabilities capabilities = winSystem.GetDisplayHDRCapabilities();
  stream.display.max_luminance = capabilities.GetMaxLuminance();
  stream.display.max_average_luminance = capabilities.GetMaxAverageLuminance();
  stream.display.min_luminance = capabilities.GetMinLuminance();
}

bool CDVDVideoCodecProcessor::OpenProcessor(const VideoPicture& picture)
{
  // Mixed content would reconfigure the renderer at every change
  if (IsInterlaced(picture))
  {
    m_interlaced = true;
    m_processor.reset();
    m_schedule.reset();
    m_displayClocked = false;
  }

  if (m_interlaced || !picture.videoBuffer)
  {
    m_expected.reset();
    return false;
  }

  if (IsOpenFor(picture))
    return m_processor != nullptr;

  VIDEO_PROCESSOR_STREAM stream = {};
  stream.decoded.width = picture.iWidth;
  stream.decoded.height = picture.iHeight;
  stream.decoded.stereo = GetStereo(picture);
  const bool supported = m_describe(picture, stream);
  // A dropped picture may have no data to tell by
  if (!supported && (picture.iFlags & DVP_FLAG_DROPPED))
    return false;

  m_format.picture.SetParams(picture);
  m_format.picture.pixelFormat = picture.videoBuffer->GetFormat();
  m_stereo = GetStereo(picture);
  m_processor.reset();
  m_schedule.reset();
  m_displayClocked = false;
  if (!supported)
  {
    m_expected.reset();
    return false;
  }

  SetStream(picture, stream);

  if (m_expected && IsSameStream(m_expected->GetStream(), stream))
    m_processor = std::move(m_expected);
  else
  {
    if (m_expected)
      CLog::LogF(LOGINFO, "the first picture differs from the expected one");
    m_expected.reset();
    m_processor = CAddonVideoProcessor::Create(stream);
  }
  if (!m_processor)
    return false;

  const double fps = m_processor->GetOutput().format.fps;
  if (fps != m_sourceFps)
  {
    m_schedule.emplace(fps);
#if defined(HAS_LIBAMCODEC)
    // The hardware decoder gives one full-resolution picture per eye. Keep the
    // pair in the queue, not each synthetic picture, to preserve its decoding lead.
    m_displayClocked = stream.decoded.stereo == VIDEO_PROCESSOR_STEREO_LEFT_RIGHT &&
                       (stream.decoded.width == 2 * picture.iWidth ||
                        (stream.decoded.width >= 3840 && stream.decoded.height <= 1088)) &&
                       stream.layout == VIDEO_PROCESSOR_LAYOUT_PLANAR &&
                       dynamic_cast<CVideoBufferDRMPRIME*>(picture.videoBuffer) &&
                       m_processor->GetOutput().format.stereo == stream.decoded.stereo &&
                       fps > m_sourceFps;
#endif
  }
#if defined(HAS_LIBAMCODEC)
  CLog::Log(LOGINFO,
            "Video processor cadence decoder={} source={}x{} packed={}x{} {:.3f}->{:.3f} displayClocked={}",
            m_name, picture.iWidth, picture.iHeight, stream.decoded.width, stream.decoded.height, m_sourceFps,
            fps, m_displayClocked);
#endif
  return true;
}

void CDVDVideoCodecProcessor::Submit(const std::shared_ptr<VideoProcessorSource>& source)
{
  CVideoBuffer& buffer = *source->picture.videoBuffer;
  uint8_t* data[YuvImage::MAX_PLANES] = {};
  int strides[YuvImage::MAX_PLANES] = {};
  buffer.GetPlanes(data);
  buffer.GetStrides(strides);

  VIDEO_PROCESSOR_PICTURE picture = {};
  picture.id = source->id;
  picture.pts = source->picture.pts;
  picture.max_cll = source->GetMaxCll();
  picture.max_fall = source->GetMaxFall();
  for (int i = 0; i < YuvImage::MAX_PLANES; ++i)
    picture.planes[i] = {data[i], strides[i], -1, 0, 0};

#if defined(TARGET_LINUX) || defined(TARGET_FREEBSD)
  auto* drm = dynamic_cast<CVideoBufferDRMPRIME*>(&buffer);
  if (drm && !drm->AcquireDescriptor())
    drm = nullptr;
  if (drm)
  {
    const AVDRMFrameDescriptor& descriptor = *drm->GetDescriptor();
    for (int i = 0; i < descriptor.layers[0].nb_planes && i < YuvImage::MAX_PLANES; ++i)
    {
      const AVDRMPlaneDescriptor& plane = descriptor.layers[0].planes[i];
      const AVDRMObjectDescriptor& object = descriptor.objects[plane.object_index];
      picture.planes[i] = {data[i], static_cast<int>(plane.pitch), object.fd,
                           static_cast<unsigned int>(plane.offset), object.format_modifier};
    }
  }
#endif

  buffer.SyncStart();
  m_processor->Submit(picture, source);
  buffer.SyncEnd();
#if defined(TARGET_LINUX) || defined(TARGET_FREEBSD)
  if (drm)
    drm->ReleaseDescriptor();
#endif
}

bool CDVDVideoCodecProcessor::IsPair() const
{
  const double duration = m_next->picture.pts - m_current->picture.pts;
  const double expected = DVD_TIME_BASE / m_sourceFps;
  return duration > expected * 0.5 && duration < expected * 2.6 && // one may be skipped
         !(m_next->picture.iFlags & DVP_FLAG_DROPPED) && !IsInterlaced(m_next->picture) &&
         IsOpenFor(m_next->picture);
}

void CDVDVideoCodecProcessor::Output(VideoPicture* picture)
{
  const VIDEO_PROCESSOR_FORMAT& decoded = m_processor->GetStream().decoded;
  const VIDEO_PROCESSOR_FORMAT& output = m_processor->GetOutput().format;

  auto buffer = std::make_shared<CVideoBufferProcessed>();
  buffer->Acquire(buffer);
  buffer->processor = m_processor;
  buffer->current = m_current;

  picture->SetParams(m_current->picture);
  picture->videoBuffer = buffer.get();
  if (m_displayClocked)
  {
    buffer->displayClockDuration = m_paired ? m_next->picture.pts - m_current->picture.pts
                                            : DVD_TIME_BASE / m_sourceFps;
    if (m_paired)
      buffer->next = m_next;
    picture->iDuration = buffer->displayClockDuration;
    picture->iRepeatPicture = 0;
  }
  else if (m_paired)
  {
    buffer->next = m_next;
    buffer->position = m_schedule->Position(m_current->picture.pts, m_next->picture.pts);
    picture->pts = m_schedule->Pts();
    picture->dts = DVD_NOPTS_VALUE;
    picture->iDuration = m_schedule->Interval();
    picture->iRepeatPicture = 0;
  }

  picture->iWidth = output.width;
  picture->iHeight = output.height;
  if (output.stereo != decoded.stereo)
  {
    // Views in full size make the decoded picture twice as wide or as high as one of them
    const double ratio = static_cast<double>(picture->iDisplayWidth) / picture->iDisplayHeight;
    if (decoded.stereo == VIDEO_PROCESSOR_STEREO_LEFT_RIGHT && ratio > 2.6)
      picture->iDisplayWidth /= 2;
    else if (decoded.stereo == VIDEO_PROCESSOR_STEREO_TOP_BOTTOM && ratio < 1.25)
      picture->iDisplayHeight /= 2;
  }
  if (output.stereo != m_stereo)
    picture->stereoMode = output.stereo == VIDEO_PROCESSOR_STEREO_LEFT_RIGHT   ? "left_right"
                          : output.stereo == VIDEO_PROCESSOR_STEREO_TOP_BOTTOM ? "top_bottom"
                                                                               : "mono";
  if (!CVideoProcessorChain::IsSameColor(output.color, decoded.color))
    SetColor(*picture, output.color);
  buffer->output.SetParams(*picture);
}

CDVDVideoCodec::VCReturn CDVDVideoCodecProcessor::Fetch()
{
  auto source = std::make_shared<VideoProcessorSource>();
  const VCReturn ret = m_decoder->GetPicture(&source->picture);
  if (ret == VC_PICTURE)
  {
    source->id = ++m_lastId;
    SetUnknownMatrix(source->picture);
    if (source->picture.pts == DVD_NOPTS_VALUE)
      source->picture.pts = source->picture.dts;
    m_timed |= source->picture.pts != DVD_NOPTS_VALUE;
    m_next = std::move(source);
  }
  return ret;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecProcessor::GetPicture(VideoPicture* picture)
{
  if (!m_started)
  {
    const VCReturn ret = Process(&m_prefetched.emplace_back());
    if (ret != VC_PICTURE)
    {
      m_prefetched.pop_back();
      if (ret != VC_EOF || m_prefetched.empty())
        return ret;
      m_started = true;
    }
    // Pictures before the target of a seek are not shown
    else if (!(m_prefetched.back().iFlags & DVP_FLAG_DROPPED))
    {
      m_started = IsPrefetched();
      if (!m_started)
        return VC_NONE;
    }
  }

  if (m_prefetched.empty())
  {
    if (const VCReturn ret = Process(picture); ret != VC_PICTURE)
      return ret;
  }
  else
  {
    picture->CopyRef(m_prefetched.front());
    m_prefetched.pop_front();
  }
  UpdateOutputFps(*picture);
  return VC_PICTURE;
}

bool CDVDVideoCodecProcessor::IsPrefetched() const
{
  const auto* first = dynamic_cast<CVideoBufferProcessed*>(m_prefetched.front().videoBuffer);
  if (!first || first->processor != m_processor || !m_normalSpeed)
    return true;

  // A hardware decoder needs some of its pictures itself
  unsigned int prefetch = m_processor->GetOutput().prefetch;
  if (const unsigned int allowed = m_decoder->GetAllowedReferences(); allowed > 0)
    prefetch = std::min(prefetch, allowed - 1);
  return m_lastId - first->current->id >= prefetch;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecProcessor::Process(VideoPicture* picture)
{
  if (!m_current)
  {
    if (!m_next)
    {
      if (const VCReturn ret = Fetch(); ret != VC_PICTURE)
        return ret;
    }
    m_current = std::move(m_next);

    if (!OpenProcessor(m_current->picture))
    {
      picture->CopyRef(m_current->picture);
      m_current.reset();
      return VC_PICTURE;
    }

    // Not shown, but the renderer stays only when it gets the same kind of buffer
    if (m_current->picture.iFlags & DVP_FLAG_DROPPED)
    {
      Output(picture);
      m_current.reset();
      return VC_PICTURE;
    }

    Submit(m_current);
    if (m_schedule)
      m_schedule->Start(m_current->picture.pts);
  }

  if (m_schedule && m_normalSpeed && !m_next)
  {
    const VCReturn ret = Fetch();
    if (ret != VC_PICTURE && ret != VC_EOF)
      return ret;

    if (m_next && m_next->picture.pts == DVD_NOPTS_VALUE &&
        m_current->picture.pts != DVD_NOPTS_VALUE)
      m_next->picture.pts = m_current->picture.pts + DVD_TIME_BASE / m_sourceFps;

    m_paired = m_next && IsPair();
    if (m_paired)
      Submit(m_next);
  }

  if (!m_paired)
  {
    Output(picture);
    m_current.reset();
    return VC_PICTURE;
  }

  if (m_displayClocked)
  {
    Output(picture);
    m_current = std::move(m_next);
    m_paired = false;
    return VC_PICTURE;
  }

  VCReturn ret = VC_NONE;
  if (m_schedule->IsDue(m_next->picture.pts))
  {
    Output(picture);
    m_schedule->Advance();
    ret = VC_PICTURE;
  }
  if (!m_schedule->IsDue(m_next->picture.pts))
  {
    m_current = std::move(m_next);
    m_paired = false;
  }
  return ret;
}

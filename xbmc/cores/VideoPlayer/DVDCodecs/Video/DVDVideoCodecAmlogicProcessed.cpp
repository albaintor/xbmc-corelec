/*
 *  Copyright (C) 2026 Team CoreELEC
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDVideoCodecAmlogicProcessed.h"

#include "AMLCodec.h"
#include "AddonVideoCodec.h"
#include "AddonVideoProcessor.h"
#include "DVDVideoCodecAmlogic.h"
#include "DVDVideoCodecFFmpeg.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/RendererVideoProcessorGLES.h"
#include "utils/log.h"

#include <algorithm>
#include <utility>

using namespace std::chrono_literals;

namespace
{
// VideoPlayer keeps this many packets, to decode them again after a change of the decoder
constexpr unsigned int REPLAY_PACKETS = 90;
// The first of them is a keyframe, so a decoder that stays silent gets no more than this
constexpr int SILENT_PACKETS = 72;
constexpr auto SILENT_TIME = 3s;
// The driver has 12 pictures. A few are on the way to the renderer and on the display.
constexpr unsigned int REFERENCES = 8;
} // namespace

void CDVDVideoCodecAmlogicProcessed::Register()
{
  // Named to come before "amlogic_dec", which it opens itself
  CDVDFactoryCodec::RegisterHWVideoCodec(
      "addon_processor_aml", [](CProcessInfo& processInfo) -> std::unique_ptr<CDVDVideoCodec>
      { return std::make_unique<CDVDVideoCodecAmlogicProcessed>(processInfo); });
}

CDVDVideoCodecAmlogicProcessed::CDVDVideoCodecAmlogicProcessed(CProcessInfo& processInfo)
  : CDVDVideoCodec(processInfo),
    m_speed(DVD_PLAYSPEED_NORMAL),
    m_newestPacket(DVD_NOPTS_VALUE),
    m_newestPicture(DVD_NOPTS_VALUE)
{
}

CDVDVideoCodecAmlogicProcessed::~CDVDVideoCodecAmlogicProcessed() = default;

bool CDVDVideoCodecAmlogicProcessed::Open(CDVDStreamInfo& hints, CDVDCodecOptions& options)
{
  if (!(hints.codecOptions & CODEC_UNPROCESSED))
    return false;

  m_hints = hints;
  m_options = options;
  m_mvc =
      hints.codec_tag == MKTAG('A', 'M', 'V', 'C') || hints.codec_tag == MKTAG('M', 'V', 'C', '1');
  m_replaceable = hints.width <= 1920 && hints.height <= 2160 && hints.bitdepth <= 8 &&
                  hints.hdrType == StreamHdrType::HDR_TYPE_NONE && !hints.interlaced &&
                  !hints.cryptoSession && !hints.stills && hints.fpsrate > 0 && hints.fpsscale > 0;
  if (m_replaceable)
    m_duration = static_cast<double>(DVD_TIME_BASE) * hints.fpsscale / hints.fpsrate;

  m_hardware = std::make_unique<CDVDVideoCodecAmlogic>(m_processInfo);
  if (m_hardware->Open(hints, options))
  {
    m_name = m_hardware->GetName();
    return true;
  }
  m_hardware.reset();
  // FFmpeg comes next anyway, but it decodes one view only
  return m_mvc && m_replaceable && OpenSoftware();
}

bool CDVDVideoCodecAmlogicProcessed::OpenSoftware()
{
  CDVDStreamInfo hints = m_hints;
  hints.codecOptions |= CODEC_FORCE_SOFTWARE;
  m_newestPicture = DVD_NOPTS_VALUE;

  if (m_mvc)
  {
    // The add-ons find out by themselves, their interface does not know the profiles of MVC
    hints.profile = AV_PROFILE_UNKNOWN;
    for (ADDON::AddonInfoPtr addon : CAddonVideoProcessor::GetEnabled())
    {
      m_software = std::make_unique<CAddonVideoCodec>(m_processInfo, addon, nullptr);
      if (m_software->Open(hints, m_options))
        break;
      m_software.reset();
    }
    if (!m_software)
    {
      CLog::LogF(LOGWARNING, "no add-on decodes 3D MVC, playing one view");
      hints = m_hints;
      hints.codecOptions |= CODEC_FORCE_SOFTWARE;
      m_mvc = false;
      m_oneView = true;
    }
  }
  if (!m_software)
  {
    m_software = std::make_unique<CDVDVideoCodecFFmpeg>(m_processInfo);
    if (!m_software->Open(hints, m_options))
      m_software.reset();
  }

  CLog::LogF(m_software ? LOGINFO : LOGERROR, "software decoder: {}",
             m_software ? m_software->GetName() : "none");
  if (!m_software)
    return false;
  m_name = m_software->GetName();
  m_processInfo.SetVideoDecoderName(m_name, false);
  return true;
}

CDVDVideoCodec* CDVDVideoCodecAmlogicProcessed::GetDecoder() const
{
  return m_hardware ? m_hardware.get() : m_software.get();
}

void CDVDVideoCodecAmlogicProcessed::Reset()
{
  if (CDVDVideoCodec* decoder = GetDecoder())
    decoder->Reset();
  ResetProgress();
  m_newestPacket = DVD_NOPTS_VALUE;
  m_newestPicture = DVD_NOPTS_VALUE;
}

void CDVDVideoCodecAmlogicProcessed::ResetProgress()
{
  m_checked = false;
  m_delivered = false;
  m_lastPicture = Clock::now();
  m_packets = 0;
  m_refused = false;
}

void CDVDVideoCodecAmlogicProcessed::Reopen()
{
  if (!m_fallBack)
  {
    ResetProgress();
    m_newestPacket = m_newestPicture = DVD_NOPTS_VALUE;
    if (CDVDVideoCodec* decoder = GetDecoder())
      decoder->Reopen();
    return;
  }

  m_fallBack = false;
  m_hardware.reset();
  m_newestPacket = DVD_NOPTS_VALUE;
  if (OpenSoftware())
  {
    m_software->SetSpeed(m_speed);
    m_software->SetCodecControl(m_control);
  }
}

void CDVDVideoCodecAmlogicProcessed::SetSpeed(int speed)
{
  if (speed != m_speed)
  {
    m_packets = 0;
    m_refused = false;
    m_lastPicture = Clock::now();
  }
  m_speed = speed;
  if (CDVDVideoCodec* decoder = GetDecoder())
    decoder->SetSpeed(speed);
}

void CDVDVideoCodecAmlogicProcessed::SetCodecControl(int flags)
{
  m_control = flags;
  if (CDVDVideoCodec* decoder = GetDecoder())
    decoder->SetCodecControl(flags);
}

int CDVDVideoCodecAmlogicProcessed::GetDataLevel() const
{
  const CDVDVideoCodec* decoder = GetDecoder();
  return decoder ? decoder->GetDataLevel() : 0;
}

unsigned CDVDVideoCodecAmlogicProcessed::GetConvergeCount()
{
  return m_hardware && m_replaceable ? REPLAY_PACKETS : 0;
}

unsigned CDVDVideoCodecAmlogicProcessed::GetAllowedReferences()
{
  return m_hardware ? REFERENCES : 0;
}

bool CDVDVideoCodecAmlogicProcessed::AddData(const DemuxPacket& packet)
{
  if (!m_hardware)
  {
    if (m_newestPacket == DVD_NOPTS_VALUE)
      m_newestPacket = packet.pts != DVD_NOPTS_VALUE ? packet.pts : packet.dts;
    return !m_software || m_software->AddData(packet);
  }

  const bool accepted = m_hardware->AddData(packet);
  if (m_replaceable && m_hardware->HasFailed())
    return true; // to have it in the replay
  if (!m_hardware->IsStarted())
    return accepted; // without a keyframe yet
  if (m_packets == 0 && !m_refused)
    m_lastPicture = Clock::now();
  m_refused = !accepted;
  if (accepted)
  {
    ++m_packets;
    if (packet.pts != DVD_NOPTS_VALUE)
      m_newestPacket =
          m_newestPacket == DVD_NOPTS_VALUE ? packet.pts : std::max(m_newestPacket, packet.pts);
    if (m_newestPicture == DVD_NOPTS_VALUE)
      m_newestPicture = packet.pts;
  }
  return accepted;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecAmlogicProcessed::GetPicture(VideoPicture* picture)
{
  if (m_hardware)
    return GetHardwarePicture(picture);
  if (!m_software)
    return VC_ERROR;
  if (m_mvc)
    return GetSoftwarePairs(picture);

  const VCReturn ret = m_software->GetPicture(picture);
  if (ret == VC_PICTURE && m_oneView)
    picture->stereoMode = "mono"; // the stream says otherwise
  return ret;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecAmlogicProcessed::GetHardwarePicture(VideoPicture* picture)
{
  if (m_replaceable && m_hardware->HasFailed())
    return FallBack("the hardware decoder failed");

  if (m_replaceable && !m_hardware->IsStarted())
    return (m_control & DVD_CODEC_CTRL_DRAIN) ? VC_EOF : VC_BUFFER;

  const VCReturn ret = m_hardware->GetPicture(picture);
  if (ret == VC_PICTURE)
  {
    m_delivered = true;
    m_packets = 0;
    m_refused = false;
    if (!m_checked && m_replaceable && !(picture->iFlags & DVP_FLAG_DROPPED))
    {
      m_checked = true;
      const bool usable = IsUsable(*picture);
      m_replaceable = usable || IsWanted(*picture);
      if (!usable && m_replaceable)
      {
        picture->videoBuffer->Release();
        picture->videoBuffer = nullptr;
        return FallBack("the pictures of the hardware decoder cannot be converted");
      }
    }
    m_lastPicture = Clock::now();
    m_newestPicture = picture->pts;
    return ret;
  }
  if (!m_replaceable)
    return ret;

  if (ret == VC_ERROR)
    return FallBack("the hardware decoder returned an error");
  // Count packets since the last picture, including after a seek. A pause, a
  // drain or a short input queue is not evidence that the hardware stalled.
  if ((m_packets > 0 || m_refused) && m_speed == DVD_PLAYSPEED_NORMAL &&
      !(m_control & DVD_CODEC_CTRL_DRAIN))
  {
    const bool fed = m_refused || m_packets >= m_hints.fpsrate / m_hints.fpsscale;
    const bool stalled = fed && Clock::now() - m_lastPicture > SILENT_TIME;
    if (ret == VC_FLUSHED || (m_mvc && !m_delivered && ret == VC_EOF) || stalled)
      return FallBack("the hardware decoder stays silent");
    if (m_mvc && ret == VC_BUFFER && m_packets >= SILENT_PACKETS)
      return VC_NONE;
  }
  return ret == VC_BUFFER && IsFedEnough() ? VC_NONE : ret;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecAmlogicProcessed::GetSoftwarePairs(VideoPicture* picture)
{
  const VCReturn ret = m_software->GetPicture(picture);
  if (ret != VC_PICTURE)
    return ret;

  // Some streams have timestamps for one view or some pictures only
  const double none = static_cast<double>(static_cast<int64_t>(DVD_NOPTS_VALUE)); // as add-ons say
  const double expected =
      m_newestPicture != DVD_NOPTS_VALUE ? m_newestPicture + m_duration : m_newestPacket;
  if (picture->pts <= none ||
      (m_newestPicture != DVD_NOPTS_VALUE && picture->pts <= m_newestPicture + m_duration / 4))
    picture->pts = expected;
  m_newestPicture = picture->pts;

  const bool inverted = m_processInfo.GetVideoSettings().m_StereoInvert;
  picture->stereoMode =
      (m_hints.stereo_mode == "block_rl") != inverted ? "right_left" : "left_right";
  if (picture->iDisplayWidth == picture->iWidth)
    picture->iDisplayWidth /= 2;
  return ret;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecAmlogicProcessed::FallBack(const char* reason)
{
  CLog::LogF(LOGWARNING, "{}, going on in software", reason);
  m_fallBack = true;
  return VC_REOPEN;
}

bool CDVDVideoCodecAmlogicProcessed::IsUsable(const VideoPicture& picture) const
{
  auto* buffer = dynamic_cast<CAMLVideoBuffer*>(picture.videoBuffer);
  if (!buffer || !buffer->m_convertible)
    return true; // for the video layer
  return buffer->AcquireDescriptor() && CRendererVideoProcessorGLES::CanImport(*buffer);
}

bool CDVDVideoCodecAmlogicProcessed::IsWanted(const VideoPicture& picture) const
{
  VIDEO_PROCESSOR_STREAM stream = {};
  stream.codec = avcodec_get_name(m_hints.codec);
  stream.graphics = VIDEO_PROCESSOR_GRAPHICS_GLES;
  stream.layout = VIDEO_PROCESSOR_LAYOUT_PLANAR;
  stream.bit_depth = 8;
  stream.decoded.width = m_mvc ? 2 * picture.iWidth : picture.iWidth;
  stream.decoded.height = picture.iHeight;
  if (m_mvc || m_hints.stereo_mode == "left_right" || m_hints.stereo_mode == "right_left")
    stream.decoded.stereo = VIDEO_PROCESSOR_STEREO_LEFT_RIGHT;
  else if (m_hints.stereo_mode == "top_bottom" || m_hints.stereo_mode == "bottom_top")
    stream.decoded.stereo = VIDEO_PROCESSOR_STEREO_TOP_BOTTOM;
  stream.decoded.fps = DVD_TIME_BASE / m_duration;
  return CAddonVideoProcessor::Create(stream) != nullptr;
}

bool CDVDVideoCodecAmlogicProcessed::IsFedEnough() const
{
  // The hardware is barely fast enough for MVC. The add-on can skip pictures that no other one
  // refers to, which only helps behind the packets that the decoder already has: give it 1.25
  // seconds of film instead of three or four. It gets more when it stays silent, because it may
  // need more or the timestamps may have jumped.
  return m_mvc && !(m_control & DVD_CODEC_CTRL_DRAIN) && m_speed == DVD_PLAYSPEED_NORMAL &&
         m_newestPacket != DVD_NOPTS_VALUE && m_newestPicture != DVD_NOPTS_VALUE &&
         Clock::now() - m_lastPicture < 250ms && m_newestPacket > m_newestPicture + 30 * m_duration;
}

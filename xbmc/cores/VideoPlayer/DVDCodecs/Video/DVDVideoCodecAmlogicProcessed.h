/*
 *  Copyright (C) 2026 Team CoreELEC
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDStreamInfo.h"
#include "DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/DVDCodecs.h"

#include <chrono>
#include <memory>
#include <string>

class CDVDVideoCodecAmlogic;

/*!
 * \brief The decoder in front of a video processing add-on.
 *
 * Decodes with the Amlogic hardware, and goes on in software when the hardware does not deliver
 * pictures that the add-on can process: both views of 3D MVC with the decoder of the add-on, other
 * video with FFmpeg.
 */
class CDVDVideoCodecAmlogicProcessed : public CDVDVideoCodec
{
public:
  explicit CDVDVideoCodecAmlogicProcessed(CProcessInfo& processInfo);
  ~CDVDVideoCodecAmlogicProcessed() override;

  static void Register();

  bool Open(CDVDStreamInfo& hints, CDVDCodecOptions& options) override;
  bool AddData(const DemuxPacket& packet) override;
  void Reset() override;
  void Reopen() override;
  VCReturn GetPicture(VideoPicture* picture) override;
  void SetSpeed(int speed) override;
  void SetCodecControl(int flags) override;
  const char* GetName() override { return m_name.c_str(); }
  int GetDataLevel() const override;
  unsigned GetConvergeCount() override;
  unsigned GetAllowedReferences() override;

private:
  using Clock = std::chrono::steady_clock;

  CDVDVideoCodec* GetDecoder() const;
  void ResetProgress();
  bool OpenSoftware();
  VCReturn GetHardwarePicture(VideoPicture* picture);
  VCReturn GetSoftwarePairs(VideoPicture* picture);
  VCReturn FallBack(const char* reason);
  bool IsUsable(const VideoPicture& picture) const;
  bool IsWanted(const VideoPicture& picture) const;
  bool IsFedEnough() const;

  CDVDStreamInfo m_hints;
  CDVDCodecOptions m_options;
  std::string m_name;
  bool m_mvc{false};
  bool m_oneView{false}; //!< of MVC
  bool m_replaceable{false}; //!< software can decode the stream in time
  double m_duration{0.0}; //!< of a picture

  std::unique_ptr<CDVDVideoCodecAmlogic> m_hardware;
  std::unique_ptr<CDVDVideoCodec> m_software;
  bool m_fallBack{false};
  int m_speed;
  int m_control{0};

  bool m_delivered{false}; //!< at least one picture
  bool m_checked{false}; //!< that it can be converted
  int m_packets{0}; //!< accepted since the last picture
  bool m_refused{false}; //!< the last packet
  Clock::time_point m_lastPicture; //!< or the first packet
  double m_newestPacket;
  double m_newestPicture;
};

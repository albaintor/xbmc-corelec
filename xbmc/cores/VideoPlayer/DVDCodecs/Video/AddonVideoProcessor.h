/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "addons/binary-addons/AddonInstanceHandler.h"
#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/video_processor.h"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

/*!
 * \brief A video processing add-on opened for one format.
 */
class CAddonVideoProcessor : public ADDON::IAddonInstanceHandler
{
public:
  //! \return The enabled add-ons, the one preferred in the settings first
  static std::vector<ADDON::AddonInfoPtr> GetEnabled();

  /*!
   * \brief Open the first of the enabled add-ons that processes this stream.
   * \return nullptr when none does
   */
  static std::shared_ptr<CAddonVideoProcessor> Create(const VIDEO_PROCESSOR_STREAM& stream);

  CAddonVideoProcessor(const ADDON::AddonInfoPtr& addonInfo, const VIDEO_PROCESSOR_STREAM& stream);
  ~CAddonVideoProcessor() override;

  //! \brief Whether the display needs a mode for the rate of the output, see
  //! CResolutionUtils::ChooseProcessedResolution()
  static bool HasOwnRate(const VIDEO_PROCESSOR_STREAM& stream,
                         const VIDEO_PROCESSOR_OUTPUT& output);

  const VIDEO_PROCESSOR_STREAM& GetStream() const { return m_stream; }
  const VIDEO_PROCESSOR_OUTPUT& GetOutput() const { return m_output; }

  // decoder thread
  void Reset() { m_toAddon.reset(&m_instance); }
  bool Decode(const VIDEO_PROCESSOR_PACKET& packet)
  {
    return m_toAddon.decode(&m_instance, &packet);
  }
  //! \param source Keeps the memory of the picture valid
  void Submit(const VIDEO_PROCESSOR_PICTURE& picture, std::shared_ptr<const void> source);

  // render thread
  bool Render(const VIDEO_PROCESSOR_TEXTURES& current,
              const VIDEO_PROCESSOR_TEXTURES* next,
              double position,
              uintptr_t (&output)[3]);
  void ReleaseGraphics() { m_toAddon.release_graphics(&m_instance); }

private:
  bool Open();
  static double GetDisplayFps(KODI_HANDLE processor, const VIDEO_PROCESSOR_OUTPUT* output);
  static void ReleasePicture(KODI_HANDLE processor, uint64_t id);

  const VIDEO_PROCESSOR_STREAM m_stream;
  VIDEO_PROCESSOR_OUTPUT m_output;
  std::mutex m_keptMutex;
  std::map<uint64_t, std::shared_ptr<const void>> m_kept; //!< pictures that the add-on still reads
  KodiToAddonFuncTable_VideoProcessor m_toAddon{};
  AddonToKodiFuncTable_VideoProcessor m_toKodi{this, GetDisplayFps, ReleasePicture};
  AddonInstance_VideoProcessor m_instance{&m_toKodi, &m_toAddon};
};

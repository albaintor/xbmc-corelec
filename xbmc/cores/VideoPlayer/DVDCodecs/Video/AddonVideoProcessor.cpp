/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AddonVideoProcessor.h"

#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/Resolution.h"
#include "windowing/WinSystem.h"

#include <cmath>
#include <utility>

using namespace ADDON;

AddonInfoPtr CAddonVideoProcessor::GetSelected()
{
  const std::string id = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
      CSettings::SETTING_VIDEOPLAYER_VIDEOPROCESSOR);
  const CAddonMgr& manager = CServiceBroker::GetAddonMgr();
  if (id.empty())
  {
    // Without a choice, the one that is there
    std::vector<AddonInfoPtr> enabled;
    manager.GetAddonInfos(enabled, true, AddonType::VIDEOPROCESSOR);
    return enabled.size() == 1 ? enabled.front() : nullptr;
  }
  if (manager.IsAddonDisabled(id))
    return nullptr;
  return manager.GetAddonInfo(id, AddonType::VIDEOPROCESSOR);
}

std::shared_ptr<CAddonVideoProcessor> CAddonVideoProcessor::Create(
    const VIDEO_PROCESSOR_STREAM& stream)
{
  const AddonInfoPtr info = GetSelected();
  if (!info)
    return nullptr;

  auto processor = std::make_shared<CAddonVideoProcessor>(info, stream);
  const bool opened = processor->Open();
  const VIDEO_PROCESSOR_OUTPUT& output = processor->GetOutput();
  CLog::LogF(LOGINFO, "{} {} {}x{} {} bit at {:.3f} fps, output {}x{} at {:.3f} fps", info->ID(),
             opened ? "processes" : "does not process", stream.width, stream.height,
             stream.bit_depth, stream.fps, output.width, output.height, output.fps);
  return opened ? processor : nullptr;
}

CAddonVideoProcessor::CAddonVideoProcessor(const AddonInfoPtr& addonInfo,
                                           const VIDEO_PROCESSOR_STREAM& stream)
  : IAddonInstanceHandler(ADDON_INSTANCE_VIDEOPROCESSOR, addonInfo),
    m_stream(stream),
    m_output{stream.width, stream.height, stream.stereo, stream.fps, stream.color, 0}
{
  m_ifc.videoprocessor = &m_instance;
}

CAddonVideoProcessor::~CAddonVideoProcessor()
{
  DestroyInstance();
}

bool CAddonVideoProcessor::Open()
{
  return CreateInstance() == ADDON_STATUS_OK && m_toAddon.open(&m_instance, &m_stream, &m_output) &&
         m_output.width > 0 && m_output.height > 0;
}

bool CAddonVideoProcessor::HasOwnRate(const VIDEO_PROCESSOR_STREAM& stream,
                                      const VIDEO_PROCESSOR_OUTPUT& output)
{
  return output.stereo != VIDEO_PROCESSOR_STEREO_NONE ||
         (stream.fps > 0.0 && std::abs(output.fps - 2.0 * stream.fps) < 0.01);
}

double CAddonVideoProcessor::GetDisplayFps(KODI_HANDLE processor,
                                           const VIDEO_PROCESSOR_OUTPUT* output)
{
  const CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  if (!gfx.IsFullScreenRoot() ||
      CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
          CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) == ADJUST_REFRESHRATE_OFF)
    return gfx.GetFPS();

  const VIDEO_PROCESSOR_STREAM& stream = static_cast<CAddonVideoProcessor*>(processor)->m_stream;
  const RESOLUTION res =
      HasOwnRate(stream, *output)
          ? CResolutionUtils::ChooseProcessedResolution(
                static_cast<float>(output->fps), output->width, output->height,
                output->stereo != VIDEO_PROCESSOR_STEREO_NONE)
          : CResolutionUtils::ChooseBestResolution(static_cast<float>(output->fps), output->width,
                                                   output->height, false);
  return gfx.GetResInfo(res).fRefreshRate;
}

void CAddonVideoProcessor::Submit(const VIDEO_PROCESSOR_PICTURE& picture,
                                  std::shared_ptr<const void> source)
{
  // The add-on can be done with it before this call returns
  {
    std::lock_guard lock(m_keptMutex);
    m_kept[picture.id] = std::move(source);
  }
  if (!m_toAddon.submit(&m_instance, &picture))
    ReleasePicture(this, picture.id);
}

void CAddonVideoProcessor::ReleasePicture(KODI_HANDLE processor, uint64_t id)
{
  auto* self = static_cast<CAddonVideoProcessor*>(processor);
  std::shared_ptr<const void> source; // released without the lock
  std::lock_guard lock(self->m_keptMutex);
  if (const auto kept = self->m_kept.find(id); kept != self->m_kept.end())
  {
    source = std::move(kept->second);
    self->m_kept.erase(kept);
  }
}

bool CAddonVideoProcessor::Render(const VIDEO_PROCESSOR_TEXTURES& current,
                                  const VIDEO_PROCESSOR_TEXTURES* next,
                                  double position,
                                  uintptr_t (&output)[3])
{
  return m_toAddon.render(&m_instance, &current, next, position, output) && output[0] &&
         output[1] && (output[2] || m_stream.layout != VIDEO_PROCESSOR_LAYOUT_PLANAR);
}

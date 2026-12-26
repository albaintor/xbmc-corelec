// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "VideoProcessingRegistry.h"

#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "addons/AddonVersion.h"
#include "addons/IAddon.h"
#include "addons/addoninfo/AddonType.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/log.h"

#include <memory>
#include <cmath>

namespace VideoProcessing
{
// Selection is on stream open, not the presentation thread. The add-on
// manager controls installation, enablement and the library path.
inline std::shared_ptr<Module> Select(KODI_VP_STREAM_INFO& stream, KODI_VP_CONFIGURATION& configuration)
{
  const auto selected=CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
      "videoplayer.processor");
  auto& mgr=CServiceBroker::GetAddonMgr();
  ADDON::AddonPtr addon;
  if(!selected.empty())
  {
    if(!mgr.GetAddon(selected,addon,ADDON::AddonType::VIDEOPROCESSOR,
                     ADDON::OnlyEnabled::CHOICE_YES))
    {
      CLog::Log(LOGWARNING,"Video processing: {} is missing or disabled",selected);
      return {};
    }
  }
  else
  {
    ADDON::VECADDONS candidates;
    mgr.GetAddons(candidates,ADDON::AddonType::VIDEOPROCESSOR);
    if(candidates.size()>1)
      CLog::Log(LOGWARNING,"Video processing: select one of the {} enabled add-ons",candidates.size());
    if(candidates.size()!=1)return {};
    addon=candidates.front();
  }
  if(!mgr.IsCompatible(addon))
  {
    CLog::Log(LOGWARNING,"Video processing: {} {} does not match this version",addon->ID(),
              addon->Version().asString());
    return {};
  }
  const KODI_VP_HOST host{KODI_VP_ABI_VERSION,sizeof(KODI_VP_HOST),
    [](uint32_t level,const char* message) {
      CLog::Log(level==KODI_VP_ERROR?LOGERROR:
                level==KODI_VP_WARNING?LOGWARNING:LOGINFO,"{}",message);
    }};
  const auto path=CSpecialProtocol::TranslatePath(addon->LibPath());
  auto module=Registry::Open(addon->ID(),path,host);
  if(!module)
  {
    CLog::Log(LOGERROR,"Video processing: {} not loaded from {}",addon->ID(),path);
    return {};
  }
  const KODI_VP_SETTINGS settings{addon.get(), [](void* context,const char* key,int32_t fallback) -> int32_t {
    int value=fallback;
    static_cast<ADDON::IAddon*>(context)->GetSettingInt(key,value);
    return value;
  }};
  if(!module->Api()->configure(&stream,&settings,&configuration) ||
     !std::isfinite(configuration.preferred_fps) || configuration.preferred_fps<=0 ||
     !std::isfinite(configuration.fallback_fps) || configuration.fallback_fps<=0)return {};
  stream.quality=configuration.quality;
  stream.target_fps=configuration.preferred_fps;
  if(!module->Api()->supports_stream(&stream))
  {
    CLog::Log(LOGWARNING,"Video processing: {} does not support this stream or ABI",addon->ID());
    return {};
  }
  CLog::Log(LOGINFO,"Video processing: loaded {} ABI {} from {}",module->Api()->name,
            module->Api()->version,path);
  return module;
}

struct PreparedField
{
  PreparedField(const KODI_VP_FIELD& field,std::shared_ptr<Module> owner)
    : module(std::move(owner)), handle(field.handle), phase(field.phase), exact(field.exact!=0) {}
  ~PreparedField() { if(handle)module->Api()->field_release(handle); }
  PreparedField(const PreparedField&)=delete;
  PreparedField& operator=(const PreparedField&)=delete;
  const std::shared_ptr<Module> module;
  void* const handle;
  const float phase;
  const bool exact;
};

class Renderer
{
public:
  explicit Renderer(std::shared_ptr<Module> module)
    : m_module(std::move(module)),m_context(m_module?m_module->Api()->render_create():nullptr){}
  ~Renderer() {if(m_context)m_module->Api()->render_destroy(m_context);}
  Renderer(const Renderer&)=delete;
  Renderer& operator=(const Renderer&)=delete;
  const std::shared_ptr<Module>& Owner() const { return m_module; }
  void Clear() {if(m_context)m_module->Api()->render_clear(m_context);}
  bool Render(const KODI_VP_RENDER_REQUEST& request,KODI_VP_TEXTURES& textures)
  {
    return m_context && m_module->Api()->render(m_context,&request,&textures);
  }

private:
  const std::shared_ptr<Module> m_module;
  void* m_context{};
};
}

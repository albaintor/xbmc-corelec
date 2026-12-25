// SPDX-License-Identifier: GPL-2.0-or-later
#include "VideoProcessingAPI.h"
#include "AM9Adla.h"
#include "AM9RenderBackend.h"

#include <memory>
#include <new>
#include <cmath>

namespace
{
using Field = std::shared_ptr<AM9::AdlaFlow>;

bool Valid(const KODI_VP_PAIR& pair)
{
  return pair.format==KODI_VP_I420 &&
         ((pair.views==1 && pair.layout==KODI_VP_LAYOUT_MONO) ||
          (pair.views==2 && pair.layout==KODI_VP_LAYOUT_SBS)) &&
         pair.width>=32 && pair.width<=3840 && pair.height>=32 && pair.height<=1088 &&
         !(pair.width%(2*pair.views)) && !(pair.height%2) &&
         pair.quality>=1 && pair.quality<=4;
}

bool Planes(const KODI_VP_PAIR& pair, const KODI_VP_FRAME& frame)
{
  for(int p=0;p<3;++p)
    if(!frame.planes[p].data || frame.planes[p].stride<int(pair.width>>(p!=0)))
      return false;
  return true;
}

void* PrepareCreate(const KODI_VP_STREAM_INFO* stream) noexcept
{
  if(!stream || stream->quality!=4 || (stream->views!=1 && stream->views!=2))return nullptr;
  try
  {
    int mode=0;
    const bool device=access("/dev/adla0",R_OK|W_OK)==0;
    const bool library=access("/usr/lib/librife-adla.so",R_OK)==0;
    const auto available=[](const char* directory)
    {
      for(int i=0;i<4;++i)
      {
        const auto file=std::string("/usr/share/am9/rife/")+directory+"if"+std::to_string(i)+".adla";
        if(access(file.c_str(),R_OK)!=0)return false;
      }
      return true;
    };
    const bool disabled=access("/storage/.config/am9-disable-adla",F_OK)==0;
    std::unique_ptr<AM9::Adla> worker;
    if(device && library && !disabled)
    {
      mode=AM9::AdlaMode(stream->views,stream->source_fps,available("ultimate/"),available("hd/"));
      if(mode || available(""))worker=std::make_unique<AM9::Adla>(mode);
    }
    if(!worker)
      AM9::ModuleLog(KODI_VP_INFO,"AM9 ADLA unavailable deviceRW={} library={} disabled={}",device,library,disabled);
    AM9::ModuleLog(KODI_VP_INFO,"AM9 RIFE backend={} mode={}",worker?"ADLA + GLES":"GLES",mode);
    return worker.release();
  }
  catch(...) { return nullptr; }
}

void PrepareDestroy(void* context) noexcept
{
  delete static_cast<AM9::Adla*>(context);
}

uint32_t PrepareReuses(void* context,uint64_t serial,uint32_t views) noexcept
{
  return static_cast<AM9::Adla*>(context)->Reuses(serial,views);
}

uint32_t PrepareSubmit(void* context,const KODI_VP_PREPARE_REQUEST* request,
                       KODI_VP_FIELD* output) noexcept
{
  if(!request || !output || !Valid(request->pair) ||
     !Planes(request->pair,request->pair.current) || !Planes(request->pair,request->pair.future) ||
     !std::isfinite(request->next_pts_us) || !std::isfinite(request->interval_us) ||
     !std::isfinite(request->start_pts_us) || !std::isfinite(request->end_pts_us) ||
     request->interval_us<=0 || request->end_pts_us<=request->start_pts_us)
    return 0;
  auto image=[](const KODI_VP_FRAME& frame)
  {
    AM9::Image result;
    for(int p=0;p<3;++p)
    {
      result.plane[p]=const_cast<uint8_t*>(frame.planes[p].data);
      result.stride[p]=frame.planes[p].stride;
    }
    return result;
  };
  uint32_t count=0;
  try
  {
    const auto& p=request->pair;
    auto fields=static_cast<AM9::Adla*>(context)->Submit(image(p.current),image(p.future),
      p.width,p.height,p.views,request->next_pts_us,request->interval_us,
      request->start_pts_us,request->end_pts_us,p.current.serial,p.future.serial,
      (p.flags & KODI_VP_DUPLICATE_VIEW)!=0,(p.flags & KODI_VP_DISPLAY_CLOCKED)!=0);
    for(auto& field:fields)
    {
      if(count==KODI_VP_MAX_FIELDS)break;
      auto token=std::make_unique<Field>(std::move(field));
      const auto phase=(*token)->phase;
      const uint32_t exact=(*token)->exact;
      output[count++]={token.release(),phase,exact};
    }
  }
  catch(...) { /* existing handles remain valid */ }
  return count;
}

void FieldRelease(void* field) noexcept
{
  delete static_cast<Field*>(field);
}

void* RenderCreate() noexcept
{
  return new(std::nothrow) AM9::RenderBackend;
}

void RenderClear(void* context) noexcept
{
  static_cast<AM9::RenderBackend*>(context)->Clear();
}

void RenderDestroy(void* context) noexcept
{
  auto* renderer=static_cast<AM9::RenderBackend*>(context);
  renderer->Clear();
  delete renderer;
}

uint32_t Render(void* context,const KODI_VP_RENDER_REQUEST* request,
                KODI_VP_TEXTURES* textures) noexcept
{
  if(!request || !textures || !Valid(request->pair) ||
     !Planes(request->pair,request->pair.current) || !Planes(request->pair,request->pair.future) ||
     !std::isfinite(request->phase) || request->phase<0 || request->phase>1)
    return 0;
  try { return static_cast<AM9::RenderBackend*>(context)->Render(*request,*textures); }
  catch(...) { return 0; }
}

const KODI_VP_API api{KODI_VP_ABI_VERSION,sizeof(KODI_VP_API),"AM9 MEMC",
  PrepareCreate,PrepareDestroy,PrepareReuses,PrepareSubmit,FieldRelease,
  RenderCreate,RenderClear,RenderDestroy,Render};
}

extern "C" __attribute__((visibility("default")))
const KODI_VP_API* kodi_video_processor_query(const KODI_VP_HOST* host) noexcept
{
  if(!host || host->version!=KODI_VP_ABI_VERSION || host->size<sizeof(KODI_VP_HOST))
    return nullptr;
  AM9::moduleLog=host->log;
  return &api;
}

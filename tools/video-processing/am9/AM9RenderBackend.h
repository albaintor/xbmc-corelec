// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "AM9GLES.h"
#include "AM9ModuleLog.h"
#include <memory>

namespace AM9
{
class RenderBackend
{
  std::unique_ptr<GPU> m_am9;
  bool m_am9Fallback{};
public:
  void Clear()
  {
    if(m_am9)m_am9->Clear();
    m_am9Fallback=false;
  }
  bool Render(const KODI_VP_RENDER_REQUEST& request,KODI_VP_TEXTURES& textures)
  {
    const auto flags=request.pair.flags;
    const bool clocked=(flags & KODI_VP_DISPLAY_CLOCKED)!=0;
    const bool held=(flags & KODI_VP_HELD)!=0;
    const struct
    {
      uint64_t streamId,outputId;
      int views,quality;
      unsigned filmSteps;
      double targetFps;
      bool useAdla,cut;
    } meta{request.stream_id,request.output_id,int(request.pair.views),int(request.pair.quality),
           request.film_steps,request.target_fps,(flags & KODI_VP_PREPARED)!=0,
           (flags & KODI_VP_SCENE_CUT)!=0};
    const float rawPhase=request.phase;
    const float phase=meta.cut?rawPhase:FilmPhase(rawPhase,meta.filmSteps);
    const bool endpoint=(clocked && rawPhase>=.999f) ||
                        (meta.filmSteps && !meta.cut && phase>=.999f);
    const float synthesis=(endpoint || meta.cut)?0.f:phase;
    const uint64_t drawId=request.presentation_id;
    bool active=false;
    if(!m_am9)m_am9=std::make_unique<GPU>();
    if (m_am9->streamId!=meta.streamId)
    {
      m_am9->Clear();
      m_am9->adaptive=true;
      m_am9->warpScale=0;
      m_am9->slowWindows=0;
      m_am9->lean=true;
      m_am9->projectionOnly=true;
      m_am9->stereoRefine=meta.views==2 && !clocked && m_am9->lean &&
                           access("/storage/.config/am9-no-stereo-refine",F_OK)!=0;
      m_am9->temporal=access("/storage/.config/am9-hd-temporal",F_OK)==0;
      m_am9->skipImport=access("/storage/.config/am9-dmabuf-no-egl",F_OK)==0;
      m_am9->neuralMode=0;
      m_am9->net.allowCompute=true;
      m_am9->refinement=-1;
      m_am9->streamId=meta.streamId;
      m_am9->ceiling=meta.quality;
      m_am9->start=0;
      m_am9->lastId=0;
      m_am9Fallback=false;
    }
    m_am9->precompute=!endpoint && !meta.cut && !meta.useAdla;
    if(meta.cut)m_am9->historyEnd[0]=m_am9->historyEnd[1]=0;
    // Exact results are published independently for each presentation time.
    m_am9->adlaData=nullptr;
    const auto* handle=static_cast<const std::shared_ptr<AdlaFlow>*>(request.prepared_field);
    const auto* adla=handle ? handle->get() : nullptr;
    m_am9->adlaExact=adla && adla->exact;
    const int aw=adla ? adla->width : 128;
    m_am9->adlaWidth=aw;
    if(!endpoint && (aw==128 || aw==192 || aw==256) && !m_am9Fallback && meta.useAdla && adla && adla->ready.load(std::memory_order_acquire) &&
       adla->data.size()==size_t(meta.views)*aw*aw*2)
    {
      const bool aligned=adla->aligned.load(std::memory_order_acquire);
      m_am9->adlaData=aligned?adla->vectors.data():adla->data.data();
      m_am9->gridW=aligned?adla->gridW:0;
      m_am9->gridH=aligned?adla->gridH:0;
      m_am9->pan=adla->pan;
    }
    auto frame = [](const KODI_VP_FRAME& source)
    {
      GPU::Frame f;
      f.serial=source.serial;
      // The request and its borrowed pointers are valid throughout Render.
      f.buffer=const_cast<KODI_VP_FRAME*>(&source);
      f.sync=[](void* ptr,bool start)
      {
        const auto* src=static_cast<const KODI_VP_FRAME*>(ptr);
        if(src->sync_cpu)src->sync_cpu(src->buffer,start?1u:0u);
      };
      f.fd=source.planes[0].dma_fd;
      for(int p=0;p<3;++p)
      {
        f.plane[p]=const_cast<uint8_t*>(source.planes[p].data);
        f.stride[p]=source.planes[p].stride;
        f.offset[p]=source.planes[p].offset;
        if(source.planes[p].dma_fd!=f.fd)f.fd=-1;
      }
      return f;
    };
    GLuint ids[3]{};
    auto render = [&](int quality)
    {
      // Both eye passes sample the same packed YUV output with different UVs.
      const auto view=request.eye;
      const bool reuse=view==KODI_VP_RIGHT && drawId &&
                       m_am9->leftOutput==drawId;
      m_am9->leftOutput=0;
      if (reuse)
      {
        std::copy_n(m_am9->packedIds,3,ids);
        ++m_am9->eyeReuse;
        m_am9->adlaData=nullptr;
        return true;
      }
      // At the end of an interval, present B unchanged. Never extrapolate
      // an expired field or cross a scene cut while waiting for the next pair.
      const auto first=endpoint?frame(request.pair.future):frame(request.pair.current);
      // Only consecutive native endpoints may bypass Render. No retained
      // decoder buffers. Clear() invalidates the cache with the textures.
      const bool nativeFilm=meta.filmSteps && !meta.cut && synthesis==0.f &&
                            !(clocked && held);
      const bool repeat=nativeFilm && first.serial && m_am9->filmSource==first.serial &&
                        m_am9->Resident(first.serial) && m_am9->level==quality;
      bool ok=true;
      if(repeat)
        std::copy_n(m_am9->filmIds,3,ids);
      else
        ok=m_am9->Render(first,frame(request.pair.future),
                         int(request.pair.width),int(request.pair.height),meta.views,quality,synthesis,
                         "/usr/share/kodi/am9/flownet.bin",ids);
      m_am9->filmSource=ok && nativeFilm?first.serial:0;
      if(m_am9->filmSource)std::copy_n(ids,3,m_am9->filmIds);
      m_am9->adlaData=nullptr;
      if (ok && view==KODI_VP_LEFT)
      {
        std::copy_n(ids,3,m_am9->packedIds);
        m_am9->leftOutput=drawId;
      }
      if (m_am9->prior && !m_am9->reportedPrior)
      {
        ModuleLog(KODI_VP_WARNING,"AM9 GLES pre-existing GL error {} before MEMC",m_am9->prior);
        m_am9->reportedPrior=true;
      }
      // A skipped tick with a redrawn one is jitter, without it a missed refresh.
      if(ok && drawId==m_am9->lastId)++m_am9->redrawn;
      if (ok && drawId!=m_am9->lastId)
      {
        auto& g=*m_am9;
        if(meta.useAdla && synthesis>.025f)
        {
          if(g.useExternal)++g.used;else ++g.missed;
          if(g.useExternal && g.fieldAligned)++g.refined;
          if(!g.reportedAdla && g.useExternal)
          {
            g.reportedAdla=true;
            ModuleLog(KODI_VP_INFO,"AM9 RIFE ADLA first field rendered views={} width={} exact={} trajectory={} visibility=v4",meta.views,aw,g.externalExact,g.fieldAligned?"aligned-v2":g.stereoRefine && aw==192 && !g.externalExact?"stereo-v1":g.lean?"compact-v4":g.externalExact?"anchored-v2":aw==256?"guided-hd":"midpoint");
          }
        }
        const bool discontinuity=drawId<g.lastId || drawId-g.lastId>30;
        g.lastId=drawId;
        const double now=std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if (!g.start || discontinuity || now-g.last>0.5)
        {
          g.start=now;
          g.windowId=drawId;
          g.filmRepeats=0;
          g.total=g.count=g.late=g.held=g.redrawn=0;
          g.used=g.missed=g.refined=0;
          g.maxGap=0;
          ModuleLog(KODI_VP_INFO,"AM9 GLES ready level={} views={} {}x{} adaptive={} fine={}",quality,
                    meta.views,int(request.pair.width),int(request.pair.height),g.adaptive,g.Depth());
          if (quality==4)
            ModuleLog(KODI_VP_INFO,"AM9 RIFE {}x{} exact={} compute={} {}",
                      g.net.W,g.net.H,g.precise,g.net.compute.id!=0,g.net.compute.reason);
        }
        else
        {
          const double gap=(now-g.last)*1000.0;
          g.maxGap=std::max(g.maxGap,gap);
          if (gap>25.0) ++g.late;
          ++g.total;
          if(repeat)++g.filmRepeats;
          if (synthesis>0.025f) ++g.count;
          if (clocked && held) ++g.held;
          if (now-g.start>=5.0 ||
              (quality==4 && g.adaptive && now-g.start>=2.0 &&
               g.total<(now-g.start)*double(meta.targetFps)*.40 &&
               drawId-g.windowId>g.total*1.5))
          {
            const double seconds=now-g.start;
            const double display=request.display_fps?request.display_fps():meta.targetFps;
            const auto produced=drawId-g.windowId;
            ModuleLog(KODI_VP_INFO,"AM9 GLES level={} submitted/s={:.2f} interpolated/s={:.2f} gaps>25ms={} maxGap={:.1f}ms generated/s={:.2f} skipped={} display={:.3f}",
                      quality,g.total/seconds,g.count/seconds,g.late,g.maxGap,
                      double(produced)/seconds,produced>g.total?produced-g.total:0,display);
            if(meta.filmSteps)
              ModuleLog(KODI_VP_INFO,"AM9 GLES 2x-repeat cached/s={:.2f} display={:.3f}",
                        g.filmRepeats/seconds,display);
            g.filmRepeats=0;
            if(clocked)
              ModuleLog(KODI_VP_INFO,"AM9 GLES MVC display-clock held={} redrawn={} raster={}x{} pair={}",
                        g.held,g.redrawn,g.WarpExtent(g.width,2*g.views),g.WarpExtent(g.height,2),meta.outputId);
            if(meta.useAdla)
            {
              ModuleLog(KODI_VP_INFO,"AM9 RIFE ADLA interpolated={} aligned={} fallbackFast={} historyPairs={} eyeReuse={}",g.used,g.refined,g.missed,g.historyPairs,g.eyeReuse);
              if(g.dma.imported || g.dma.copied)
                ModuleLog(KODI_VP_INFO,"AM9 GLES DMA-BUF imported={} uploaded={} noSlot={} disabled={} reused={} retry={}",
                          g.dma.imported,g.dma.copied,g.dma.fallback,g.dma.disabled || g.skipImport,g.dma.reused,g.dma.reuseFailed);
              auto& t=g.times.samples;
              ModuleLog(KODI_VP_INFO,"AM9 GLES profile upload/motion/warp CPUms={:.2f}/{:.2f}/{:.2f} GPUms={:.2f}/{:.2f}/{:.2f} samples={}/{}/{} timer={} compact={} projection={}",
                        t[0].CPU(),t[1].CPU(),t[2].CPU(),t[0].GPUms(),t[1].GPUms(),t[2].GPUms(),
                        t[0].valid,t[1].valid,t[2].valid,g.times.supported,g.lean,g.projectionOnly);
              for(auto& sample:t)sample.Reset();
              if(g.stereoRefine && g.used>g.missed*4 && g.total/seconds<.95*meta.targetFps)
              {
                g.stereoRefine=false;
                ModuleLog(KODI_VP_INFO,"AM9 GLES stereo refinement disabled for cadence");
              }
              if(g.lean && !g.projectionOnly && g.used>g.missed*4 &&
                 AM9::GPU::NextLevel(2,meta.targetFps,display,seconds,produced,g.total)==1)
              {
                g.projectionOnly=true;
                ModuleLog(KODI_VP_INFO,"AM9 GLES reducing refinement, retaining ADLA trajectories");
              }
              g.used=g.missed=g.refined=0;
            }
            // Keep the source/NPU quality unchanged. Reduce only the stereo
            // warp raster when sustained skips prove the output is overloaded.
            if(meta.views==2 && seconds>=5.0 && display>=meta.targetFps*.97 &&
               g.total/seconds<.90*meta.targetFps && produced>g.total*1.10)
            {
              if(++g.slowWindows>=2 && g.ReduceStereoWarp())
              {
                g.slowWindows=0;
                ModuleLog(KODI_VP_WARNING,"AM9 GLES stereo warp {}x{} source={}x{}",
                          g.WarpExtent(g.width,2*g.views),g.WarpExtent(g.height,2),g.width,g.height);
              }
            }
            else g.slowWindows=0;
            const int nextLevel=AM9::GPU::NextLevel(quality,meta.targetFps,display,seconds,produced,g.total);
            const bool overload=nextLevel<quality && g.adaptive;
            if (overload && !(quality==4 && nextLevel==1) && g.Reduce())
            {
              ModuleLog(KODI_VP_WARNING,"AM9 GLES reduced work level={} fine={} RIFE mode={}",
                        quality,g.Depth(),g.neuralMode);
            }
            else if (overload)
            {
              g.refinement=0;
              g.ceiling=nextLevel;
              ModuleLog(KODI_VP_WARNING,"AM9 GLES cadence fallback {} -> {} requested={}",quality,nextLevel,meta.quality);
            }
            g.windowId=drawId;
            g.start=now;
            g.total=g.count=g.late=g.held=g.redrawn=0;
            g.maxGap=0;
          }
        }
        g.last=now;
      }
      return ok;
    };
    if (!m_am9->failed)
    {
      const int effective=(m_am9Fallback || meta.useAdla || (clocked && meta.quality==4))
                          ? 1 : std::min(meta.quality,m_am9->ceiling);
      active=render(effective);
      if (!active && effective==4 && m_am9->net.compute.id)
      {
        ModuleLog(KODI_VP_WARNING,"AM9 RIFE compute failed, retrying fragment path: {}",m_am9->error);
        m_am9->Clear();
        m_am9->net.allowCompute=false;
        active=render(effective);
      }
      if (!active && (effective==4 || (meta.useAdla && !m_am9Fallback)))
      {
        ModuleLog(KODI_VP_WARNING,"AM9 RIFE unavailable, using Fast GLES: {}",m_am9->error);
        m_am9Fallback=true;
        m_am9->Clear();
        active=render(1);
      }
      if (!active)
      {
        ModuleLog(KODI_VP_ERROR,"AM9 GLES failed, repeating source frames: {}",m_am9->error);
        m_am9->failed=true;
      }
    }
    if(active)
    {
      std::copy_n(ids,3,textures.ids);
      textures.layout=request.pair.layout;
    }
    return active;
  }
};
}

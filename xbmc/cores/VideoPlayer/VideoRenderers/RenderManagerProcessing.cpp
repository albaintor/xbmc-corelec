// SPDX-License-Identifier: GPL-2.0-or-later
// Presentation of processed video. Kept apart from RenderManager.cpp, which
// changes often upstream.

#include "RenderManager.h"

#include "RenderInfo.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoProcessing/PresentationClock.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <mutex>

using namespace std::chrono_literals;

void CRenderManager::UpdateProcessingOutput()
{
  std::unique_lock lock(m_statelock);
  // A modeset clears the vendor InfoFrame even when the layout is unchanged.
  auto output=m_processingOutput;
  if (output!=VideoStereoOutput::Off)
  {
    const auto mode=CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode();
    if (mode==RenderStereoMode::SPLIT_HORIZONTAL) output=VideoStereoOutput::TAB;
    if (mode==RenderStereoMode::SPLIT_VERTICAL) output=VideoStereoOutput::SBS;
    if (mode==RenderStereoMode::MONO) output=VideoStereoOutput::Off;
  }
  CServiceBroker::GetWinSystem()->SetVideoStereoOutput(output,m_processingResignal.exchange(false));
}

bool CRenderManager::PrepareTemporalFrame()
{
  // FrameMove holds the presentation lock. One source pair stays in the
  // renderer across two or three HDMI refreshes; never enqueue phases.
  const int head=!m_queued.empty()?m_queued.front():m_presentsource;
  if (head<0 || m_Queue[head].processingFps<=0.0)
    return false;
  if (m_dvdClock.GetClockSpeed()<0.0)
  {
    m_pRenderer->SetProcessingPresentation(-1,0.f,0,false);
    m_temporalClock.Reset();
    return false;
  }
  if (!m_showVideo && !m_forceNext)
    return true;

  if (!m_queued.empty())
    m_presentTimer.Set(1000ms);

  const bool commit=m_videoDelayCommit.exchange(false);
  const int videoDelay=m_videoDelay;
  if (videoDelay!=m_appliedVideoDelay)
  {
    m_dvdClock.GetVsyncPhase().ShiftVsyncPhase(DVD_MSEC_TO_TIME(videoDelay-m_appliedVideoDelay));
    m_appliedVideoDelay=videoDelay;
  }
  if (commit)m_dvdClock.GetVsyncPhase().CommitVsyncShift();

  const int active=m_presentsource;
  const auto& first=m_Queue[head];
  const bool paused=m_dvdClock.IsPaused();
  int epoch=0;
  double adjust=0.0;
  const double display=m_displayFps;
  const double clock=display>0.0?GetVsyncEdgeClock(epoch,adjust):m_dvdClock.GetClock();
  m_displayLatency=CalcDisplayLatency(head);
  const double latency=m_displayLatency;
  const double anchor=active>=0 && m_Queue[active].processingStream==first.processingStream
                           ? m_Queue[active].pts:first.pts;
  const uint64_t previousTick=m_temporalClock.tick;
  const double sample=m_temporalClock.Sample(clock+latency,anchor,
                                         display>0.0?display:first.processingFps,
                                         first.processingStream,paused,m_forceNext);
  VideoProcessing::presentedTime.Publish(first.processingStream,sample);

  int chosen=-1;
  if (!m_queued.empty() && (m_forceNext || !paused || active<0))
  {
    // Drop only whole, obsolete source pairs. A timestamp within a pair
    // determines the synthesis phase, regardless of when it was queued.
    for (int index:m_queued)
    {
      if (m_Queue[index].processingFps<=0.0 ||
          m_Queue[index].processingStream!=first.processingStream)
        break;
      if (!m_forceNext && !VideoProcessing::PairDue(m_Queue[index].pts,sample))
        break;
      chosen=index;
      if (m_forceNext)break;
    }
  }

  if (chosen>=0)
  {
    while(m_queued.front()!=chosen)
    {
      m_discard.push_back(m_queued.front());
      m_queued.pop_front();
      ++m_QueueSkip;
      ++m_temporalDrops;
    }
    if(m_presentsourcePast>=0)
    {
      m_discard.push_back(m_presentsourcePast);
      m_presentsourcePast=-1;
    }
    if(active>=0)m_discard.push_back(active);
    m_presentsource=chosen;
    m_queued.pop_front();
    m_presentstep=PRESENT_FRAME;
    m_presentevent.notifyAll();
  }
  else if (m_presentstep!=PRESENT_FRAME)
    m_presentstep=m_queued.empty()?PRESENT_IDLE:PRESENT_READY;

  if(m_presentsource<0)return true;
  const auto& pair=m_Queue[m_presentsource];
  const double lag=std::max(0.0,sample-pair.pts-pair.processingDuration);
  const bool held=lag>1000.0;
  const float phase=VideoProcessing::PairPhase(sample,pair.pts,pair.processingDuration);
  m_pRenderer->SetProcessingPresentation(m_presentsource,phase,m_temporalClock.tick,held);
  m_presentpts=std::clamp(sample,pair.pts,pair.pts+std::max(0.0,pair.processingDuration))-latency;
  m_lateframes=0;
  if(m_displayReset){m_displayReset=false;m_QueueSkip=0;}

  if(m_temporalClock.tick!=previousTick && !paused)
  {
    const auto& newest=m_queued.empty()?pair:m_Queue[m_queued.back()];
    m_temporalAhead+=(newest.pts+newest.processingDuration-sample)/1000.0;
    m_temporalAge+=lag/1000.0;
    m_temporalMaxAge=std::max(m_temporalMaxAge,lag/1000.0);
    if(held)++m_temporalSolo;
    if(++m_temporalPresents==300)
    {
      CLog::Log(LOGINFO,"AM9 MEMC MVC clock lagMs={:.1f} maxMs={:.1f} held={} pairDrops={} queued={} aheadMs={:.1f}",
                m_temporalAge/300.0,m_temporalMaxAge,m_temporalSolo,m_temporalDrops,m_queued.size(),m_temporalAhead/300.0);
      m_temporalAge=m_temporalMaxAge=m_temporalAhead=0;
      m_temporalPresents=m_temporalDrops=m_temporalSolo=0;
    }
  }
  return true;
}

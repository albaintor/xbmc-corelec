// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace VideoProcessing
{
// A pair is selected by source PTS. The presentation clock, not the
// decoder, determines which interpolation instant belongs to this refresh.
inline bool PairDue(double pts,double sample)
{
  return pts<=sample+1000.0; // Matroska timecodes have millisecond precision.
}
inline float PairPhase(double sample,double pts,double duration)
{
  if(duration<=0.0)return 0.f;
  if(sample>=pts+duration-1000.0)return 1.f;
  return static_cast<float>(std::clamp((sample-pts)/duration,0.0,1.0));
}

struct PresentationClock
{
  uint64_t stream{},tick{};
  int64_t step{};
  double origin{},period{},pts{},bias{};
  bool valid{},locked{};
  void Reset(){*this=PresentationClock{};}
  // Quantize the media clock to the HDMI refresh lattice. Retain the same
  // tick on repeated draws or pause; a forward stall advances directly
  // to the current media time, not through an obsolete queue of phases.
  double Sample(double clock,double first,double fps,uint64_t id,bool hold,bool force)
  {
    const double p=1000000.0/std::max(1.0,fps);
    if(!valid || stream!=id || force || std::abs(p-period)>1.0 ||
       (!hold && step>0 && clock<pts-500000.0))
    {
      valid=true;
      stream=id;
      origin=first;
      period=p;
      step=0;
      pts=first;
      locked=false;
      ++tick;
      if(force || hold)return pts;
    }
    if(hold)return pts;
    // Playback starts and audio corrections leave an arbitrary offset
    // between the media clock and this lattice. Near half a refresh, plain
    // rounding turns microseconds of jitter into repeated and skipped ticks.
    // Round around the tracked offset instead.
    const double at=(clock-origin)/period;
    if(!locked)
    {
      bias=at-std::round(at);
      locked=true;
    }
    const auto n=std::max<int64_t>(0,std::llround(at-bias));
    if(n>step)
    {
      tick+=static_cast<uint64_t>(n-step);
      step=n;
      pts=origin+step*period;
    }
    // Follow slow drift, move away quickly from a new half-refresh offset,
    // and ignore the lead before the first source timestamp.
    const double error=at-bias-static_cast<double>(n);
    if(std::abs(error)<=.5)
      bias+=error*(std::abs(error)>.4?.5:.02);
    // Bound the A/V offset with a single skipped or repeated tick. Whole
    // periods keep the interpolation phases on the same source lattice.
    if(bias>.75)
    {
      origin+=period;
      bias-=1.0;
    }
    else if(bias<-.75)
    {
      origin-=period;
      bias+=1.0;
      ++step;
    }
    return pts;
  }
};

// Media time of the latest refresh, published by the renderer for the codec
// that feeds it. A reader of another stream never sees a stale lead.
struct PresentedTime
{
  std::atomic<int64_t> pts{};
  std::atomic<uint64_t> stream{};
  void Publish(uint64_t id,double at)
  {
    pts.store(std::llround(at),std::memory_order_relaxed);
    stream.store(id,std::memory_order_release);
  }
  bool Read(uint64_t id,double& at) const
  {
    if(stream.load(std::memory_order_acquire)!=id)return false;
    at=static_cast<double>(pts.load(std::memory_order_relaxed));
    return true;
  }
};
inline PresentedTime presentedTime;

inline bool CadenceMatch(double mode,double target)
{
  return std::abs(mode-target)<0.01;
}

}

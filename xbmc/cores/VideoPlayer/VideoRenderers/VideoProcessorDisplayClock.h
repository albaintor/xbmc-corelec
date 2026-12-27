/*
 *  Copyright (C) 2026 Team CoreELEC
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "cores/VideoPlayer/Interface/TimingConstants.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

struct CVideoProcessorDisplayClock
{
  uint64_t tick{0};
  int64_t step{0};
  double origin{0.0}, period{0.0}, pts{0.0}, bias{0.0};
  bool valid{false}, locked{false};

  void Reset()
  {
    const auto previous = tick;
    *this = CVideoProcessorDisplayClock{};
    tick = previous;
  }

  // Keep the same tick during repeated draws and pause; skip obsolete ticks
  // when the display falls behind the media clock.
  double Sample(double clock, double first, double fps, bool hold, bool force)
  {
    const double p = DVD_TIME_BASE / std::max(1.0, fps);
    if (!valid || force || std::abs(p - period) > 1.0 ||
        (!hold && step > 0 && clock < pts - 500000.0))
    {
      valid = true;
      origin = first;
      period = p;
      step = 0;
      pts = first;
      locked = false;
      ++tick;
      if (force || hold)
        return pts;
    }
    if (hold)
      return pts;

    // Lock the lattice to the observed phase: at half a refresh, rounding
    // around zero would turn clock jitter into alternating skips and repeats.
    const double at = (clock - origin) / period;
    if (!locked)
    {
      bias = at - std::round(at);
      locked = true;
    }
    const auto n = std::max<int64_t>(0, std::llround(at - bias));
    if (n > step)
    {
      tick += static_cast<uint64_t>(n - step);
      step = n;
      pts = origin + step * period;
    }
    const double error = at - bias - static_cast<double>(n);
    if (std::abs(error) <= 0.5)
      bias += error * (std::abs(error) > 0.4 ? 0.5 : 0.02);
    // Keep the A/V offset bounded without changing the source-phase lattice.
    if (bias > 0.75)
    {
      origin += period;
      bias -= 1.0;
    }
    else if (bias < -0.75)
    {
      origin -= period;
      bias += 1.0;
      ++step;
    }
    return pts;
  }
};

inline bool VideoProcessorPairDue(double pts, double sample)
{
  return pts <= sample + 1000.0;
}

inline double VideoProcessorPhase(double sample, double pts, double duration)
{
  if (duration <= 0.0)
    return 0.0;
  if (sample >= pts + duration - 1000.0)
    return 1.0;
  return std::clamp((sample - pts) / duration, 0.0, 1.0);
}

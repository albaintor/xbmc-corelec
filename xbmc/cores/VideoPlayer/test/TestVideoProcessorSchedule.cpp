/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Video/VideoProcessorSchedule.h"
#include "cores/VideoPlayer/VideoRenderers/VideoProcessorDisplayClock.h"

#include <cmath>

#include <gtest/gtest.h>

namespace
{
// Timestamps of 23.976 fps film as Matroska stores them
double GetFilmPts(int picture)
{
  return DVD_MSEC_TO_TIME(std::round(picture * 1001.0 / 24.0));
}
} // namespace

TEST(TestVideoProcessorSchedule, OutputsAreEvenAndBetweenTheirSources)
{
  for (const int rate : {24, 48, 60})
  {
    CVideoProcessorSchedule schedule(rate * 1000.0 / 1001.0);
    schedule.Start(GetFilmPts(0));

    int outputs = 0;
    for (int i = 0; i < 24; ++i)
    {
      for (; schedule.IsDue(GetFilmPts(i + 1)); schedule.Advance(), ++outputs)
      {
        const double expected = outputs * 24.0 / rate - i;
        EXPECT_NEAR(DVD_MSEC_TO_TIME(outputs * 1001.0 / rate), schedule.Pts(), 1.0);
        EXPECT_NEAR(expected, schedule.Position(GetFilmPts(i), GetFilmPts(i + 1)), 0.03);
      }
    }
    EXPECT_EQ(rate, outputs);
  }
}

TEST(TestVideoProcessorSchedule, DisplayClockRejectsHalfRefreshJitter)
{
  for (const double fps : {48.0, 60000.0 / 1001.0})
  {
    CVideoProcessorDisplayClock clock;
    const double period = DVD_TIME_BASE / fps;
    clock.Sample(period * 0.499, 0.0, fps, false, false);
    for (int i = 1; i < 300; ++i)
    {
      const auto previous = clock.tick;
      const double sample = clock.Sample((i + (i % 2 ? 0.501 : 0.499)) * period,
                                         0.0, fps, false, false);
      EXPECT_NEAR(sample, i * period, 0.01);
      EXPECT_EQ(clock.tick, previous + 1);
    }
    const auto previous = clock.tick;
    const double paused = clock.pts;
    EXPECT_EQ(clock.Sample(400 * period, 0.0, fps, true, false), paused);
    EXPECT_EQ(clock.tick, previous);
    EXPECT_NEAR(clock.Sample(305.499 * period, 0.0, fps, false, false),
                305 * period, 0.01);
    EXPECT_EQ(clock.tick, previous + 6);
    clock.Reset();
    EXPECT_EQ(clock.Sample(10000000.0, 10000000.0, fps, false, true), 10000000.0);
    EXPECT_GT(clock.tick, previous);
  }
}

TEST(TestVideoProcessorSchedule, DisplayPhaseHoldsEndpointAndToleratesRoundedPts)
{
  EXPECT_TRUE(VideoProcessorPairDue(42000.0, 41708.0));
  EXPECT_FALSE(VideoProcessorPairDue(42000.0, 40000.0));
  EXPECT_DOUBLE_EQ(VideoProcessorPhase(21000.0, 0.0, 42000.0), 0.5);
  EXPECT_DOUBLE_EQ(VideoProcessorPhase(41708.0, 0.0, 42000.0), 1.0);
  EXPECT_DOUBLE_EQ(VideoProcessorPhase(120000.0, 0.0, 42000.0), 1.0);
  EXPECT_DOUBLE_EQ(VideoProcessorPhase(-100.0, 0.0, 42000.0), 0.0);
}

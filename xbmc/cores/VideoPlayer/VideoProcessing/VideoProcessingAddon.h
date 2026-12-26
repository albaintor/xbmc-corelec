// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "VideoProcessingRegistry.h"
#include "addons/Addon.h"
#include "addons/addoninfo/AddonType.h"

namespace VideoProcessing
{
class ProcessorAddon final : public ADDON::CAddon
{
public:
  explicit ProcessorAddon(const ADDON::AddonInfoPtr& info)
    : CAddon(info,ADDON::AddonType::VIDEOPROCESSOR)
  {}
  bool IsInUse() const override { return Registry::InUse(ID()); }
};
}

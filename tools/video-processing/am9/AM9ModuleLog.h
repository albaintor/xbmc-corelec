// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "VideoProcessingAPI.h"
#include <fmt/format.h>
#include <utility>

namespace AM9
{
inline void (*moduleLog)(uint32_t, const char*) = nullptr;

template<class... Args>
void ModuleLog(uint32_t level, fmt::format_string<Args...> format, Args&&... args) noexcept
{
  if (!moduleLog) return;
  try
  {
    auto text = fmt::format(format, std::forward<Args>(args)...);
    moduleLog(level, text.c_str());
  }
  catch(...) {}
}
}

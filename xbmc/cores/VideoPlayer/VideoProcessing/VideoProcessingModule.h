// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "VideoProcessingAPI.h"

#include <memory>

#if defined(__linux__)
#include <dlfcn.h>
#endif

namespace VideoProcessing
{
// Module lifetime is explicit. Playback uses a process-lifetime instance:
// queued fields and the render thread can outlive the decoder.
class Module
{
public:
  Module(const Module&) = delete;
  Module& operator=(const Module&) = delete;
  Module() = default;
  ~Module() { Close(); }

  bool Open(const char* path, const KODI_VP_HOST& host)
  {
    if (m_api) return false;
#if defined(__linux__)
    m_handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!m_handle) return false;
    auto query = reinterpret_cast<KODI_VP_QUERY>(dlsym(m_handle, KODI_VP_QUERY_SYMBOL));
    const auto* api = query ? query(&host) : nullptr;
    if (api && api->version == KODI_VP_ABI_VERSION && api->size >= sizeof(KODI_VP_API) &&
        api->name && api->prepare_create && api->prepare_destroy && api->prepare_reuses &&
        api->prepare_submit && api->field_release && api->render_create &&
        api->render_clear && api->render_destroy && api->render)
    {
      m_api = api;
      return true;
    }
    Close();
#endif
    return false;
  }

  const KODI_VP_API* Api() const { return m_api; }

private:
  void Close()
  {
    m_api = nullptr;
#if defined(__linux__)
    if (m_handle) dlclose(m_handle);
#endif
    m_handle = nullptr;
  }

  void* m_handle{};
  const KODI_VP_API* m_api{};
};
}

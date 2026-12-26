// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "VideoProcessingAPI.h"

#include <memory>

#if defined(__linux__)
#include <dlfcn.h>
#endif

namespace VideoProcessing
{
// Shared ownership keeps the module loaded until the last frame and renderer release it.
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
    if (!m_handle)
    {
      const char* reason = dlerror();
      host.log(KODI_VP_ERROR, reason ? reason : "Video processor: library not loaded");
      return false;
    }
    auto query = reinterpret_cast<KODI_VP_QUERY>(dlsym(m_handle, KODI_VP_QUERY_SYMBOL));
    const auto* api = query ? query(&host) : nullptr;
    if (api && api->version == KODI_VP_ABI_VERSION && api->size >= sizeof(KODI_VP_API) &&
        api->name && api->configure && api->supports_stream && api->prepare_create && api->prepare_destroy && api->prepare_reuses &&
        api->prepare_reset && api->prepare_async && api->prepare_cut && api->prepare_submit && api->field_release && api->render_create &&
        api->render_clear && api->render_destroy && api->render)
    {
      m_api = api;
      return true;
    }
    host.log(KODI_VP_ERROR, "Video processor: incompatible library interface");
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

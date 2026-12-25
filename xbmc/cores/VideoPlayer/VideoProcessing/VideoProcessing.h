// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "VideoProcessingModule.h"

#include "utils/log.h"

#include <memory>

namespace VideoProcessing
{
inline const KODI_VP_API* Api()
{
  // Resolve only predefined local module locations, never a path from media.
  static const Module* module = []() -> Module* {
    auto candidate = std::make_unique<Module>();
    const KODI_VP_HOST host{KODI_VP_ABI_VERSION, sizeof(KODI_VP_HOST),
      [](uint32_t level, const char* message) {
        CLog::Log(level == KODI_VP_ERROR ? LOGERROR :
                  level == KODI_VP_WARNING ? LOGWARNING : LOGINFO, "{}", message);
      }};
    for (const char* path : {
           "/storage/.kodi/addons/video.processing.am9/libvideo-processing-am9.so",
           "/usr/lib/kodi/video-processing/libvideo-processing-am9.so"})
    {
      if (candidate->Open(path, host))
      {
        CLog::Log(LOGINFO, "Video processing: loaded {} ABI {} from {}", candidate->Api()->name,
                  candidate->Api()->version, path);
        return candidate.release();
      }
    }
    CLog::Log(LOGWARNING, "Video processing: no compatible native module; using default playback");
    return nullptr;
  }();
  return module ? module->Api() : nullptr;
}

struct PreparedField
{
  PreparedField(const KODI_VP_FIELD& field, const KODI_VP_API& api)
    : handle(field.handle), release(api.field_release), phase(field.phase), exact(field.exact!=0) {}
  ~PreparedField() { if (handle) release(handle); }
  PreparedField(const PreparedField&) = delete;
  PreparedField& operator=(const PreparedField&) = delete;
  void* const handle;
  void (*const release)(void*);
  const float phase;
  const bool exact;
};

class Renderer
{
public:
  Renderer() : m_api(Api()), m_context(m_api ? m_api->render_create() : nullptr) {}
  ~Renderer() { if (m_context) m_api->render_destroy(m_context); }
  Renderer(const Renderer&) = delete;
  Renderer& operator=(const Renderer&) = delete;
  void Clear() { if (m_context) m_api->render_clear(m_context); }
  bool Render(const KODI_VP_RENDER_REQUEST& request, KODI_VP_TEXTURES& textures)
  {
    return m_context && m_api->render(m_context, &request, &textures);
  }

private:
  const KODI_VP_API* m_api{};
  void* m_context{};
};
}

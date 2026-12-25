// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "VideoProcessing.h"

#include <vector>

namespace VideoProcessing
{
class Prepare
{
public:
  Prepare(std::shared_ptr<Module> module,const KODI_VP_STREAM_INFO& stream)
    : m_module(std::move(module)),m_api(m_module->Api()),
      m_context(m_api->prepare_create(&stream)) {}
  ~Prepare() { if (m_context) m_api->prepare_destroy(m_context); }
  Prepare(const Prepare&) = delete;
  Prepare& operator=(const Prepare&) = delete;
  bool Valid() const { return m_context != nullptr; }
  bool Reuses(uint64_t serial, int views) const
  {
    return m_context && m_api->prepare_reuses(m_context, serial, views);
  }
  std::vector<std::shared_ptr<PreparedField>> Submit(const KODI_VP_PREPARE_REQUEST& request)
  {
    if (!m_context) return {};
    struct Batch
    {
      const KODI_VP_API* api;
      KODI_VP_FIELD fields[KODI_VP_MAX_FIELDS]{};
      ~Batch()
      {
        for (auto& field : fields)
          if (field.handle) api->field_release(field.handle);
      }
    } batch{m_api};
    auto count = m_api->prepare_submit(m_context, &request, batch.fields);
    if (count > KODI_VP_MAX_FIELDS) count = KODI_VP_MAX_FIELDS;
    std::vector<std::shared_ptr<PreparedField>> result;
    result.reserve(count);
    for (unsigned i=0; i<count; ++i)
    {
      auto& field = batch.fields[i];
      if (!field.handle) continue;
      auto owned = std::make_shared<PreparedField>(field,m_module);
      field.handle = nullptr;
      result.push_back(std::move(owned));
    }
    return result;
  }

private:
  const std::shared_ptr<Module> m_module;
  const KODI_VP_API* m_api{};
  void* m_context{};
};
}

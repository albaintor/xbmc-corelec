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
  bool Async() const { return Valid() && m_api->prepare_async(m_context); }
  void Reset() { if (Valid()) m_api->prepare_reset(m_context); }
  bool Cut(const KODI_VP_PAIR& pair) const { return !Valid() || m_api->prepare_cut(m_context,&pair); }
  bool Disposable(const uint8_t* data,uint32_t size,int length) const
  { return Valid() && m_api->packet_disposable && m_api->packet_disposable(m_context,data,size,length); }
  void ObserveDecode(double interval,bool awaited,double source) const
  { if(m_api->observe_decode)m_api->observe_decode(m_context,interval,awaited,source); }
  double Pace() const { return m_api->decode_pace?m_api->decode_pace(m_context):0.; }
  bool Skip(double pts,double newest,double ahead,double source) const
  { return m_api->skip_packet && m_api->skip_packet(m_context,pts,newest,ahead,source); }
  bool Crossed(double from,double to) const
  { return m_api->skipped_between && m_api->skipped_between(m_context,from,to); }
  bool OpenDecoder(const uint8_t* extra,uint32_t size,bool annex)
  {
    return Valid() && m_api->decoder_open && m_api->decoder_feed && m_api->decoder_end &&
           m_api->decoder_peek && m_api->decoder_pop && m_api->decoder_open(m_context,extra,size,annex);
  }
  bool Feed(const uint8_t* data,uint32_t size,int64_t pts) const
  { return m_api->decoder_feed(m_context,data,size,pts); }
  bool End() const { return m_api->decoder_end(m_context); }
  bool Peek(bool reverse,KODI_VP_STEREO_FRAME& frame) const
  { return m_api->decoder_peek(m_context,reverse,&frame); }
  void Pop() const { m_api->decoder_pop(m_context); }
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

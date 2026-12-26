// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "VideoProcessingAPI.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
extern "C"
{
#include <libavutil/hwcontext_drm.h>
}

namespace VideoProcessing
{
inline KODI_VP_FRAME DescribeFrame(CVideoBuffer* buffer,uint64_t serial)
{
  KODI_VP_FRAME result{};
  result.serial=serial;
  result.buffer=buffer;
  result.sync_cpu=[](void* ptr,uint32_t begin)
  {
    auto* b=static_cast<CVideoBuffer*>(ptr);
    if(begin)b->SyncStart();else b->SyncEnd();
  };
  uint8_t* planes[YuvImage::MAX_PLANES]{};
  int strides[YuvImage::MAX_PLANES]{};
  buffer->GetPlanes(planes);
  buffer->GetStrides(strides);
  for(int p=0;p<3;++p)
    result.planes[p]={planes[p],strides[p],-1,0};
  if(const auto* dma=buffer->GetDescriptor();dma && dma->nb_layers==1 &&
     dma->layers[0].nb_planes==3 && dma->layers[0].format==
       (uint32_t('Y') | uint32_t('U')<<8 | uint32_t('1')<<16 | uint32_t('2')<<24))
  {
    for(int p=0;p<3;++p)
    {
      const auto& plane=dma->layers[0].planes[p];
      if(plane.object_index>=0 && plane.object_index<dma->nb_objects && plane.object_index<AV_DRM_MAX_PLANES &&
         dma->objects[plane.object_index].format_modifier==0 && plane.offset>=0 &&
         uint64_t(plane.offset)<=UINT32_MAX && plane.pitch==strides[p])
      {
        result.planes[p].dma_fd=dma->objects[plane.object_index].fd;
        result.planes[p].offset=uint32_t(plane.offset);
      }
    }
  }
  return result;
}
}

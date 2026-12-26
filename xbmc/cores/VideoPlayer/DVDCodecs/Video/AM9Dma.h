// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include <linux/dma-buf.h>
#include <cerrno>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
extern "C"
{
#include <libavutil/hwcontext_drm.h>
}

namespace AM9
{
// The exported fd owns a reference independent of /dev/video10. Keep
// that reference through the final GPU fence even on seek or decoder close.
class DmaBuffer final : public CVideoBuffer
{
  size_t bytes;
  uint8_t* addr;
  int pitch,rows;
  mutable AVDRMFrameDescriptor descriptor{};
public:
  const int fd;
  DmaBuffer(int handle,int stride,int height)
    : CVideoBuffer(0),bytes(size_t(stride)*height*3/2),
      addr(static_cast<uint8_t*>(mmap(nullptr,bytes,PROT_READ,MAP_SHARED,handle,0))),
      pitch(stride),rows(height),fd(handle)
  {
    m_pixFormat=AV_PIX_FMT_YUV420P;
    descriptor.nb_objects=1;
    descriptor.objects[0].fd=fd;
    descriptor.objects[0].size=bytes;
    // DRM_FORMAT_MOD_LINEAR, DRM_FORMAT_YUV420 (YU12).
    descriptor.objects[0].format_modifier=0;
    descriptor.nb_layers=1;
    auto& layer=descriptor.layers[0];
    layer.format=uint32_t('Y') | uint32_t('U')<<8 | uint32_t('1')<<16 | uint32_t('2')<<24;
    layer.nb_planes=3;
    layer.planes[0]={0,0,pitch};
    layer.planes[1]={0,ptrdiff_t(pitch)*rows,pitch/2};
    layer.planes[2]={0,ptrdiff_t(pitch)*rows*5/4,pitch/2};
  }
  ~DmaBuffer() override
  {
    if(addr!=MAP_FAILED)munmap(addr,bytes);
    close(fd);
  }
  AVDRMFrameDescriptor* GetDescriptor() const override { return &descriptor; }
  uint8_t* GetMemPtr() override {return addr==MAP_FAILED?nullptr:addr;}
  void GetPlanes(uint8_t* (&p)[YuvImage::MAX_PLANES]) override
  {
    p[0]=addr;p[1]=addr+pitch*rows;p[2]=p[1]+pitch*rows/4;
  }
  void GetStrides(int (&s)[YuvImage::MAX_PLANES]) override
  {
    s[0]=pitch;s[1]=s[2]=pitch/2;
  }
  void Sync(uint64_t flags)
  {
    dma_buf_sync sync{flags|DMA_BUF_SYNC_READ};
    while(ioctl(fd,DMA_BUF_IOCTL_SYNC,&sync)<0 && errno==EINTR){}
  }
  void SyncStart() override {Sync(DMA_BUF_SYNC_START);}
  void SyncEnd() override {Sync(DMA_BUF_SYNC_END);}
};

// CVideoBuffer::Release holds the pool alive through Return(). Storage
// recycling belongs to the kernel, not to Kodi's system-memory pool.
struct DmaLease final : IVideoBufferPool
{
  DmaBuffer buffer;
  DmaLease(int fd,int pitch,int rows):buffer(fd,pitch,rows){}
  CVideoBuffer* Get() override
  {
    if(!buffer.GetMemPtr())return nullptr;
    buffer.Acquire(GetPtr());
    return &buffer;
  }
  void Return(int) override {}
};
}

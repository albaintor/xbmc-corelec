// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace AM9
{
// Keep references, never copy pixels or wait for the NPU on the render thread.
template<class Picture>
class StereoLead
{
  std::array<Picture,6> slots{};
  unsigned head{}, count{};
  bool primed{};
public:
  void Clear()
  {
    for(auto& slot:slots) slot.Reset();
    head=count=0;
    primed=false;
  }
  bool Started() const { return primed; }
  unsigned Size() const { return count; }
  bool Pop(Picture& out)
  {
    if(!count) return false;
    out.CopyRef(slots[head]);
    slots[head].Reset();
    head=(head+1)%slots.size();
    --count;
    return true;
  }
  // Prime once before Kodi starts the media clock. After the initial
  // burst, publish each pair immediately, even while ADLA is working.
  bool Prime(const Picture& in,Picture& out)
  {
    slots[(head+count)%slots.size()].CopyRef(in);
    ++count;
    primed=count==slots.size();
    return primed && Pop(out);
  }
};

// Allow millisecond timecode rounding in Matroska without accumulating drift.
inline bool Due(double next,double end) { return next<end-1000.0; }

struct Image
{
  uint8_t* plane[3]{};
  int stride[3]{};
};

inline bool PackTAB(const Image& src,const Image& dst,int w,int h,bool bottomFirst)
{
  if (w<32 || w>1920 || w%2 || h<64 || h>2160 || h%4) return false;
  for (int k=0;k<3;++k)
  {
    const int width=w>>(k!=0);
    if (!src.plane[k] || !dst.plane[k] || src.stride[k]<width || dst.stride[k]<2*width)
      return false;
  }
  for (int k=0;k<3;++k)
  {
    const int width=w>>(k!=0), rows=(h/2)>>(k!=0);
    for (int y=0;y<rows;++y)
    {
      auto* out=dst.plane[k]+size_t(y)*dst.stride[k];
      const auto* top=src.plane[k]+size_t(y)*src.stride[k];
      std::memcpy(out+bottomFirst*width,top,width);
      std::memcpy(out+(!bottomFirst)*width,top+size_t(rows)*src.stride[k],width);
    }
  }
  return true;
}
}

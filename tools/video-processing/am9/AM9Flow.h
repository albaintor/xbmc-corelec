// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "AM9Motion.h"

namespace AM9
{
inline int AdlaMode(int eyes,double fps,bool ultimate,bool hd)
{
  // At film rates one 256-wide inference or two 192-wide inferences fit.
  if (eyes==1 && ultimate) return 4;
  if (hd && (eyes==1 || fps<=25.1)) return 3;
  return 0;
}

inline float AdlaAspect(int width,int height,int eyes)
{
  // Half TAB stores a 16:9 view in 1920x540. Restore its aspect before fitting.
  const float ratio=float(width)/(2.f*eyes*height);
  return eyes==2 && ratio>=1.6f ? ratio*0.5f : ratio;
}

// Upload a single RGBA16F texel per motion sample. Both anchored
// trajectories only need B-A and the previous-frame visibility.
#if defined(__aarch64__)
using FlowHalf = __fp16;
#else
using FlowHalf = _Float16;
#endif
static_assert(sizeof(FlowHalf)==2);
inline void PackFlow(const float* raw,FlowHalf* out,int w)
{
  for(int y=0;y<w/2;y++,raw+=w*8)
    for(int x=0;x<w;x++,out+=4)
    {
      const auto* p=raw+4*x;
      out[0]=FlowHalf(p[2]-p[0]);
      out[1]=FlowHalf(p[3]-p[1]);
      out[2]=FlowHalf(p[4*w]);
      out[3]=FlowHalf(1.f);
    }
}

// Estimate translation in network pixels from one eye only. A dominant
// RIFE vector is a starting point, not proof of a camera pan. Check it
// against the already prepared green planes without reading decoder DMA.
inline std::array<float,3> Pan192(const float* raw,const float* rgb)
{
  constexpr int w=192,h=96,n=20*10;
  std::array<float,n> xs,ys;
  int k=0;
  for(int y=12;y<92;y+=8)for(int x=18;x<178;x+=8)
  {
    const auto* v=raw+4*(2*w*y+x);
    xs[k]=v[2]-v[0];
    ys[k]=v[3]-v[1];
    if(!std::isfinite(xs[k]) || !std::isfinite(ys[k]))return {};
    ++k;
  }
  auto median=[](auto a){
    auto mid=a.begin()+n/2;
    std::nth_element(a.begin(),mid,a.end());
    return *mid;
  };
  const float mx=median(xs),my=median(ys);
  if(mx*mx+my*my<.36f || std::abs(mx)>16.f || std::abs(my)>12.f)return {};
  int support=0;
  for(int i=0;i<n;++i)
  {
    const float dx=xs[i]-mx,dy=ys[i]-my;
    support+=dx*dx+dy*dy<.16f;
  }
  if(support<130)return {};
  float vx=mx,vy=my;
  // Symmetric subpixel alignment. Reject blank borders, occlusions,
  // flat scenes and fits which would require a large correction.
  for(int pass=0;pass<3;++pass)
  {
    float xx=.001f,xy=0,yy=.001f,rx=0,ry=0,error=0,energy=0;
    for(int y=12;y<88;y+=4)for(int x=20;x<172;x+=4)
    {
      auto sample=[&](int side,float& gx,float& gy){
        const float u=x+side*vx*.5f,v=y+side*vy*.5f;
        const int i=int(u),j=int(v);
        const float a=u-i,b=v-j;
        const auto* p=rgb+3*((side>0?w*h:0)+j*w+i)+1;
        const float l=p[0],r=p[3],s=p[3*w],t=p[3*w+3];
        gx+=.5f*((r-l)*(1-b)+(t-s)*b);
        gy+=.5f*((s-l)*(1-a)+(t-r)*a);
        return (l+(r-l)*a)*(1-b)+(s+(t-s)*a)*b;
      };
      float gx=0,gy=0;
      const float first=sample(-1,gx,gy);
      const float d=first-sample(1,gx,gy);
      const float weight=1.f/(1.f+400.f*d*d);
      xx+=weight*gx*gx;xy+=weight*gx*gy;yy+=weight*gy*gy;
      rx+=weight*d*gx;ry+=weight*d*gy;
      energy+=gx*gx+gy*gy;
      error+=std::min(d*d,.04f);
    }
    if(energy<.25f || !std::isfinite(error+energy))return {};
    if(pass==2)
    {
      if(error>energy*.35f || error>2.f)return {};
      break;
    }
    const float det=xx*yy-xy*xy;
    if(det<1.e-6f)return {};
    vx+=(yy*rx-xy*ry)/det;
    vy+=(xx*ry-xy*rx)/det;
    if(!std::isfinite(vx+vy) || std::abs(vx-mx)>.45f || std::abs(vy-my)>.45f)return {};
  }
  return {vx,vy,std::min(1.f,(support-120)*.025f)};
}

struct AdlaFlow
{
  int width{128};
  float phase{.5f};
  bool exact{};
  std::atomic<bool> ready{false};
  std::array<std::array<float,3>,2> pan{};
  std::vector<FlowHalf> data;
  // Source pixel vectors for each eye on their own grid. Published after
  // data, which stays valid: a pair due earlier keeps the network vectors.
  std::atomic<bool> aligned{false};
  int gridW{},gridH{};
  std::vector<FlowHalf> vectors;
};

}

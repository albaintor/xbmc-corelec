// SPDX-License-Identifier: GPL-2.0-or-later
#include "VideoProcessingModule.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>
#include <vector>

#define CHECK(condition) do { if(!(condition)) { \
  std::cerr << "Failed: " << #condition << " at " << __LINE__ << '\n'; return 1; } } while(false)

namespace
{
std::atomic<bool> inferred{false}, consumed{false};
void Log(uint32_t,const char* message)
{
  std::cout << message << '\n';
  if(std::strstr(message,"ADLA completed="))inferred=true;
  if(std::strstr(message,"ADLA first field rendered"))consumed=true;
}

struct Frame
{
  std::vector<uint8_t> planes[3];
  unsigned begin{},end{};
  KODI_VP_FRAME data{};
  Frame(uint64_t serial,unsigned width,unsigned height,unsigned left,unsigned right,unsigned views)
  {
    data.serial=serial;
    data.buffer=this;
    data.sync_cpu=[](void* context,uint32_t start) {
      auto* frame=static_cast<Frame*>(context);
      if(start)++frame->begin;else ++frame->end;
    };
    for(unsigned p=0;p<3;++p)
    {
      const auto w=width>>(p!=0),h=height>>(p!=0);
      planes[p].resize(w*h,128);
      if(!p)for(unsigned j=0;j<h;++j)
      {
        std::fill_n(planes[p].data()+j*w,views==2?w/2:w,left);
        if(views==2)std::fill_n(planes[p].data()+j*w+w/2,w/2,right);
      }
      data.planes[p]={planes[p].data(),int32_t(w),-1,0};
    }
  }
};
bool ReadEyes(GLuint texture,unsigned width,unsigned height,unsigned& left,unsigned& right)
{
  GLuint fbo;
  glGenFramebuffers(1,&fbo);
  glBindFramebuffer(GL_FRAMEBUFFER,fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,texture,0);
  bool ok=glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE;
  std::array<uint8_t,4> sample{};
  glReadPixels(width/4,height/2,1,1,GL_RGBA,GL_UNSIGNED_BYTE,sample.data());
  left=sample[0];
  glReadPixels(width*3/4,height/2,1,1,GL_RGBA,GL_UNSIGNED_BYTE,sample.data());
  right=sample[0];
  ok=ok && glGetError()==GL_NO_ERROR;
  glBindFramebuffer(GL_FRAMEBUFFER,0);
  glDeleteFramebuffers(1,&fbo);
  return ok;
}
}

int main(int argc,char** argv)
{
  CHECK(argc==2 || argc==3);
  const KODI_VP_HOST host{KODI_VP_ABI_VERSION,sizeof(KODI_VP_HOST),Log};
  VideoProcessing::Module missing;
  CHECK(!missing.Open("/nonexistent/video-processing.so",host));
  auto wrong=host; ++wrong.version;
  CHECK(!missing.Open(argv[1],wrong));
  wrong=host; wrong.size=4;
  CHECK(!missing.Open(argv[1],wrong));
  VideoProcessing::Module module;
  CHECK(module.Open(argv[1],host));
  CHECK(!module.Open(argv[1],host));
  const auto* api=module.Api();
  CHECK(api && api->version==1);
  void* renderer=api->render_create();
  CHECK(renderer!=nullptr);

  EGLDisplay display=eglGetDisplay(EGL_DEFAULT_DISPLAY);
  CHECK(display!=EGL_NO_DISPLAY && eglInitialize(display,nullptr,nullptr));
  CHECK(eglBindAPI(EGL_OPENGL_ES_API));
  const EGLint attr[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,
                       EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_NONE};
  EGLConfig config{};
  EGLint num{};
  CHECK(eglChooseConfig(display,attr,&config,1,&num) && num);
  const EGLint pbuffer[]={EGL_WIDTH,128,EGL_HEIGHT,64,EGL_NONE};
  const EGLint contextAttr[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
  const auto surface=eglCreatePbufferSurface(display,config,pbuffer);
  const auto context=eglCreateContext(display,config,EGL_NO_CONTEXT,contextAttr);
  CHECK(surface!=EGL_NO_SURFACE && context!=EGL_NO_CONTEXT);
  CHECK(eglMakeCurrent(display,surface,surface,context));

  Frame a(1,128,64,32,220,2),b(2,128,64,48,204,2);
  KODI_VP_RENDER_REQUEST request{};
  request.pair.current=a.data;
  request.pair.future=b.data;
  request.pair.format=KODI_VP_I420;
  request.pair.width=128;request.pair.height=64;request.pair.views=2;
  request.pair.layout=KODI_VP_LAYOUT_SBS;
  request.pair.presentation_layout=KODI_VP_LAYOUT_TB;
  request.pair.quality=1;
  request.stream_id=1;request.output_id=1;request.presentation_id=1;
  request.target_fps=60000./1001;
  request.display_fps=[](){return 60000./1001;};
  request.phase=0.5f;
  request.eye=KODI_VP_LEFT;
  KODI_VP_TEXTURES result{};
  CHECK(api->render(renderer,&request,&result));
  CHECK(result.ids[0] && result.ids[1] && result.ids[2] && result.layout==KODI_VP_LAYOUT_SBS);
  unsigned left{},right{};
  CHECK(ReadEyes(result.ids[0],128,64,left,right));
  CHECK(left<100 && right>150);
  CHECK(a.begin==a.end && b.begin==b.end && a.begin>0 && b.begin>0);
  auto first=result;
  auto reads=a.begin+b.begin;
  request.eye=KODI_VP_RIGHT;
  CHECK(api->render(renderer,&request,&result));
  CHECK(!std::memcmp(result.ids,first.ids,sizeof(first.ids)));
  CHECK(a.begin+b.begin==reads);

  // Reopening, no stereo path, then a different stream.
  api->render_clear(renderer);
  Frame monoA(3,64,64,100,100,1),monoB(4,64,64,140,140,1);
  request.pair.current=monoA.data; request.pair.future=monoB.data;
  request.pair.width=64;request.pair.views=1;request.pair.layout=KODI_VP_LAYOUT_MONO;
  request.pair.presentation_layout=KODI_VP_LAYOUT_MONO;
  request.stream_id=2;request.output_id=2;request.presentation_id=2;request.eye=KODI_VP_MONO;
  CHECK(api->render(renderer,&request,&result));
  CHECK(result.layout==KODI_VP_LAYOUT_MONO && ReadEyes(result.ids[0],64,64,left,right));
  CHECK(std::abs(int(left)-int(right))<4);
  request.pair.format=99;
  CHECK(!api->render(renderer,&request,&result));
  request.pair.format=KODI_VP_I420;
  const KODI_VP_STREAM_INFO fast{1,1,23.976};
  CHECK(!api->prepare_create(&fast));

  if(argc==3)
  {
    // The test module wraps only device/runtime discovery. All input processing,
    // queueing, field ownership, alignment, and GPU sampling are production code.
    const KODI_VP_STREAM_INFO stream{4,2,23.976};
    void* prepare=api->prepare_create(&stream);
    CHECK(prepare);
    KODI_VP_PREPARE_REQUEST prep{};
    prep.pair.current=a.data; prep.pair.future=b.data;
    prep.pair.width=128;prep.pair.height=64;prep.pair.views=2;prep.pair.format=KODI_VP_I420;
    prep.pair.layout=KODI_VP_LAYOUT_SBS;prep.pair.presentation_layout=KODI_VP_LAYOUT_TB;
    prep.pair.quality=4;prep.pair.flags=KODI_VP_DISPLAY_CLOCKED;
    prep.start_pts_us=0;prep.end_pts_us=41708;prep.next_pts_us=16683;prep.interval_us=16683;
    KODI_VP_FIELD fields[KODI_VP_MAX_FIELDS]{};
    CHECK(api->prepare_submit(prepare,&prep,fields)==1 && fields[0].handle && !fields[0].exact);
    CHECK(api->prepare_reuses(prepare,b.data.serial,2));
    for(unsigned i=0;i<200 && !inferred;++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(inferred.load());
    api->prepare_destroy(prepare); // queued fields remain valid independently
    request.pair=prep.pair;
    request.pair.flags|=KODI_VP_PREPARED;
    request.stream_id=3;request.output_id=3;request.presentation_id=3;
    request.eye=KODI_VP_LEFT;request.prepared_field=fields[0].handle;
    CHECK(api->render(renderer,&request,&result));
    CHECK(consumed.load());
    CHECK(ReadEyes(result.ids[0],128,64,left,right) && left<100 && right>150);
    api->field_release(fields[0].handle);
  }
  api->render_destroy(renderer);
  CHECK(glGetError()==GL_NO_ERROR);
  eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
  eglDestroyContext(display,context);
  eglDestroySurface(display,surface);
  eglTerminate(display);
  std::cout << "ABI, fallback, 2D/stereo rendering, eye reuse and buffer lifetime checks passed\n";
}

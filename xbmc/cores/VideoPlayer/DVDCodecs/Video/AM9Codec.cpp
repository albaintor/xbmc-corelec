// SPDX-License-Identifier: GPL-2.0-or-later
#include "AM9Codec.h"
#include "../../VideoProcessing/DisplayCadence.h"
#include "../../VideoProcessing/PresentationClock.h"
#include "AM9Motion.h"
#include "../../VideoProcessing/VideoProcessingPrepare.h"
#include "AM9Dma.h"
#include "DVDVideoCodecFFmpeg.h"
#include "DVDVideoCodecAmlogic.h"
#include "AMLCodec.h"
#include "ServiceBroker.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "platform/linux/SysfsPath.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
extern "C"
{
#include <libavcodec/packet.h>
}
#include <chrono>
#include <cerrno>
#include "utils/log.h"
#include <limits>
#include <atomic>
#include <unistd.h>

namespace AM9
{
KODI_VP_STREAM_INFO ProcessorStream(const CDVDStreamInfo& hints,int quality,double target)
{
  const bool mvc=IsMVC(hints),tab=IsTAB(hints);
  const bool stereo=StereoSource(hints);
  const auto fps=double(hints.fpsrate)/hints.fpsscale;
  return {static_cast<uint32_t>(quality),stereo?2u:1u,fps,KODI_VP_I420,
          uint32_t(hints.width*(mvc || tab?2:1)),uint32_t(tab?hints.height/2:hints.height),
          stereo?KODI_VP_LAYOUT_SBS:KODI_VP_LAYOUT_MONO,target};
}

std::shared_ptr<VideoProcessing::Module> Configure(const CDVDStreamInfo& hints, KODI_VP_CONFIGURATION& configuration)
{
  if(!SupportsCapture(hints))return {};
  auto stream=ProcessorStream(hints,0,0);
  return VideoProcessing::Select(stream,configuration);
}

class Codec final : public CDVDVideoCodec
{
  std::unique_ptr<CDVDVideoCodecFFmpeg> software;
  std::unique_ptr<CDVDVideoCodecAmlogic> vpu;
  CDVDStreamInfo original;
  CDVDCodecOptions originalOptions;
  bool tab{}, bottomFirst{}, topBottom{}, swapEyes{}, hdmi3D{};
  bool mvc{}, doubleRate{}, repeatFilm{}, retrySoftware{}, softwareFailed{}, submitted{};
  int inputWidth{}, inputHeight{}, frames{}, measured{}, control{}, speed{1000};
  int64_t captureUs{}, prepUs{}, syncUs{};
  unsigned prepCount{}, captureMisses{}, captureStarved{};
  unsigned disposable{}, skipped{};
  int nalLength{};
  double unitPts{DVD_NOPTS_VALUE}, unitDts{DVD_NOPTS_VALUE};
  double firstPts{DVD_NOPTS_VALUE}, fedPts{DVD_NOPTS_VALUE};
  bool unitFree{}, awaited{}, wasAwaited{};
  std::chrono::steady_clock::time_point lastReady{};
  std::chrono::steady_clock::time_point captureWindow{};
  bool dmaEnabled{};
  unsigned dmaCount{}, mvcPackets{};
  std::chrono::steady_clock::time_point mvcStart{};
  bool mvcTimeout{};
  unsigned baseOnly{}, stereoPairs{};
  double nextMVC{DVD_NOPTS_VALUE};
  VideoProcessingFrameInfo pair;
  std::shared_ptr<VideoProcessing::Module> processor;
  std::unique_ptr<VideoProcessing::Prepare> prepare;
  std::vector<std::shared_ptr<VideoProcessing::PreparedField>> fields;
  inline static std::atomic<uint64_t> serial{1};
  inline static std::atomic<int> cadenceProblem{};
  uint64_t currentId{}, streamId{serial.fetch_add(1)}, outputId{};
  bool cut{};
  VideoPicture a{}, b{};
  StereoLead<VideoPicture> lead;
  double next{}, interval{}, source{};
  KODI_VP_CONFIGURATION configuration{};
  int level{}, eyes{1};
  bool reverse{}, drain{}, ended{}, pending{};
  static constexpr int64_t NO_TIME=std::numeric_limits<int64_t>::min();

  bool Allocate(VideoPicture& p)
  {
    const int w=p.iWidth,h=p.iHeight;
    int stride[YuvImage::MAX_PLANES]={w,w/2,w/2};
    int offsets[YuvImage::MAX_PLANES]={0,w*h,w*h+w*h/4};
    auto* buf=m_processInfo.GetVideoBufferManager().Get(AV_PIX_FMT_YUV420P,w*h*3/2,nullptr);
    if (!buf) return false;
    buf->SetDimensions(w,h,stride,offsets);
    p.videoBuffer=buf;
    return true;
  }

  static bool Map(VideoPicture& p, Image& image)
  {
    uint8_t* planes[YuvImage::MAX_PLANES]{};
    int strides[YuvImage::MAX_PLANES]{};
    p.videoBuffer->GetPlanes(planes);
    p.videoBuffer->GetStrides(strides);
    for (int k=0;k<3;++k)
    {
      if (!planes[k] || strides[k]<int(p.iWidth)/(k?2:1)) return false;
      image.plane[k]=planes[k];
      image.stride[k]=strides[k];
    }
    return true;
  }

  VCReturn Pair(VideoPicture& p,const KODI_VP_STEREO_FRAME& frame)
  {
    const int w=frame.width,h=frame.height;
    p.Reset();
    p.iWidth=2*w;
    p.iDisplayWidth=w;
    p.iHeight=p.iDisplayHeight=h;
    p.pixelFormat=AV_PIX_FMT_YUV420P;
    p.color_space=AVCOL_SPC_BT709;
    p.color_primaries=p.m_originalColorPrimaries=AVCOL_PRI_BT709;
    p.color_transfer=AVCOL_TRC_BT709;
    p.hdrTypeAlt=StreamHdrType::HDR_TYPE_NONE;
    p.pts=frame.pts_us==NO_TIME ? double(DVD_NOPTS_VALUE) : double(frame.pts_us);
    if (nextMVC!=DVD_NOPTS_VALUE && (p.pts==DVD_NOPTS_VALUE || p.pts<=nextMVC-source*0.75))
      p.pts=nextMVC;
    if (p.pts!=DVD_NOPTS_VALUE) nextMVC=p.pts+source;
    Image dst;
    if (!Allocate(p) || !Map(p,dst)) return VC_ERROR;
    p.videoBuffer->SyncStart();
    for (int c=0;c<3;++c)
    {
      const int len=c?w/2:w;
      for (int y=0;y<(c?h/2:h);++y)
        for (int e=0;e<2;++e)
          std::memcpy(dst.plane[c]+y*dst.stride[c]+e*len,
                      frame.planes[e][c]+y*frame.strides[c],len);
    }
    p.videoBuffer->SyncEnd();
    p.processing.duplicateView=frame.duplicate;
    if (frame.duplicate) ++baseOnly;
    else ++stereoPairs;
    if (baseOnly+stereoPairs==1 || (stereoPairs==1 && !frame.duplicate) ||
        (baseOnly+stereoPairs)%120==0)
      CLog::Log(LOGINFO,"AM9 MEMC MVC packed {}x{} stereo={} baseOnly={} pts={:.0f}",
                2*w,h,stereoPairs,baseOnly,p.pts);
    return VC_PICTURE;
  }

  VCReturn Fallback(int reason)
  {
    CLog::Log(LOGWARNING,"AM9 VPU capture failed ({}) after {} pictures, reopening in software",reason,frames);
    retrySoftware=true;
    return VC_REOPEN;
  }

  VCReturn Capture()
  {
    if (vpu->AM9OpenFailed()) return Fallback(-ENODEV);
    if (mvcTimeout) return Fallback(-ETIMEDOUT);
    if (!submitted || !vpu->AM9Started()) return drain ? VC_EOF : VC_BUFFER;
    VideoPicture raw;
    const auto start=std::chrono::steady_clock::now();
    const auto ret=vpu->GetPicture(&raw);
    if (mvc && !frames && ret!=VC_PICTURE && mvcPackets)
    {
      const auto elapsed=std::chrono::steady_clock::now()-mvcStart;
      if (elapsed>=std::chrono::seconds(3) || ret==VC_EOF)
      {
        CLog::Log(LOGWARNING,"AM9 VPU MVC no first picture packets={} state={}",mvcPackets,int(ret));
        for (const char* path : {"/sys/class/vfm/map","/sys/class/vdec/vdec_status"})
        {
          auto value=CSysfsPath(path).Get<std::string>().value_or("unavailable");
          for (auto& ch:value) if (ch=='\n') ch=' ';
          CLog::Log(LOGWARNING,"AM9 VPU MVC {} {}",path,value.substr(0,600));
        }
        return Fallback(-ETIMEDOUT);
      }
      // Preserve the keyframe in VideoPlayer's 90-packet replay queue.
      if (ret==VC_BUFFER && mvcPackets>=72) return VC_NONE;
    }
    if (ret==VC_ERROR || ret==VC_REOPEN || (ret==VC_FLUSHED && !frames))
      return Fallback(-EIO);
    if (ret!=VC_PICTURE)
    {
      // VC_BUFFER asks for more data. Any other miss waits for the decoder
      // while its compressed buffer is full.
      ++captureMisses;
      awaited=true;
      if (ret!=VC_BUFFER) return ret;
      ++captureStarved;
      return Queued(start) ? VC_NONE : VC_BUFFER;
    }
    if (mvc)
    {
      if (a.videoBuffer)
        prepare->ObserveDecode(std::chrono::duration<double,std::micro>(start-lastReady).count(),
                     awaited && wasAwaited,source);
      lastReady=start;
      wasAwaited=awaited;
      awaited=false;
    }
    if (!raw.videoBuffer) return Fallback(-ENODATA);
    auto* aml=static_cast<CAMLVideoBuffer*>(raw.videoBuffer);
    if (!aml->m_amlCodec) return Fallback(-ENODEV);
    b.SetParams(raw);
    b.processing.quality=level;
    b.iWidth=inputWidth*(mvc ? 2 : 1);
    b.iHeight=inputHeight;
    b.pixelFormat=AV_PIX_FMT_YUV420P;
    b.qp_table=nullptr;
    const int w=b.iWidth, h=b.iHeight;
    int result=0;
    bool direct=false;
    if(dmaEnabled)
    {
      uint32_t pitch=inputWidth,rows=inputHeight;
      int fd=aml->m_amlCodec->ExportAM9Capture(aml->m_bufferIndex,pitch,rows,mvc?2:1);
      if(fd>=0)
      {
        if(pitch==((uint32_t(w)+15u)&~15u) && rows>=uint32_t(h) &&
           rows<=(tab?2160u:1088u) && !(rows&1))
        {
          auto lease=std::make_shared<DmaLease>(fd,pitch,rows);
          if(auto* buf=lease->Get())
          {
            b.videoBuffer=buf;
            direct=true;
            if(++dmaCount==1 || dmaCount%240==0)
              CLog::Log(LOGINFO,"AM9 VPU DMA-BUF active frames={} pitch={} rows={}",dmaCount,pitch,rows);
          }
        }
        else close(fd);
      }
      if(!direct && fd!=-EAGAIN)
      {
        CLog::Log(LOGWARNING,"AM9 VPU DMA-BUF unavailable ({}), reverting to READ",fd<0?fd:-EIO);
        dmaEnabled=false;
      }
    }
    if(!direct)
    {
      if (!Allocate(b)) return Fallback(-ENOMEM);
      Image dst;
      if (!Map(b,dst)) return Fallback(-EINVAL);
      if (dst.stride[0]!=w || dst.stride[1]!=w/2 || dst.stride[2]!=w/2 ||
          dst.plane[1]!=dst.plane[0]+w*h || dst.plane[2]!=dst.plane[1]+w*h/4)
        return Fallback(-EINVAL);
      b.videoBuffer->SyncStart();
      result=aml->m_amlCodec->ReadAM9Capture(aml->m_bufferIndex,inputWidth,inputHeight,
                                                      mvc ? 2 : 1,dst.plane[0]);
      b.videoBuffer->SyncEnd();
    }
    // Returning CAMLVideoBuffer queues DONE, so amvideo never presents the
    // original in parallel with the GLES renderer.
    raw.Reset();
    if (result) return Fallback(result);
    captureUs+=std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now()-start).count();
    ++frames;
    ++measured;
    if (captureWindow==std::chrono::steady_clock::time_point{} || measured>=240)
    {
      CLog::Log(LOGINFO,"AM9 VPU GE2D active {}x{} views={} frames={} capture avg {:.2f} ms",
                w,h,mvc ? 2 : 1,frames,double(captureUs)/1000.0/measured);
      const auto now=std::chrono::steady_clock::now();
      if(captureWindow!=std::chrono::steady_clock::time_point{} && measured>0)
      {
        const double seconds=std::chrono::duration<double>(now-captureWindow).count();
        CLog::Log(LOGINFO,"AM9 VPU cadence source/s={:.2f} requested={:.3f} emptyPolls={} prepMs={:.2f} syncMs={:.2f}",
                  measured/std::max(seconds,.001),DVD_TIME_BASE/source,captureMisses,
                  prepCount?double(prepUs)/1000.0/prepCount:0.,
                  prepCount?double(syncUs)/1000.0/prepCount:0.);
        if(mvc)
        {
          const auto line=[](const char* path){
            auto value=CSysfsPath(path).Get<std::string>().value_or("unavailable");
            return value.substr(0,value.find('\n'));
          };
          CLog::Log(LOGINFO,"AM9 VPU MVC decoder waiting={} starved={} skipped={}/{} media/s={:.2f} decodeMs={:.1f} queuedMs={:.0f} clock={} ddr={}",
                    captureMisses-captureStarved,captureStarved,skipped,disposable,
                    (measured+skipped)/std::max(seconds,.001),
                    prepare->Pace()/1000.0,(fedPts-b.pts)/1000.0,
                    line("/sys/class/vdec/clock_level"),line("/sys/class/aml_ddr/bandwidth"));
        }
      }
      captureWindow=now;
      measured=0;
      captureUs=prepUs=syncUs=0;
      prepCount=captureMisses=captureStarved=0;
      skipped=disposable=0;
    }
    return VC_PICTURE;
  }

  VCReturn Read()
  {
    if (softwareFailed) return VC_ERROR;
    if (vpu) return Capture();
    if (software) return software->GetPicture(&b);
    if (drain && !ended)
    {
      if (!prepare->End()) return VC_ERROR;
      ended=true;
    }
    KODI_VP_STEREO_FRAME frame{};
    if (!prepare->Peek(reverse,frame)) return ended ? VC_EOF : VC_BUFFER;

    const auto ret=Pair(b,frame);
    prepare->Pop();
    return ret;
  }

public:
  Codec(CProcessInfo& info,std::shared_ptr<VideoProcessing::Module> module,KODI_VP_CONFIGURATION config)
    : CDVDVideoCodec(info),processor(std::move(module)),configuration(config),level(config.quality) {}
  const char* GetName() override
  {
    if (vpu) return mvc ? "am9-vpu-mvc" : "am9-vpu";
    return software ? "am9-memc" : "am9-memc-mvc";
  }
  int GetDataLevel() const override { return vpu ? vpu->GetDataLevel() : 0; }
  unsigned GetConvergeCount() override { return vpu ? 90 : 0; }
  void SetSpeed(int value) override
  {
    speed=value;
    if (vpu) vpu->SetSpeed(value);
    if (software) software->SetSpeed(value);
  }
  bool IsVideoProcessing() const override { return true; }
  double GetProcessingTargetFps() const override { return double(DVD_TIME_BASE)/interval; }
  // Six source pairs provide ~250 ms at film rates. With the pair waiting for
  // a renderer slot and the resident GLES textures they pin nine of the
  // driver's twelve DMA destinations at the moment of the next capture.
  unsigned GetAllowedReferences() override {return 6;}
  bool ClockedMVC() const {return vpu && mvc;}
  // A skip only helps behind the packets already in the compressed buffer.
  // Keep 1.25 s of film there instead of three or four, unless the decoder
  // stays silent: it may need more data, or the timestamps may have jumped.
  bool Queued(std::chrono::steady_clock::time_point now) const
  {
    if (!mvc || drain || speed!=DVD_PLAYSPEED_NORMAL || fedPts==DVD_NOPTS_VALUE ||
        now-lastReady>std::chrono::milliseconds(250))
      return false;
    const double newest=a.videoBuffer ? a.pts : firstPts;
    return fedPts>newest+source*30.0;
  }
  // Decide before the firmware spends time on the picture. Until its stream
  // is on screen, the lead will be the reservoir that is being filled.
  bool Skip(const DemuxPacket& packet)
  {
    if (!mvc) return false;
    // A full decoder refuses the packet, which comes back unchanged.
    if (packet.pts==DVD_NOPTS_VALUE || packet.pts!=unitPts || packet.dts!=unitDts)
    {
      unitFree=prepare && prepare->Disposable(packet.pData,packet.iSize,nalLength);
      unitPts=packet.pts;
      unitDts=packet.dts;
      disposable+=unitFree;
    }
    if (packet.pts==DVD_NOPTS_VALUE) return false;
    if (firstPts==DVD_NOPTS_VALUE) firstPts=packet.pts;
    double shown=0.0;
    const bool visible=lead.Started() && a.videoBuffer && VideoProcessing::presentedTime.Read(streamId,shown);
    if (!unitFree || drain || speed!=DVD_PLAYSPEED_NORMAL ||
        !prepare->Skip(packet.pts,a.videoBuffer ? a.pts : firstPts,
                   visible ? a.pts-shown : source*5.0,source))
      return false;
    ++skipped;
    return true;
  }
  void MarkClocked(VideoPicture& p)
  {
    if(!ClockedMVC())return;
    p.processing.displayClocked=true;
    p.processing.doubleRate=doubleRate || repeatFilm;
    p.processing.targetFps=double(DVD_TIME_BASE)/interval;
    p.processing.streamId=streamId;
    p.processing.outputId=++outputId;
    p.processing.pairDuration=source;
    p.iDuration=source;
    p.iRepeatPicture=0;
  }
  bool Open(CDVDStreamInfo& h,CDVDCodecOptions& options) override
  {
    const double fps=double(h.fpsrate)/h.fpsscale;
    const auto cadence=VideoProcessing::PlaybackCadence(configuration);
    repeatFilm=cadence.repeatFilm;
    doubleRate=cadence.doubled;
    interval=DVD_TIME_BASE/cadence.fps;
    source=DVD_TIME_BASE/fps;
    mvc=IsMVC(h);
    nalLength=mvc && !AnnexMVC(h)?(h.extradata.GetData()[4]&3)+1:0;
    tab=IsTAB(h);
    bottomFirst=h.stereo_mode=="bottom_top";
    swapEyes=h.stereo_mode=="right_left" && !mvc;
    inputWidth=h.width;
    inputHeight=h.height;
    eyes=mvc || tab || h.stereo_mode=="left_right" || h.stereo_mode=="right_left" ? 2 : 1;
    const bool forced=(h.codecOptions & CODEC_FORCE_SOFTWARE)!=0;
    const bool even=h.width%2==0 && h.height%2==0;
    const auto settings=CServiceBroker::GetSettingsComponent()->GetSettings();
    hdmi3D=eyes==2;
    topBottom=tab;
    if (eyes==2)
      CLog::Log(LOGINFO,"AM9 MEMC 3D source={} packing={} output={}",h.stereo_mode,
                mvc?(AnnexMVC(h)?"AnnexB":"avcC"):(tab?"TAB":"SBS"),topBottom?"TAB":"SBS");
    prepare.reset();
    dmaEnabled=access("/storage/.config/am9-disable-dmabuf",F_OK)!=0;
    dmaCount=0;
    prepare=std::make_unique<VideoProcessing::Prepare>(processor,ProcessorStream(h,level,cadence.fps));
    if(!prepare->Valid())return false;
    CLog::Log(LOGINFO,"AM9 VPU selection {}x{} codec={} profile={} mvc={} amcodec={} forcedSW={} retry={} even={}",
              h.width,h.height,int(h.codec),int(h.profile),mvc,
              settings->GetBool(CSettings::SETTING_VIDEOPLAYER_USEAMCODEC),forced,retrySoftware,even);
    if (!retrySoftware && !forced && even)
    {
      auto hints=h;
      if (tab) hints.stereo_mode.clear();
      if (mvc) hints.codec_tag=AnnexMVC(h)?MKTAG('A','M','V','C'):MKTAG('M','V','C','1');
      auto hw=std::make_unique<CDVDVideoCodecAmlogic>(m_processInfo);
      auto opts=options;
      if (hw->Open(hints,opts))
      {
        original=h;
        originalOptions=options;
        hw->RequestAM9Capture();
        vpu=std::move(hw);
        CLog::Log(LOGINFO,"AM9 VPU selected {}, waiting for first frame",vpu->GetName());
      }
      else
        CLog::Log(LOGWARNING,"AM9 VPU Amlogic refused stream, H264 threshold={} MPEG2 threshold={}",
                  settings->GetInt(CSettings::SETTING_VIDEOPLAYER_USEAMCODECH264),
                  settings->GetInt(CSettings::SETTING_VIDEOPLAYER_USEAMCODECMPEG2));
    }
    if (!vpu && mvc)
    {
      if (h.codec!=AV_CODEC_ID_H264 ||
          !prepare->OpenDecoder(h.extradata.GetData(),h.extradata.GetSize(),AnnexMVC(h))) return false;
      reverse=h.stereo_mode=="block_rl";
      eyes=2;
    }
    else if (!vpu)
    {
      auto hints=h;
      hints.codecOptions|=CODEC_FORCE_SOFTWARE;
      software=std::make_unique<CDVDVideoCodecFFmpeg>(m_processInfo);
      if (!software->Open(hints,options)) return false;
      if (h.stereo_mode=="left_right" || h.stereo_mode=="right_left") eyes=2;
    }
    m_processInfo.SetVideoDecoderName(GetName(),vpu!=nullptr);
    m_processInfo.SetVideoDimensions((mvc || tab)?2*h.width:h.width,tab?h.height/2:h.height);
    m_processInfo.SetVideoInterlaced(false);
    CLog::Log(LOGINFO,"AM9 MEMC cadence requested={:.3f} selected={} source={:.3f} target={:.3f}",
              configuration.preferred_fps,doubleRate?"2x":repeatFilm?"2x-repeat":"60",fps,cadence.fps);
    if(const int problem=repeatFilm?0:VideoProcessing::CadenceProblem(configuration.preferred_fps,configuration.notify_fallback))
    {
      const auto& strings=CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
      const auto text=StringUtils::Format(strings.Get(problem),configuration.preferred_fps);
      CLog::Log(LOGWARNING,"AM9 MEMC cadence 2x unavailable: {}",text);
      if(cadenceProblem.exchange(problem)!=problem)
        CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning,strings.Get(39866),text,8000,false);
    }
    else cadenceProblem=0;
    CLog::Log(LOGINFO,"AM9 MEMC GLES {} level {} source {:.3f} output {:.3f}",GetName(),level,fps,cadence.fps);
    return true;
  }
  void Reset() override
  {
    lead.Clear();
    if(ClockedMVC()){streamId=serial.fetch_add(1);outputId=0;}
    captureWindow={};
    measured=0;
    captureUs=prepUs=syncUs=0;
    prepCount=captureMisses=captureStarved=0;
    skipped=disposable=0;
    if(prepare)prepare->Reset();
    unitPts=unitDts=firstPts=fedPts=DVD_NOPTS_VALUE;
    lastReady={};
    awaited=wasAwaited=false;
    a.Reset();
    b.Reset();
    pair={};
    fields.clear();
    drain=ended=pending=false;
    submitted=false;
    nextMVC=DVD_NOPTS_VALUE;
    mvcStart={};
    mvcPackets=0;
    mvcTimeout=false;
    if (vpu) vpu->Reset();
    else if (software) software->Reset();
  }
  void Reopen() override
  {
    lead.Clear();
    if (retrySoftware && vpu)
    {
      a.Reset();
      b.Reset();
      pair={};
      fields.clear();
      vpu.reset();
      drain=ended=pending=false;
      softwareFailed=!Open(original,originalOptions);
      mvcPackets=0;
      CLog::Log(softwareFailed?LOGERROR:LOGINFO,"AM9 MEMC software reopen mvc={} success={}",mvc,!softwareFailed);
      if (!softwareFailed)
      {
        SetSpeed(speed);
        SetCodecControl(control);
      }
      return;
    }
    Reset();
    if (software) software->Reopen();
  }
  void SetCodecControl(int flags) override
  {
    drain=(flags&DVD_CODEC_CTRL_DRAIN)!=0;
    control=flags;
    if (vpu) vpu->SetCodecControl(flags);
    if (software) software->SetCodecControl(flags);
  }
  bool AddData(const DemuxPacket& packet) override
  {
    if (softwareFailed) return true;
    if (vpu)
    {
      if (Skip(packet)) return true;
      const bool accepted=vpu->AddData(packet);
      if (mvc && accepted && packet.pts!=DVD_NOPTS_VALUE)
      {
        if (fedPts==DVD_NOPTS_VALUE)
        {
          fedPts=packet.pts;
          lastReady=std::chrono::steady_clock::now();
        }
        fedPts=std::max(fedPts,packet.pts);
      }
      if (vpu->AM9OpenFailed()) return true; // keep the packet for VC_REOPEN
      if (mvc && !frames && vpu->AM9Started())
      {
        const auto now=std::chrono::steady_clock::now();
        if (mvcStart==std::chrono::steady_clock::time_point{}) mvcStart=now;
        if (accepted && (++mvcPackets==1 || mvcPackets==24))
          CLog::Log(LOGINFO,"AM9 VPU MVC packets={} lastBytes={}",mvcPackets,packet.iSize);
        if (!accepted && now-mvcStart>=std::chrono::seconds(3))
        {
          mvcTimeout=true;
          return true; // include the blocked packet in VideoPlayer's replay queue
        }
      }
      submitted|=accepted;
      return accepted;
    }
    if (software) return software->AddData(packet);
    if (ended) Reset();
    if (nextMVC==DVD_NOPTS_VALUE && packet.iSize>0)
      nextMVC=packet.pts!=DVD_NOPTS_VALUE ? packet.pts : packet.dts;
    if (packet.iSize>0 && !prepare->Feed(packet.pData,packet.iSize,
                         packet.pts==DVD_NOPTS_VALUE?NO_TIME:std::llround(packet.pts)))
      CLog::Log(LOGERROR,"AM9 MEMC MVC feed failed size={} pts={:.0f}",packet.iSize,packet.pts);
    return true;
  }

  VCReturn GetPicture(VideoPicture* out) override
  {
    if (!ClockedMVC()) return Produce(out);
    if (lead.Started() && lead.Pop(*out)) return VC_PICTURE;
    if (lead.Started()) return Produce(out);

    VideoPicture nextPicture;
    const auto ret=Produce(&nextPicture);
    if (ret==VC_EOF && lead.Pop(*out)) return VC_PICTURE;
    if (ret==VC_REOPEN || ret==VC_FLUSHED || ret==VC_ERROR) lead.Clear();
    if (ret!=VC_PICTURE) return ret;
    // Do not fill the startup reservoir with decoder preroll before a seek.
    if (!lead.Size() && (!nextPicture.processing.future || (nextPicture.iFlags&DVP_FLAG_DROPPED)))
    {
      out->CopyRef(nextPicture);
      return VC_PICTURE;
    }
    if (!lead.Prime(nextPicture,*out)) return VC_NONE;
    CLog::Log(LOGINFO,"AM9 MEMC MVC primed pairs={} spanMs={:.1f} asyncProcessor={}",
              lead.Size()+1,(nextPicture.pts-out->pts)/1000.0,bool(prepare));
    return VC_PICTURE;
  }

  VCReturn Produce(VideoPicture* out)
  {
    if (!pending)
    {
      const auto ret=Read();
      if (ret==VC_EOF && a.videoBuffer)
      {
        out->CopyRef(a);
        if(ClockedMVC())
        {
          MarkClocked(*out);
          a.Reset();
          return VC_PICTURE;
        }
        out->pts=next;
        out->dts=DVD_NOPTS_VALUE;
        out->iDuration=interval;
        next+=interval;
        if (!Due(next,a.pts+source))
          a.Reset();
        return VC_PICTURE;
      }
      if (ret!=VC_PICTURE) return ret;
      if (tab && b.videoBuffer && !(b.iFlags&(DVP_FLAG_DROPPED|DVP_FLAG_INTERLACED)))
      {
        if (b.videoBuffer->GetFormat()!=AV_PIX_FMT_YUV420P ||
            int(b.iWidth)!=inputWidth || int(b.iHeight)!=inputHeight) return VC_ERROR;
        VideoPicture packed;
        packed.SetParams(b);
        packed.iWidth*=2;
        packed.iHeight/=2;
        packed.qp_table=nullptr;
        Image src,dst;
        if (!Allocate(packed) || !Map(b,src) || !Map(packed,dst)) return VC_ERROR;
        b.videoBuffer->SyncStart();
        packed.videoBuffer->SyncStart();
        const bool ok=PackTAB(src,dst,inputWidth,inputHeight,bottomFirst);
        packed.videoBuffer->SyncEnd();
        b.videoBuffer->SyncEnd();
        if (!ok) return VC_ERROR;
        b.CopyRef(packed);
      }
      if (eyes==2)
      {
        b.processing.hdmi3D=hdmi3D;
        b.processing.topBottom=topBottom;
        b.processing.swapEyes=swapEyes;
        b.processing.views=2;
        b.stereoMode.clear();
        b.iDisplayWidth=b.iHeight*16/9;
        b.iDisplayHeight=b.iHeight;
      }
      if (!b.videoBuffer || b.videoBuffer->GetFormat()!=AV_PIX_FMT_YUV420P ||
          b.iFlags&(DVP_FLAG_DROPPED|DVP_FLAG_INTERLACED) ||
          b.pts==DVD_NOPTS_VALUE || b.iWidth%(eyes*2) || b.iHeight%2 ||
          b.iWidth<32 || b.iHeight<32 || b.iWidth>3840 || b.iHeight>1088)
      {
        a.Reset();
        out->CopyRef(b);
        MarkClocked(*out);
        b.Reset();
        return VC_PICTURE;
      }
      const bool spans=prepare->Crossed(a.videoBuffer?a.pts:b.pts,b.pts);
      if (!a.videoBuffer || a.iWidth!=b.iWidth || a.iHeight!=b.iHeight ||
          b.pts-a.pts<source*0.5 || b.pts-a.pts>source*(spans?2.6:1.6))
      {
        // Preserve the original across a timestamp discontinuity; never
        // estimate motion between pictures on opposite sides of a seek.
        const bool previous=a.videoBuffer!=nullptr;
        if (previous) {out->CopyRef(a);MarkClocked(*out);}
        a.CopyRef(b);
        b.Reset();
        currentId=serial.fetch_add(1);
        next=a.pts;
        return previous ? VC_PICTURE : VC_NONE;
      }
      Image left,right;
      if (!Map(a,left) || !Map(b,right)) return VC_ERROR;
      // Source frames are immutable. Reuse the cut samples and already
      // prepared network input for A instead of synchronizing the old DMA
      // buffer for a second CPU access on every MVC pair.
      const auto prepStart=std::chrono::steady_clock::now();
      const bool duplicate=a.processing.duplicateView && b.processing.duplicateView;
      const bool readA=!prepare->Reuses(currentId,duplicate && eyes==2?1:eyes);
      if(readA) a.videoBuffer->SyncStart();
      b.videoBuffer->SyncStart();
      const auto begin=std::chrono::steady_clock::now();
      pair.futureId=serial.fetch_add(1);
      pair.usePrepared=prepare->Async();
      if(ClockedMVC())next=a.pts;
      auto frame=[](const Image& image,uint64_t serial)
      {
        KODI_VP_FRAME result{};
        result.serial=serial;
        for(int p=0;p<3;++p)
          result.planes[p]={image.plane[p],image.stride[p],-1,0};
        return result;
      };
      KODI_VP_PREPARE_REQUEST request{};
      request.pair.current=frame(left,currentId);
      request.pair.future=frame(right,pair.futureId);
      request.pair.format=KODI_VP_I420;
      request.pair.width=a.iWidth;
      request.pair.height=a.iHeight;
      request.pair.views=eyes;
      request.pair.layout=eyes==2?KODI_VP_LAYOUT_SBS:KODI_VP_LAYOUT_MONO;
      request.pair.presentation_layout=eyes==2?(topBottom?KODI_VP_LAYOUT_TB:KODI_VP_LAYOUT_SBS):KODI_VP_LAYOUT_MONO;
      request.pair.quality=level;
      request.pair.flags=(duplicate?KODI_VP_DUPLICATE_VIEW:0u) |
                         (ClockedMVC()?KODI_VP_DISPLAY_CLOCKED:0u);
      cut=prepare->Cut(request.pair);
      if(pair.usePrepared && !cut)
      {
        request.next_pts_us=next;
        request.interval_us=interval;
        request.start_pts_us=a.pts;
        request.end_pts_us=b.pts;
        fields=prepare->Submit(request);
      }
      const auto done=std::chrono::steady_clock::now();
      b.videoBuffer->SyncEnd();
      if(readA) a.videoBuffer->SyncEnd();
      const auto prepEnd=std::chrono::steady_clock::now();
      prepUs+=std::chrono::duration_cast<std::chrono::microseconds>(prepEnd-prepStart).count();
      syncUs+=std::chrono::duration_cast<std::chrono::microseconds>((begin-prepStart)+(prepEnd-done)).count();
      ++prepCount;
      b.videoBuffer->Acquire();
      pair.future=std::shared_ptr<CVideoBuffer>(b.videoBuffer,[](CVideoBuffer* p){p->Release();});
      pair.processor=processor;
      pair.currentId=currentId;
      pair.views=eyes;
      pair.hdmi3D=hdmi3D;
      pair.topBottom=topBottom;
      pair.swapEyes=swapEyes;
      pair.quality=level;
      pair.doubleRate=doubleRate || repeatFilm;
      pair.filmSteps=repeatFilm ? (spans ? 4u : 2u) : 0u;
      pending=true;
    }

    out->CopyRef(a);
    out->qp_table=nullptr;
    out->processing=pair;
    out->processing.cut=cut;
    if(ClockedMVC())
    {
      MarkClocked(*out);
      out->processing.pairDuration=b.pts-a.pts;
      out->iDuration=out->processing.pairDuration;
      out->pts=a.pts;
      out->dts=DVD_NOPTS_VALUE;
      if(!cut && !fields.empty())out->processing.prepared=fields.front();
      if(outputId<=2)
        CLog::Log(LOGINFO,"AM9 MEMC MVC pair={} pts={:.0f} delta={:.0f} cut={} target={:.3f}",
                  outputId,out->pts,out->iDuration,cut,out->processing.targetFps);
      currentId=pair.futureId;
      pair={};
      fields.clear();
      a.CopyRef(b);
      b.Reset();
      pending=false;
      return VC_PICTURE;
    }
    out->processing.streamId=streamId;
    out->processing.outputId=++outputId;
    if (mvc && outputId<=2)
      CLog::Log(LOGINFO,"AM9 MEMC MVC output={} pts={:.0f} delta={:.0f} cut={}",outputId,next,b.pts-a.pts,cut);
    out->processing.targetFps=double(DVD_TIME_BASE)/interval;
    out->processing.phase=cut ? 0.0f : static_cast<float>(std::clamp((next-a.pts)/(b.pts-a.pts),0.0,1.0));
    if(!cut && out->processing.phase>.025f)
      for(const auto& field:fields)
        if(!field->exact || field->phase==out->processing.phase)
        {
          out->processing.prepared=field;
          break;
        }
    out->pts=next;
    out->dts=DVD_NOPTS_VALUE;
    out->iDuration=interval;
    out->iRepeatPicture=0;
    next+=interval;
    if (!Due(next,b.pts))
    {
      currentId=pair.futureId;
      pair={};
      fields.clear();
      a.CopyRef(b);
      b.Reset();
      pending=false;
    }
    return VC_PICTURE;
  }
};

std::unique_ptr<CDVDVideoCodec> Create(CProcessInfo& info, CDVDStreamInfo& h, CDVDCodecOptions& options)
{
  KODI_VP_CONFIGURATION configuration{};
  auto processor=Configure(h,configuration);
  if(!processor)return {};
  auto decoder=std::make_unique<Codec>(info,std::move(processor),configuration);
  if (decoder->Open(h,options)) return decoder;
  CLog::Log(LOGWARNING,"AM9 MEMC open failed stereo='{}' tag={:08x}",h.stereo_mode,unsigned(h.codec_tag));
  return {};
}
}

#include "../LiuqinVideoBatch.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
    assert(!VideoArena::poolLayout(VideoFHD,false,0x4000,3114848,512,2074112,1920,1920));
    assert(VideoArena::poolLayout(VideoFHD,false,0x4000,3140768,4096,2093056,1920,1920));
    assert(VideoArena::poolLayout(VideoUHD,true,0x4000,25073344,4096,16715776,7680,7680));
    assert(!VideoArena::poolLayout(VideoFHD,false,0x4000,3137535,4096,2093056,1920,1920));
    assert(!VideoArena::poolLayout(VideoFHD,false,0x4000,3140768,4096,2077696,1920,1920));
    assert(!VideoArena::poolLayout(VideoFHD,false,UINT64_MAX-4095,3140768,4096,2093056,1920,1920));
    static_assert(VideoArena::codedEdge(852,856,true));
    static_assert(VideoArena::codedEdge(1080,1088,true));
    static_assert(!VideoArena::codedEdge(852,856,false));
    static_assert(!VideoArena::codedEdge(852,848,true));
    static_assert(!VideoArena::codedEdge(852,872,true));
    static_assert(!VideoArena::codedEdge(852,854,true));
    static_assert(VideoArena::hfiPlane(VideoUHD,false)==0x0f000880);
    static_assert(VideoArena::hfiPlane(VideoUHD,true)==0x0f000440);
    assert(!videoRawExtent(25165824,0,50135040,25067520,true));
    assert(videoRawExtent(25165824,0,25067520,25067520,true));
    unsigned bindings[]={2,0,3};
    assert(videoRawSlot(0x12000,0x10000,4096,bindings,3,4,0)==0);
    assert(videoRawSlot(0x12000,0x10000,4096,bindings,3,4,1)==~0u);
    for (uint64_t bad:{0xffffULL,0x11000ULL,0x12001ULL,0x14000ULL,0x100012000ULL})
        assert(videoRawSlot(bad,0x10000,4096,bindings,3,4,0)==~0u);
    bindings[1]=2;
    assert(videoRawSlot(0x12000,0x10000,4096,bindings,3,4,0)==~0u);
    assert(videoRawExtent(25165824,4096,25067520,25067520,true));
    assert(!videoRawExtent(25165824,1,25067520,25067520,true));
    assert(!videoRawExtent(25165824,0xfffffffe,25067520,25067520,true));
    assert(!videoRawExtent(25165824,0,25067519,25067520,true));
    uint8_t frame[50]={};
    for (unsigned i=0;i<34;++i) frame[i]=videoFHDConfig[i];
    frame[37]=1; frame[38]=0x65;
    assert(videoAvcPrefix(frame,39)==34);
    frame[37]=0; frame[38]=0;
    frame[48]=1; frame[49]=0x65;
    assert(videoAvcPrefix(frame,50)==45);
    for (unsigned n=0;n<50;++n) assert(!videoAvcPrefix(frame,n));
    frame[30]=0x06;
    assert(!videoAvcPrefix(frame,50));
    uint8_t repeated[73]={};
    for (unsigned i=0;i<34;++i) repeated[i]=repeated[34+i]=videoFHDConfig[i];
    repeated[71]=1; repeated[72]=0x65;
    assert(videoAvcPrefix(repeated,sizeof repeated)==34);
    assert(avcNalEnd(repeated,sizeof repeated,34)==60);
    assert(avcNalEnd(repeated,sizeof repeated,60)==68);
    repeated[38]=0x67;
    assert(avcRepeatedSet(repeated,34,repeated+38,22));
    assert(avcRepeatedSet(repeated,34,repeated+64,4));
    repeated[67]^=1;
    assert(!avcRepeatedSet(repeated,34,repeated+64,4));
    assert(!avcRepeatedSet(repeated,34,repeated+64,1));
    const unsigned samples[]={462878,376926,310527,78851,65536,65537};
    unsigned next=65536,used=0;
    VideoBatch b{};
    b.resolution=(1280u<<16)|1024;
    VideoWindow plan{};
    for (auto bytes:samples) {
        const auto capacity=videoCapacity(used,bytes,videoBudget(b.resolution));
        assert(capacity>=used+bytes && capacity<=videoBudget(b.resolution));
        b.lengths[b.count++]=bytes;
        used+=bytes;
        assert(videoInputSpan(bytes)>=bytes && !(videoInputSpan(bytes)%65536));
        next+=videoInputSpan(bytes);
    }
    assert(!videoCapacity(used,UINT32_MAX,videoBudget(b.resolution)));
    assert(!plan.plan(b,next-1) && plan.plan(b,next));
    assert(plan.offsets[b.count+1]==next);
    plan.pictures=(1u<<b.count)-1;
    plan.returned=plan.pictures*2;
    assert(!plan.ready(b.count));
    plan.returned|=1;
    assert(plan.ready(b.count));
    b.continued=1;
    assert(plan.plan(b,next) && plan.returned==1 && !plan.pictures);
    unsigned ids[9]={0,1,2,3,4,5,6,7,8};
    for (unsigned frames:{12u,16u,24u}) {
      for (unsigned i=0;i<9;++i) ids[i]=i;
      for (unsigned round=0;round<500;++round) {
        auto free=plan.freeSurfaces(8+frames,ids,9);
        unsigned consumed=0;
        for (unsigned i=0;i<frames;++i) {
            unsigned slot=(round+i*5)%9;
            assert(!(consumed&(1u<<ids[slot])));
            consumed|=1u<<ids[slot];
            if (i+1==frames) break;
            assert(free);
            ids[slot]=__builtin_ctz(free);
            free&=free-1;
        }
        assert(!free);
      }
    }
    constexpr unsigned sxga=(1280u<<16)|1024;
    assert(videoDynamicAvc(sxga) && videoPixels(sxga)==1966080);
    assert(!videoSupported(sxga+1) && !videoSupported((4098u<<16)|1024));
    assert(!videoSupported((2162u<<16)|2162));
    unsigned maximum=0, tested=0, max10=0;
    for (unsigned w=240;w<=4096;w+=2) for (unsigned h=240;h<=4096;h+=2) {
        unsigned r=(w<<16)|h;
        bool expected=(w<=2160 || h<=2160) && (w>=320 || h>=320);
        assert(videoSupported(r)==expected);
        if (!expected) continue;
        ++tested;
        if (videoRaw(r)) {
            VideoBatch b10{};
            b10.p010=b10.hevc=1;
            b10.resolution=r;
            const auto ten=VideoArena::layout(r,true);
            const auto main8=VideoArena::layout(r,false,true);
            assert(main8.comvSpan==ten.comvSpan && main8.mappedBytes<=VideoArena::maxBytes);
            assert(ten.comvSpan>=w*h*ten.comvCount+512);
            if (r==VideoUHD) assert(ten.comvSpan>=0x375f000+512);
            const unsigned stride=VideoArena::stride(r,true);
            const unsigned y=VideoArena::hfiPlane(r,false),uv=VideoArena::hfiPlane(r,true);
            const unsigned samples=(y>>16)*(y&65535)+(uv>>16)*(uv&65535);
            assert(samples*2==stride*((h+31)/32*32)*3/2);
            assert(samples*2<=ten.surfaceBytes && samples<=main8.surfaceBytes);
            assert(stride>=w*2 && stride%256==0);
            assert(ten.surfaceBytes>=stride*((h+31)/32*32)*3/2);
            assert(ten.mappedBytes<=VideoArena::maxBytes);
            assert(ten.rawOffset-ten.dpbOffset==VideoArena::surfaces*ten.dpbBytes);
            assert(ten.dpbBytes>=w*h*2 && !(ten.dpbBytes%16384));
            assert(ten.mappedBytes<=VideoArena::reserve(VideoHD,false,false,true).mappedBytes);
            assert(ten.mappedBytes-ten.rawOffset>=ten.surfaceBytes*(VideoArena::surfaces+b10.limit()-1));
            assert(ten.poolBytes<=VideoArena::reserve(VideoUHD,true).poolBytes);
            if (ten.mappedBytes>max10) max10=ten.mappedBytes;
        }
        auto a=VideoArena::layout(r);
        assert(a.mappedBytes<=VideoArena::reserve(videoLarge(r)?VideoUHD:VideoHD).mappedBytes);
        if (r!=VideoSD) assert(videoStorage(r)==sizeof(VideoRawView));
        assert(a.surfaceBytes>=((w+127)/128*128)*((h+31)/32*32)*3/2);
        if (a.mappedBytes>maximum) maximum=a.mappedBytes;
        assert(a.poolBytes<=VideoArena::layout(VideoUHD).poolBytes);
        assert(a.dpbOffset-a.streamOffset>=videoBudget(r)+65536+videoGroup(r)*65535);
        if (videoRaw(r)) assert(VideoArena::rawCount(r)>=9+videoGroup(r)-1);
    }
    printf("tested=%u max=%u max10=%u\n",tested,maximum,max10);
    assert(maximum<=VideoArena::maxBytes);
    const uint32_t modes[]={VideoSD,VideoHD,sxga,VideoFHD,VideoUHD};
    unsigned previous=0;
    for (auto r:modes) {
        auto a=VideoArena::layout(r);
        unsigned w=r>>16,h=r&65535;
        assert(a.mappedBytes>previous && a.mappedBytes<=VideoArena::maxBytes);
        assert(a.rawOffset-a.dpbOffset==9*a.surfaceBytes);
        assert(a.mappedBytes-a.rawOffset>=VideoArena::rawCount(r)*a.surfaceBytes);
        previous=a.mappedBytes;
        assert(a.dpbOffset-a.streamOffset>=videoBudget(r)+65536+videoGroup(r)*65535);
        assert(a.surfaceBytes>=((w+127)/128*128)*((h+31)/32*32)*3/2);
        assert(a.poolBytes/4096>=2+(a.mappedBytes+2097151)/2097152);
        assert(!(a.mappedBytes%16384) && !(a.rawOffset%16384));
        if (r==VideoHD) assert(a.comvSpan==4194304 && a.binBytes==5652480);
        if (r==VideoFHD) assert(a.binBytes==12533760 && a.comvSpan>=10753792);
        if (r==VideoUHD) {
            assert(VideoArena::rawCount(r)>=videoGroup(r) && videoGroup(r)==16);
            assert(VideoArena::rawCount(r)>=VideoArena::surfaces+videoGroup(r)-1);
            assert(a.poolBytes/4096>=3+(a.mappedBytes+2097151)/2097152);
            assert(videoGroup(r)*videoStorage(r)<=16384);
            assert(a.scratchSize>=0x4f4700+0x4a800);
            assert(a.binBytes==49766400 && a.comvSpan>=36709120);
        }
        assert(a.streamOffset==VideoArena::queueSize+3*a.scratchSize+a.comvSpan+a.binSpan);
        printf("%ux%u arena=%u pool=%u\n",w,h,a.mappedBytes,a.poolBytes);
    }
    assert(!VideoArena::layout(0xffffffff).mappedBytes);
}

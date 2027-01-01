// Host-only: feed an MP4's compressed samples through the driver's AVC helpers.
#import <AVFoundation/AVFoundation.h>
#include "../LiuqinVideoBatch.h"
#include <cassert>
#include <vector>
int main(int argc,char **argv) {
  @autoreleasepool {
    assert(argc==2);
    NSURL *url=[NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[1]]];
    AVAsset *asset=[AVURLAsset URLAssetWithURL:url options:nil];
    AVAssetTrack *track=[asset tracksWithMediaType:AVMediaTypeVideo].firstObject;
    AVAssetReader *reader=[[AVAssetReader alloc] initWithAsset:asset error:nil];
    AVAssetReaderTrackOutput *out=[[AVAssetReaderTrackOutput alloc] initWithTrack:track outputSettings:nil];
    [reader addOutput:out];
    assert([reader startReading]);
    VideoBatch b{};
    VideoWindow window{};
    unsigned frames=0,keys=0,windows=0,maxPayload=0,used=0;
    std::vector<uint8_t> config,au;
    auto flush=[&]() {
        auto a=VideoArena::layout(b.resolution);
        assert(window.plan(b,a.dpbOffset-a.streamOffset));
        if (used>maxPayload) maxPayload=used;
        ++windows;
        b.continued=1;
        used=b.count=0;
    };
    while (CMSampleBufferRef sample=[out copyNextSampleBuffer]) {
        auto desc=CMSampleBufferGetFormatDescription(sample);
        if (!CMSampleBufferGetNumSamples(sample)) { CFRelease(sample); continue; }
        if (!desc || CMFormatDescriptionGetMediaSubType(desc)!=kCMVideoCodecType_H264) {
            fprintf(stderr,"sample %u subtype=%08x\n",frames,desc?CMFormatDescriptionGetMediaSubType(desc):0);
            return 1;
        }
        auto dim=CMVideoFormatDescriptionGetDimensions(desc);
        b.resolution=(uint32_t(dim.width)<<16)|dim.height;
        assert(videoSupported(b.resolution));
        au.clear();
        if (!frames) {
            size_t count=1;
            for (size_t i=0;i<count;++i) {
                const uint8_t *set=nullptr;
                size_t size=0;
                int length=0;
                assert(!CMVideoFormatDescriptionGetH264ParameterSetAtIndex(desc,i,&set,&size,&count,&length));
                assert(length==4);
                au.insert(au.end(),{0,0,0,1});
                au.insert(au.end(),set,set+size);
            }
        }
        auto block=CMSampleBufferGetDataBuffer(sample);
        size_t base=au.size(),size=CMBlockBufferGetDataLength(block);
        au.resize(base+size);
        assert(!CMBlockBufferCopyDataBytes(block,0,size,au.data()+base));
        CFRelease(sample);
        for (size_t i=base;i<au.size();) {
            assert(au.size()-i>=4);
            unsigned len=0;
            for (unsigned j=0;j<4;++j) { len=(len<<8)|au[i+j]; au[i+j]=j==3; }
            assert(len && len<=au.size()-i-4);
            i+=4+len;
        }
        unsigned pos=0,bytes=0;
        if (!frames) {
            unsigned offset=0;
            bytes=avcInitialSets(au.data(),au.size(),offset);
            assert(bytes);
            pos=offset+bytes;
            config.assign(au.begin()+offset,au.begin()+pos);
            printf("avcC=%zu offset=%u selected=%u\n",base,offset,bytes);
        }
        bool picture=false;
        while (pos<au.size()) {
            assert(pos+5<=au.size());
            unsigned end=avcNalEnd(au.data(),au.size(),pos),type=au[pos+4]&31;
            if (type==7 || type==8)
                assert(avcRepeatedSet(config.data(),config.size(),au.data()+pos+4,end-pos-4));
            else if (type==5 || type==1) {
                assert(frames || type==5);
                if (!picture && type==5) ++keys;
                picture=true;
                bytes+=end-pos;
            } else assert(type==6 || (type>=9 && type<=12));
            pos=end;
        }
        assert(picture);
        if (b.count && !videoCapacity(used,bytes,videoBudget(b.resolution))) flush();
        assert(videoCapacity(used,bytes,videoBudget(b.resolution)));
        used+=bytes;
        b.lengths[b.count++]=bytes;
        ++frames;
        if (b.count==videoGroup(b.resolution)) flush();
    }
    assert(reader.status==AVAssetReaderStatusCompleted && frames);
    if (b.count) flush();
    printf("PASS samples=%u IDR=%u windows=%u peak=%u\n",frames,keys,windows,maxPayload);
  }
}

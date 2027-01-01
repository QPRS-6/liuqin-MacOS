// clang -fobjc-arc scripts/video-mac001.m -framework Foundation -framework VideoToolbox -framework CoreMedia -framework CoreVideo -o video-mac001
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>

#ifdef MAC001_AVC_FIXTURE
enum { W=320, H=240, N=12 };
static int dumpFrame(CMSampleBufferRef sample, int index) {
    CMFormatDescriptionRef fd=CMSampleBufferGetFormatDescription(sample);
    for (int j=0;!index && j<2;j++) {
        const uint8_t *data; size_t len; int field;
        if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fd,j,&data,&len,NULL,&field)||field!=4) return 1;
        printf("00000001");
        for (size_t i=0;i<len;i++) printf("%02x",data[i]);
    }
    CMBlockBufferRef block=CMSampleBufferGetDataBuffer(sample);
    size_t len=CMBlockBufferGetDataLength(block);
    NSMutableData *buf=[NSMutableData dataWithLength:len];
    uint8_t *data=buf.mutableBytes;
    if (!data || CMBlockBufferCopyDataBytes(block,0,len,data)) return 1;
    unsigned slices=0;
    for (size_t p=0;p<len;) {
        if (len-p<4) return 1;
        uint32_t n; memcpy(&n,data+p,4); n=__builtin_bswap32(n); p+=4;
        if (!n || n>len-p) return 1;
        if ((data[p]&31)==5 || (data[p]&31)==1) {
            slices++;
            printf("00000001");
            for (size_t i=0;i<n;i++) printf("%02x",data[p+i]);
        }
        p+=n;
    }
    puts("");
    return !slices;
}
#else
enum { W=640, H=360, N=12 };
#endif
typedef struct {
    CMSampleBufferRef samples[N];
    unsigned seen, bad;
} Run;

static void encoded(void *ctx, void *tag, OSStatus err, VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
    Run *r=ctx;
    if (err || !sample || !CMSampleBufferDataIsReady(sample)) {
        fprintf(stderr,"encode callback %d flags=%u\n",err,flags);
        return;
    }
    CFRetain(sample);
    r->samples[(uintptr_t)tag]=sample;
}

static void decoded(void *ctx, void *tag, OSStatus err, VTDecodeInfoFlags flags,
                    CVImageBufferRef img, CMTime pts, CMTime duration) {
    Run *r=ctx;
    if (err || !img || CVPixelBufferGetWidth(img)!=W || CVPixelBufferGetHeight(img)!=H ||
        CVPixelBufferGetPlaneCount(img)!=2 || CVPixelBufferLockBaseAddress(img,kCVPixelBufferLock_ReadOnly)) {
        fprintf(stderr,"decode callback %d flags=%u\n",err,flags);
        return;
    }
    const uint8_t *p=CVPixelBufferGetBaseAddressOfPlane(img,0);
    size_t stride=CVPixelBufferGetBytesPerRowOfPlane(img,0);
    unsigned i=(unsigned)(uintptr_t)tag;
    for (unsigned y=0;y<H;y+=8)
        if (abs((int)p[y*stride+W/2]-(32+14*(int)i))>10) {
            __atomic_fetch_or(&r->bad,1u<<i,__ATOMIC_RELAXED);
            break;
        }
    CVPixelBufferUnlockBaseAddress(img,kCVPixelBufferLock_ReadOnly);
    __atomic_fetch_or(&r->seen,1u<<i,__ATOMIC_RELAXED);
}

#define CHECK(stage,call) do { OSStatus e=(call); if(e){fprintf(stderr,"%s OSStatus=%d\n",stage,e);goto done;} } while(0)
static int probe(CMVideoCodecType codec, BOOL hwEnc, BOOL hwDec) {
    Run r={0};
    VTCompressionSessionRef enc=NULL;
    VTDecompressionSessionRef dec=NULL;
    CVPixelBufferRef pb=NULL;
    int result=1;
    NSDictionary *attrs=@{(__bridge NSString*)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
                          (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey:@{}};
    NSDictionary *es=@{(__bridge NSString*)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder:@(hwEnc)};
    NSDictionary *ds=@{(__bridge NSString*)kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder:@(hwDec)};
    VTDecompressionOutputCallbackRecord cb={decoded,&r};
    printf("%s requireHW enc=%d dec=%d\n",codec==kCMVideoCodecType_H264?"H264":"HEVC",hwEnc,hwDec);
    CHECK("create encoder",VTCompressionSessionCreate(NULL,W,H,codec,(__bridge CFDictionaryRef)es,
          (__bridge CFDictionaryRef)attrs,NULL,encoded,&r,&enc));
    CHECK("reordering",VTSessionSetProperty(enc,kVTCompressionPropertyKey_AllowFrameReordering,kCFBooleanFalse));
    CHECK("prepare",VTCompressionSessionPrepareToEncodeFrames(enc));
    for (uintptr_t i=0;i<N;i++) {
        CHECK("allocate",CVPixelBufferPoolCreatePixelBuffer(NULL,VTCompressionSessionGetPixelBufferPool(enc),&pb));
        CHECK("lock",CVPixelBufferLockBaseAddress(pb,0));
        for (int plane=0;plane<2;plane++)
            memset(CVPixelBufferGetBaseAddressOfPlane(pb,plane),plane?128:32+14*i,
                   CVPixelBufferGetBytesPerRowOfPlane(pb,plane)*CVPixelBufferGetHeightOfPlane(pb,plane));
        CVPixelBufferUnlockBaseAddress(pb,0);
        CHECK("encode",VTCompressionSessionEncodeFrame(enc,pb,CMTimeMake(i,30),CMTimeMake(1,30),NULL,(void*)i,NULL));
        CVPixelBufferRelease(pb); pb=NULL;
    }
    CHECK("flush encoder",VTCompressionSessionCompleteFrames(enc,kCMTimeInvalid));
    if (!r.samples[0]) goto done;
#ifdef MAC001_AVC_FIXTURE
    if (codec==kCMVideoCodecType_H264)
        for (int i=0;i<4;i++) if (!r.samples[i] || dumpFrame(r.samples[i],i)) goto done;
#endif
    CHECK("create decoder",VTDecompressionSessionCreate(NULL,CMSampleBufferGetFormatDescription(r.samples[0]),
          (__bridge CFDictionaryRef)ds,(__bridge CFDictionaryRef)attrs,&cb,&dec));
    for (uintptr_t i=0;i<N;i++) {
        if (!r.samples[i]) goto done;
        CHECK("decode",VTDecompressionSessionDecodeFrame(dec,r.samples[i],0,(void*)i,NULL));
    }
    CHECK("flush decoder",VTDecompressionSessionFinishDelayedFrames(dec));
    CHECK("wait",VTDecompressionSessionWaitForAsynchronousFrames(dec));
    result=r.seen!=(1u<<N)-1 || r.bad;
done:
    if (pb) CVPixelBufferRelease(pb);
    if (dec) { VTDecompressionSessionInvalidate(dec); CFRelease(dec); }
    if (enc) { VTCompressionSessionInvalidate(enc); CFRelease(enc); }
    unsigned count=0;
    for (int i=0;i<N;i++) if (r.samples[i]) { count++; CFRelease(r.samples[i]); }
    printf("encoded=%u decoded=%u luma_errors=%u %s\n",count,__builtin_popcount(r.seen),
           __builtin_popcount(r.bad),result?"FAIL":"PASS");
    return result;
}

int main(int argc,char **argv) {
    @autoreleasepool {
        BOOL enc=argc>1 && !strcmp(argv[1],"hw-encode");
        BOOL dec=argc>1 && !strcmp(argv[1],"hw-decode");
        if (argc>2 || (argc==2 && !enc && !dec)) return 2;
        int rc=probe(kCMVideoCodecType_H264,enc,dec);
        return rc | probe(kCMVideoCodecType_HEVC,enc,dec);
    }
}

#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <unistd.h>

#include <time.h>
#if defined(MOVIE_UHD)
enum { W=3840,H=2160,N=720 };
#elif defined(MOVIE_FHD)
enum { W=1920,H=1080,N=360 };
#elif defined(MOVIE_HD)
enum { W=1280,H=720,N=120 };
#else
enum { W=320,H=240,N=120 };
#endif
enum { Scale=W/320, Box=64*Scale, Top=(H-Box)/2 };
enum { FPS=W>=1920?60:30, Group=W==3840?8:W==1920?12:24 };
static int left(unsigned i) { i%=120; return Scale*(8+4*(i<60?i:119-i)); }
static int chroma(unsigned i) { return 72+24*((i/24)%5); }
#define TRY(x) do { OSStatus r=(x); if(r){fprintf(stderr,"%s: %d\n",#x,r);return 1;} } while(0)

#ifdef MAKE_MOVIE
static CMSampleBufferRef samples[N];
static void encoded(void *ctx,void *tag,OSStatus e,VTEncodeInfoFlags flags,CMSampleBufferRef sample) {
    if (!e && sample) samples[(uintptr_t)tag]=(CMSampleBufferRef)CFRetain(sample);
}
static int run(NSURL *url) {
    VTCompressionSessionRef enc=NULL;
    NSDictionary *attrs=@{(id)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
                          (id)kCVPixelBufferIOSurfacePropertiesKey:@{}};
    TRY(VTCompressionSessionCreate(NULL,W,H,kCMVideoCodecType_H264,NULL,(__bridge CFDictionaryRef)attrs,NULL,encoded,NULL,&enc));
    TRY(VTSessionSetProperty(enc,kVTCompressionPropertyKey_AllowFrameReordering,kCFBooleanFalse));
#ifdef MOVIE_UHD
    TRY(VTSessionSetProperty(enc,kVTCompressionPropertyKey_AverageBitRate,(__bridge CFNumberRef)@40000000));
#endif
    TRY(VTCompressionSessionPrepareToEncodeFrames(enc));
    for (unsigned i=0;i<N;i++) {
        CVPixelBufferRef pb=NULL;
        TRY(CVPixelBufferPoolCreatePixelBuffer(NULL,VTCompressionSessionGetPixelBufferPool(enc),&pb));
        TRY(CVPixelBufferLockBaseAddress(pb,0));
        for (unsigned plane=0;plane<2;plane++) {
            uint8_t *p=CVPixelBufferGetBaseAddressOfPlane(pb,plane);
            size_t stride=CVPixelBufferGetBytesPerRowOfPlane(pb,plane);
            for (int y=0;y<H;y+=1+plane,p+=stride) {
                memset(p,plane?128:36+y/(H>1080?16:8),W);
                if(y>=Top && y<Top+Box) for(int x=left(i);x<left(i)+Box;x++)
                    p[x]=plane?(x%2?190:chroma(i)):200;
            }
        }
        CVPixelBufferUnlockBaseAddress(pb,0);
        NSDictionary *force=@{(id)kVTEncodeFrameOptionKey_ForceKeyFrame:@YES};
        TRY(VTCompressionSessionEncodeFrame(enc,pb,CMTimeMake(i,FPS),CMTimeMake(1,FPS),
            i%Group?NULL:(__bridge CFDictionaryRef)force,(void *)(uintptr_t)i,NULL));
        CVPixelBufferRelease(pb);
    }
    TRY(VTCompressionSessionCompleteFrames(enc,kCMTimeInvalid));
    if (!samples[0]) return 1;
    CMFormatDescriptionRef fmt=CMSampleBufferGetFormatDescription(samples[0]);
    for(int j=0;j<2;j++) {
        const uint8_t *p; size_t len;
        TRY(CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt,j,&p,&len,NULL,NULL));
        for (size_t k=0;k<len;k++) printf("%02x",p[k]);
        puts("");
    }
    NSError *error=nil;
    AVAssetWriter *w=[AVAssetWriter assetWriterWithURL:url fileType:AVFileTypeMPEG4 error:&error];
    AVAssetWriterInput *in=[AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:nil sourceFormatHint:fmt];
    if (!w || ![w canAddInput:in]) return 1;
    [w addInput:in];
    if (![w startWriting]) return 1;
    [w startSessionAtSourceTime:kCMTimeZero];
    for(int i=0;i<N;i++) {
        if (!samples[i] || CMSampleBufferGetTotalSampleSize(samples[i])>65472) return 1;
        for(int k=0;k<5000 && !in.readyForMoreMediaData;k++) usleep(1000);
        if (![in appendSampleBuffer:samples[i]]) return 1;
        CFRelease(samples[i]);
    }
    [in markAsFinished];
    dispatch_semaphore_t done=dispatch_semaphore_create(0);
    [w finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(done); }];
    dispatch_semaphore_wait(done,DISPATCH_TIME_FOREVER);
    VTCompressionSessionInvalidate(enc); CFRelease(enc);
    return w.status!=AVAssetWriterStatusCompleted;
}
#else
static unsigned seen[N],bad;
static uint64_t completed[N];
static BOOL playing;
static CVPixelBufferRef pending[N];
static CMTime timestamps[N];
static unsigned queued,stopPlayback,decodeDone;
static int decodeResult;
static uint64_t nowNs(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC); }
static void decoded(void *ctx,void *tag,OSStatus e,VTDecodeInfoFlags flags,CVImageBufferRef img,CMTime pts,CMTime duration) {
    unsigned i=(unsigned)(uintptr_t)tag;
    if (e || i>=N || !img || !CVPixelBufferGetIOSurface(img) || CVPixelBufferGetWidth(img)!=W ||
        CVPixelBufferGetHeight(img)!=H || CVPixelBufferGetPixelFormatType(img)!=kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
        CVPixelBufferLockBaseAddress(img,kCVPixelBufferLock_ReadOnly)) {
        fprintf(stderr,"callback %u status=%d flags=%u\n",i,e,flags);
        __atomic_fetch_add(&bad,1,__ATOMIC_RELAXED); return;
    }
    unsigned errors=CMTimeCompare(pts,CMTimeMake(i,FPS))!=0;
    for(int plane=0;plane<2;plane++) {
        const uint8_t *p=CVPixelBufferGetBaseAddressOfPlane(img,plane);
        size_t stride=CVPixelBufferGetBytesPerRowOfPlane(img,plane);
        for(int y=2;y<H;y+=8) for(int x=2;x<W;x+=4) {
            int inside=x>=left(i) && x<left(i)+Box && y>=Top && y<Top+Box;
            const uint8_t *v=p+y/(1+plane)*stride+x;
            int expect=plane?(inside?chroma(i):128):(inside?200:36+y/(H>1080?16:8));
            errors+=abs(v[0]-expect)>20;
            if(plane) errors+=abs(v[1]-(inside?190:128))>20;
        }
    }
    CVPixelBufferUnlockBaseAddress(img,kCVPixelBufferLock_ReadOnly);
    if (playing && !errors) {
        timestamps[i]=pts;
        CVPixelBufferRef empty=NULL;
        CVPixelBufferRetain(img);
        if (!__atomic_compare_exchange_n(&pending[i],&empty,img,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED))
            CVPixelBufferRelease(img);
    }
    __atomic_store_n(&completed[i],clock_gettime_nsec_np(CLOCK_MONOTONIC),__ATOMIC_RELEASE);
    if(errors || __atomic_exchange_n(&seen[i],1,__ATOMIC_RELEASE)) {
        fprintf(stderr,"frame %u errors=%u\n",i,errors);
        __atomic_fetch_add(&bad,1,__ATOMIC_RELAXED);
    }
}
static int run(NSURL *url) {
    AVURLAsset *asset=[AVURLAsset URLAssetWithURL:url options:nil];
    AVAssetTrack *track=[asset tracksWithMediaType:AVMediaTypeVideo].firstObject;
    if (!track) { NSLog(@"No track: %@",url); return 1; }
    AVAssetReader *reader=[AVAssetReader assetReaderWithAsset:asset error:NULL];
    AVAssetReaderTrackOutput *out=[AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:nil];
    [reader addOutput:out];
    if (![reader startReading]) return 1;
    VTDecompressionSessionRef dec=NULL;
    VTDecompressionOutputCallbackRecord cb={decoded,NULL};
#ifdef HOST_CHECK
    NSDictionary *spec=@{};
#else
    NSDictionary *spec=@{(id)kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder:@YES};
#endif
    NSDictionary *attrs=@{(id)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
                          (id)kCVPixelBufferIOSurfacePropertiesKey:@{}};
    unsigned count=0,verified=0;
    uint64_t blocked=0,submitTime=0;
    uint64_t start=clock_gettime_nsec_np(CLOCK_MONOTONIC);
    while (1) {
        if (playing) {
            // Limit retained output while the display clock consumes frames.
            // Never block the VT callback or hold a surface lock while waiting.
            while (count-__atomic_load_n(&queued,__ATOMIC_ACQUIRE)>=32 &&
                   !__atomic_load_n(&stopPlayback,__ATOMIC_ACQUIRE) && !__atomic_load_n(&bad,__ATOMIC_RELAXED))
                usleep(1000);
            if (__atomic_load_n(&stopPlayback,__ATOMIC_ACQUIRE) || __atomic_load_n(&bad,__ATOMIC_RELAXED)) break;
        }
        CMSampleBufferRef sample=[out copyNextSampleBuffer];
        if (!sample) break;
        if (!CMSampleBufferGetNumSamples(sample)) { CFRelease(sample); continue; }
        if (!dec) {
            CMFormatDescriptionRef source=CMSampleBufferGetFormatDescription(sample);
            printf("MP4 codec=%08x samples=%ld\n",source?CMFormatDescriptionGetMediaSubType(source):0,(long)CMSampleBufferGetNumSamples(sample));
            TRY(VTDecompressionSessionCreate(NULL,source,
                (__bridge CFDictionaryRef)spec,(__bridge CFDictionaryRef)attrs,&cb,&dec));
#ifndef HOST_CHECK
            CFTypeRef hw=NULL;
            TRY(VTSessionCopyProperty(dec,kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,NULL,&hw));
            printf("MP4 hardware=%d\n",hw==kCFBooleanTrue);
            if (hw!=kCFBooleanTrue) return 1;
            CFRelease(hw);
#else
            puts("Host fixture validation only");
#endif
        }
        uint64_t submitStart=clock_gettime_nsec_np(CLOCK_MONOTONIC);
        TRY(VTDecompressionSessionDecodeFrame(dec,sample,kVTDecodeFrame_EnableAsynchronousDecompression,(void *)(uintptr_t)count,NULL));
        submitTime+=clock_gettime_nsec_np(CLOCK_MONOTONIC)-submitStart;
        CFRelease(sample);
        // UHD: queue one more compressed batch while the current batch is
        // delivered. Bound outstanding frames by the verified prefix, not
        // the highest callback ID (callbacks can arrive out of order).
        ++count;
        if (W==3840 || count%(2*Group)==0 || count==N) {
            const unsigned window=W==3840 && count<N ? 4*Group : 0;
            uint64_t before=clock_gettime_nsec_np(CLOCK_MONOTONIC);
            for (;;) {
                while (verified<count && __atomic_load_n(&seen[verified],__ATOMIC_ACQUIRE)) ++verified;
                if (count-verified<window || verified==count || __atomic_load_n(&bad,__ATOMIC_RELAXED) ||
                    __atomic_load_n(&stopPlayback,__ATOMIC_ACQUIRE)) break;
                if (clock_gettime_nsec_np(CLOCK_MONOTONIC)-before>=16000000000ULL) break;
                usleep(1000);
            }
            blocked+=clock_gettime_nsec_np(CLOCK_MONOTONIC)-before;
            if (count%(2*Group)==0 || count==N) printf("MP4 submitted=%u verified=%u\n",count,verified);
            if ((verified<count && count-verified>=window) || __atomic_load_n(&bad,__ATOMIC_RELAXED)) break;
        }
        if (count==N) break;
    }
    if (!dec) return 1;
    uint64_t drain=clock_gettime_nsec_np(CLOCK_MONOTONIC);
    TRY(VTDecompressionSessionFinishDelayedFrames(dec));
    uint64_t finish=clock_gettime_nsec_np(CLOCK_MONOTONIC);
    TRY(VTDecompressionSessionWaitForAsynchronousFrames(dec));
    uint64_t end=clock_gettime_nsec_np(CLOCK_MONOTONIC);
    double seconds=(end-start)/1e9;
    VTDecompressionSessionInvalidate(dec); CFRelease(dec);
    unsigned got=0;
    for(int i=0;i<N;i++) got+=seen[i];
    int ok=count==N && got==N && !bad;
    printf("MP4 submit=%.1fms backpressure=%.1fms\n",submitTime/1e6,blocked/1e6);
    if (ok) {
        uint64_t first=completed[0],last=completed[0],gap=0;
        // A frame becomes playable only once the entire prefix is ready.
        // Compute the minimum start delay for this trace at the target FPS.
        uint64_t ready=start,segmentStart=start,delay=0,longest=0;
        unsigned worst=0;
        for(unsigned i=0;i<N;++i) {
            uint64_t previous=ready;
            if (completed[i]>ready) ready=completed[i];
            if (i && ready-previous>longest) longest=ready-previous;
            uint64_t due=start+(uint64_t)i*1000000000ULL/FPS;
            if (ready>due && ready-due>delay) { delay=ready-due; worst=i+1; }
            if (W==3840 && (i+1)%240==0) {
                double duration=(ready-segmentStart)/1e9;
                printf("MP4 segment=%u-%u ready=%.3fs rate=%.1ffps max-stall=%.1fms\n",
                       i+2-240,i+1,duration,duration>0?240/duration:0,longest/1e6);
                segmentStart=ready;
                longest=0;
            }
        }
        printf("MP4 target=%u min-start-delay=%.1fms worst-frame=%u\n",FPS,delay/1e6,worst);
        for(unsigned i=1;i<N;i++) {
            if(completed[i]>completed[i-1] && completed[i]-completed[i-1]>gap)
                gap=completed[i]-completed[i-1];
            if(completed[i]<first) first=completed[i];
            if(completed[i]>last) last=completed[i];
        }
        printf("MP4 first=%.1fms last=%.1fms finish=%.1fms wait=%.1fms\n",
               (first-start)/1e6,(last-start)/1e6,(finish-drain)/1e6,(end-finish)/1e6);
        printf("MP4 through-last=%.1f fps max-gap=%.1fms\n",got*1e9/(last-start),gap/1e6);
    }
    printf("MP4 %dx%d target=%d elapsed=%.3fs checked=%.1f fps\n",W,H,FPS,seconds,got/seconds);
    printf("MP4 %s frames=%u bad=%u\n",ok?"PASS":"FAIL",got,bad);
    return !ok;
}

static int play(NSURL *url) {
    playing=YES;
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    NSWindow *window=[[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,960,540)
        styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:NO];
    window.releasedWhenClosed=NO;
    window.title=@"mac001 · 4K60 AVC · VideoToolbox";
    window.contentView.wantsLayer=YES;
    AVSampleBufferDisplayLayer *layer=[AVSampleBufferDisplayLayer layer];
    layer.frame=window.contentView.bounds;
    layer.autoresizingMask=kCALayerWidthSizable|kCALayerHeightSizable;
    layer.videoGravity=AVLayerVideoGravityResizeAspect;
    [window.contentView.layer addSublayer:layer];
    CMTimebaseRef clock=NULL;
    TRY(CMTimebaseCreateWithSourceClock(NULL,CMClockGetHostTimeClock(),&clock));
    layer.controlTimebase=clock;
    TRY(CMTimebaseSetTime(clock,kCMTimeZero));
    [window center];
    [window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    __block unsigned next=0,late=0;
    __block BOOL started=NO,failed=NO;
    __block uint64_t progress=nowNs();
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{
        @autoreleasepool { decodeResult=run(url); }
        __atomic_store_n(&decodeDone,1u,__ATOMIC_RELEASE);
    });
    NSTimer *timer=[NSTimer timerWithTimeInterval:0.002 repeats:YES block:^(NSTimer *t) {
        BOOL done=__atomic_load_n(&decodeDone,__ATOMIC_ACQUIRE);
        if (!window.visible || (done && decodeResult) || nowNs()-progress>16000000000ULL ||
            layer.status==AVQueuedSampleBufferRenderingStatusFailed) failed=YES;
        if (!failed && !started && __atomic_load_n(&seen[15],__ATOMIC_ACQUIRE)) {
            // Start only with a complete GOP pair available, even if callbacks reordered.
            unsigned n=0;
            while (n<16 && __atomic_load_n(&seen[n],__ATOMIC_ACQUIRE)) ++n;
            if (n==16) started=YES;
        }
        while (!failed && started && next<N && layer.readyForMoreMediaData &&
               __atomic_load_n(&seen[next],__ATOMIC_ACQUIRE)) {
            CVPixelBufferRef image=__atomic_exchange_n(&pending[next],NULL,__ATOMIC_ACQ_REL);
            if (!image) { failed=YES; break; }
            CMVideoFormatDescriptionRef fmt=NULL;
            CMSampleBufferRef sample=NULL;
            CMSampleTimingInfo timing={CMTimeMake(1,FPS),timestamps[next],kCMTimeInvalid};
            OSStatus err=CMVideoFormatDescriptionCreateForImageBuffer(NULL,image,&fmt);
            if (!err) err=CMSampleBufferCreateReadyWithImageBuffer(NULL,image,fmt,&timing,&sample);
            if (fmt) CFRelease(fmt);
            CVPixelBufferRelease(image);
            if (err) { fprintf(stderr,"PLAY sample error=%d\n",(int)err); failed=YES; break; }
            if (next && CMTimeCompare(CMTimebaseGetTime(clock),timestamps[next])>0) ++late;
            [layer enqueueSampleBuffer:sample];
            CFRelease(sample);
            if (!next && CMTimebaseSetRate(clock,1.0)) { failed=YES; break; }
            ++next;
            __atomic_store_n(&queued,next,__ATOMIC_RELEASE);
            progress=nowNs();
        }
        if (failed) __atomic_store_n(&stopPlayback,1u,__ATOMIC_RELEASE);
        if (done && (failed || (next==N && CMTimeCompare(CMTimebaseGetTime(clock),CMTimeMake(N,FPS))>=0))) {
            [t invalidate];
            [NSApp stop:nil];
            [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint
                modifierFlags:0 timestamp:0 windowNumber:0 context:nil subtype:0 data1:0 data2:0] atStart:NO];
        }
    }];
    [[NSRunLoop mainRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];
    [NSApp run];
    printf("PLAY queued=%u late=%u layer=%ld ready=%d failed=%d\n",next,late,(long)layer.status,
           layer.readyForDisplay,failed);
    if (layer.error) NSLog(@"PLAY %@",layer.error);
    [layer flushAndRemoveImage];
    CFRelease(clock);
    for (unsigned i=0;i<N;i++) if (pending[i]) CVPixelBufferRelease(pending[i]);
    return failed || decodeResult || next!=N;
}
#endif
int main(int argc,char **argv) {
    @autoreleasepool {
        setvbuf(stdout,NULL,_IONBF,0);
#if defined(MOVIE_UHD)
        NSString *file=@"/private/var/ngpu/bin/motion-4k-mac001.mp4";
#elif defined(MOVIE_FHD)
        NSString *file=@"/private/var/ngpu/bin/motion-1080p-mac001.mp4";
#elif defined(MOVIE_HD)
        NSString *file=@"/private/var/ngpu/bin/motion-720p-mac001.mp4";
#else
        NSString *file=@"/private/var/ngpu/bin/motion-mac001.mp4";
#endif
#if defined(MOVIE_UHD) && !defined(MAKE_MOVIE)
        if (argc==2 && !strcmp(argv[1],"--play")) return play([NSURL fileURLWithPath:file]);
#endif
        return run([NSURL fileURLWithPath:argc==2?@(argv[1]):file]);
    }
}

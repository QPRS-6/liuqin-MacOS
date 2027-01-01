#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>

typedef struct { unsigned frames,errors; } Stats;
static void output(void *ctx,void *ref,OSStatus err,VTDecodeInfoFlags flags,
                   CVImageBufferRef image,CMTime pts,CMTime duration) {
    Stats *s=ctx;
    if (err || !image) {
        if (!__atomic_fetch_add(&s->errors,1,__ATOMIC_RELAXED))
            printf("output error=%d flags=%u\n",err,flags);
    } else if (!__atomic_fetch_add(&s->frames,1,__ATOMIC_RELAXED)) {
        printf("first frame %zux%zu format=%08x\n",CVPixelBufferGetWidth(image),
               CVPixelBufferGetHeight(image),(unsigned)CVPixelBufferGetPixelFormatType(image));
    }
}
static int check(NSURL *url,BOOL requireHW) {
    printf("\nfile=%s requireHW=%d\n",url.path.UTF8String,requireHW);
    AVURLAsset *asset=[AVURLAsset URLAssetWithURL:url options:nil];
    AVAssetTrack *track=[asset tracksWithMediaType:AVMediaTypeVideo].firstObject;
    NSError *error=nil;
    AVAssetReader *reader=[[AVAssetReader alloc] initWithAsset:asset error:&error];
    if (!track || !reader) {
        NSLog(@"track=%@ reader=%@ error=%@ readable=%d playable=%d",track,reader,error,asset.readable,asset.playable);
        return 1;
    }
    AVAssetReaderTrackOutput *out=[[AVAssetReaderTrackOutput alloc] initWithTrack:track outputSettings:nil];
    if (![reader canAddOutput:out]) return 2;
    [reader addOutput:out];
    if (![reader startReading]) { NSLog(@"startReading: %@",reader.error); return 3; }
    Stats stats={0};
    VTDecompressionSessionRef session=NULL;
    VTDecompressionOutputCallbackRecord cb={output,&stats};
    unsigned sent=0;
    OSStatus result=0;
    CMSampleBufferRef sample;
    while ((sample=[out copyNextSampleBuffer])) {
        if (!CMSampleBufferGetNumSamples(sample)) { CFRelease(sample); continue; }
        if (!session) {
            CMVideoFormatDescriptionRef desc=CMSampleBufferGetFormatDescription(sample);
            CMVideoDimensions dim=CMVideoFormatDescriptionGetDimensions(desc);
            printf("track %dx%d codec=%08x playable=%d\n",dim.width,dim.height,
                   (unsigned)CMFormatDescriptionGetMediaSubType(desc),asset.playable);
            NSDictionary *spec=@{(__bridge NSString *)kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder:@(requireHW),
                (__bridge NSString *)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder:@(requireHW)};
            result=VTDecompressionSessionCreate(NULL,desc,(__bridge CFDictionaryRef)spec,NULL,&cb,&session);
            printf("create=%d\n",result);
            if (result) { CFRelease(sample); break; }
            CFTypeRef hw=NULL;
            OSStatus prop=VTSessionCopyProperty(session,kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,NULL,&hw);
            printf("hardware=%d property=%d\n",hw==kCFBooleanTrue,prop);
            if (hw) CFRelease(hw);
        }
        result=VTDecompressionSessionDecodeFrame(session,sample,0,NULL,NULL);
        CFRelease(sample);
        if (result) { printf("decode[%u]=%d\n",sent,result); break; }
        sent++;
    }
    if (session) {
        OSStatus finish=VTDecompressionSessionFinishDelayedFrames(session);
        OSStatus wait=VTDecompressionSessionWaitForAsynchronousFrames(session);
        printf("finish=%d wait=%d\n",finish,wait);
        VTDecompressionSessionInvalidate(session);
        CFRelease(session);
        if (!result) result=finish?finish:wait;
    }
    if (reader.error) NSLog(@"reader: %@",reader.error);
    printf("reader=%ld sent=%u decoded=%u errors=%u result=%d\n",(long)reader.status,sent,stats.frames,stats.errors,result);
    return result || !sent || sent!=stats.frames || stats.errors || reader.status!=AVAssetReaderStatusCompleted;
}
int main(int argc,char **argv) {
    setbuf(stdout,NULL);
    if (argc<2) { puts("check-hevc-mac001 file.mp4 ..."); return 2; }
    int status=0;
    for(int i=1;i<argc;i++) @autoreleasepool {
        NSURL *url=[NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[i]]];
        if (check(url,YES)) { status=1; check(url,NO); }
    }
    return status;
}

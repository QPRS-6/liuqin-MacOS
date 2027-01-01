#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>
#import <mach-o/dyld.h>

static void report(const char *stage, NSError *error) {
    for (int i=0;error && i<6;i++) {
        printf("%s[%d] %s %ld %s\n",stage,i,error.domain.UTF8String,(long)error.code,
               error.localizedDescription.UTF8String);
        error=error.userInfo[NSUnderlyingErrorKey];
    }
}

static void playback(NSURL *url) {
    AVPlayerItem *item=[AVPlayerItem playerItemWithURL:url];
    AVPlayer *player=[AVPlayer playerWithPlayerItem:item];
    player.muted=YES;
    player.automaticallyWaitsToMinimizeStalling=NO;
    __block NSError *failure=nil;
    id token=[[NSNotificationCenter defaultCenter]
        addObserverForName:AVPlayerItemFailedToPlayToEndTimeNotification object:item
        queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n) {
            failure=n.userInfo[AVPlayerItemFailedToPlayToEndTimeErrorKey];
        }];
    [player playImmediatelyAtRate:1];
    NSDate *stop=[NSDate dateWithTimeIntervalSinceNow:8];
    while (stop.timeIntervalSinceNow>0 && !failure && item.status!=AVPlayerItemStatusFailed &&
           player.status!=AVPlayerStatusFailed && !(CMTimeGetSeconds(item.currentTime)>=1.0)) {
        [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
    }
    printf("player=%ld item=%ld time=%.3f rate=%.1f wait=%s\n",(long)player.status,(long)item.status,
           CMTimeGetSeconds(item.currentTime),player.rate,(player.reasonForWaitingToPlay?:@"-").UTF8String);
    report("player",player.error); report("item",item.error); report("end",failure);
    for (AVPlayerItemErrorLogEvent *e in item.errorLog.events)
        printf("event %s %ld %s\n",e.errorDomain.UTF8String,(long)e.errorStatusCode,(e.errorComment?:@"-").UTF8String);
    [[NSNotificationCenter defaultCenter] removeObserver:token];
    [player pause];
    [player replaceCurrentItemWithPlayerItem:nil];
}

static void probe(NSURL *url) {
    printf("\n%s\n",url.lastPathComponent.UTF8String);
    AVURLAsset *a=[AVURLAsset URLAssetWithURL:url options:nil];
    AVAssetTrack *t=[a tracksWithMediaType:AVMediaTypeVideo].firstObject;
    printf("readable=%d playable=%d track=%d duration=%.2f\n",a.readable,a.playable,t!=nil,CMTimeGetSeconds(a.duration));
    playback(url);
    if (!t.formatDescriptions.count) return;
    CMVideoFormatDescriptionRef d=(__bridge CMVideoFormatDescriptionRef)t.formatDescriptions.firstObject;
    CMVideoCodecType codec=CMFormatDescriptionGetMediaSubType(d);
    printf("codec=%08x hwSupported=%d\n",(unsigned)codec,VTIsHardwareDecodeSupported(codec));
    for (int i=0;i<3;i++) @autoreleasepool {
        NSDictionary *attrs=i?@{(id)kCVPixelBufferPixelFormatTypeKey:@(i==1?kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange:kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange),
            (id)kCVPixelBufferIOSurfacePropertiesKey:@{}}:nil;
        VTDecompressionSessionRef session=NULL;
        OSStatus status=VTDecompressionSessionCreate(NULL,d,NULL,(__bridge CFDictionaryRef)attrs,NULL,&session);
        printf("default VT %s create=%d",i==0?"auto":i==1?"420v":"x420",status);
        if (session) {
            CFTypeRef hw=NULL;
            OSStatus prop=VTSessionCopyProperty(session,kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,NULL,&hw);
            printf(" hw=%d prop=%d",hw==kCFBooleanTrue,prop);
            if (hw) CFRelease(hw);
            VTDecompressionSessionInvalidate(session);
            CFRelease(session);
        }
        puts("");
    }
    NSError *err=nil;
    AVAssetReader *r=[[AVAssetReader alloc] initWithAsset:a error:&err];
    if (!r) { report("init",err); return; }
    AVAssetReaderTrackOutput *o=[[AVAssetReaderTrackOutput alloc] initWithTrack:t outputSettings:
        @{(id)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)}];
    if (![r canAddOutput:o]) { puts("reader cannot add output"); return; }
    [r addOutput:o];
    unsigned frames=0;
    if ([r startReading]) {
        CMSampleBufferRef b;
        while (frames<12 && (b=[o copyNextSampleBuffer])) {
            if (CMSampleBufferGetImageBuffer(b)) frames++;
            CFRelease(b);
        }
    }
    printf("reader=%ld decoded=%u\n",(long)r.status,frames);
    report("reader",r.error);
    [r cancelReading];
}

int main(int argc,char **argv) {
    @autoreleasepool {
        NSString *dir=[[[NSProcessInfo processInfo].arguments.firstObject stringByStandardizingPath] stringByDeletingLastPathComponent];
        if (!dir.length) dir=NSFileManager.defaultManager.currentDirectoryPath;
        NSString *log=[dir stringByAppendingPathComponent:@"player-result-mac001.txt"];
        FILE *f=fopen(log.fileSystemRepresentation,"w");
        if (!f) { perror("result"); return 1; }
        dup2(fileno(f),STDOUT_FILENO);
        fclose(f);
        setbuf(stdout,NULL);
        printf("OS %s\n",NSProcessInfo.processInfo.operatingSystemVersionString.UTF8String);
        NSArray *files=[NSFileManager.defaultManager contentsOfDirectoryAtPath:dir error:nil];
        for (NSString *file in [files sortedArrayUsingSelector:@selector(compare:)]) @autoreleasepool {
            if (![file hasSuffix:@"-mac001.mp4"]) continue;
            probe([NSURL fileURLWithPath:[dir stringByAppendingPathComponent:file]]);
        }
        puts("done");
    }
}

#import <Cocoa/Cocoa.h>
#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>
#include <dlfcn.h>

static void capabilities(FILE *log,const char *phase) {
    CFDictionaryRef (*copyCaps)(void)=dlsym(RTLD_DEFAULT,"VTCopyHEVCDecoderCapabilitiesDictionary");
    BOOL hw=VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC);
    NSDictionary *caps=copyCaps?CFBridgingRelease(copyCaps()):nil;
    fprintf(log,"%s HEVC hardware=%d caps=%s\n",phase,hw,(caps.description?:@"absent").UTF8String);
}
static void sessionProbe(FILE *log,AVAssetTrack *track) {
    if (!track.formatDescriptions.count) return;
    CMVideoFormatDescriptionRef d=(__bridge CMVideoFormatDescriptionRef)track.formatDescriptions.firstObject;
    VTDecompressionSessionRef session=NULL;
    OSStatus rc=VTDecompressionSessionCreate(NULL,d,NULL,NULL,NULL,&session);
    fprintf(log,"default session create=%d",rc);
    if (session) {
        CFTypeRef hw=NULL;
        OSStatus prop=VTSessionCopyProperty(session,kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,NULL,&hw);
        fprintf(log," property=%d hw=%d",prop,hw==kCFBooleanTrue);
        if (hw) CFRelease(hw);
        VTDecompressionSessionInvalidate(session);
        CFRelease(session);
    }
    fputc('\n',log);
}
static void runPlayer(NSWindow *window, NSURL *url, FILE *log, BOOL automatic,BOOL paired) {
    AVURLAsset *a=[AVURLAsset URLAssetWithURL:url options:nil];
    AVAssetTrack *t=[a tracksWithMediaType:AVMediaTypeVideo].firstObject;
    fprintf(log,"%s asset=%d track=%d decodable=%d readable=%d\n",url.lastPathComponent.UTF8String,
            a.playable,t.playable,t.decodable,a.readable);
    AVPlayerItem *item=[AVPlayerItem playerItemWithAsset:a];
    AVPlayer *player=[AVPlayer playerWithPlayerItem:item];
    AVPlayerLayer *layer=[AVPlayerLayer playerLayerWithPlayer:player];
    layer.frame=window.contentView.bounds;
    layer.autoresizingMask=kCALayerWidthSizable|kCALayerHeightSizable;
    [window.contentView.layer addSublayer:layer];
    window.title=url.lastPathComponent;
    [window makeKeyAndOrderFront:nil];
    [player playImmediatelyAtRate:1];
    NSDate *start=[NSDate date];
    BOOL shown=NO;
    while (window.visible) {
        @autoreleasepool {
            NSEvent *e=[NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.03]
                                             inMode:NSDefaultRunLoopMode dequeue:YES];
            if (e.type==NSEventTypeKeyDown && e.keyCode==53) break;
            if (e) [NSApp sendEvent:e];
            [NSApp updateWindows];
            if (layer.readyForDisplay && !shown) {
                shown=YES;
                fprintf(log,"first display %.3fs\n",-[start timeIntervalSinceNow]);
            }
            double now=CMTimeGetSeconds(item.currentTime),end=CMTimeGetSeconds(item.duration);
            if ((automatic && now>=3) || (end>0 && now>=end-0.05) ||
                item.status==AVPlayerItemStatusFailed || player.status==AVPlayerStatusFailed ||
                (!shown && -[start timeIntervalSinceNow]>10) ||
                (automatic && -[start timeIntervalSinceNow]>12)) break;
        }
    }
    fprintf(log,"item=%ld player=%ld display=%d time=%.3f error=%s\n",(long)item.status,(long)player.status,
            shown,CMTimeGetSeconds(item.currentTime),((item.error?:player.error).description?:@"-").UTF8String);
    [player pause];
    layer.player=nil;
    [layer removeFromSuperlayer];
    [player replaceCurrentItemWithPlayerItem:nil];
    if (paired) sessionProbe(log,t);
}
int main(int argc,char **argv) {
    @autoreleasepool {
        NSURL *exe=NSBundle.mainBundle.executableURL;
        NSURL *dir=exe.URLByDeletingLastPathComponent;
        BOOL paired=[exe.lastPathComponent isEqual:@"compare-mac001"];
        if (paired && argc==1) {
            NSMutableData *report=[NSMutableData data];
            for (NSString *mode in @[@"asset-first",@"caps-first"]) {
                NSTask *task=[NSTask new];
                task.executableURL=exe;
                task.arguments=@[mode];
                NSError *error=nil;
                if (![task launchAndReturnError:&error]) { NSLog(@"%@",error); return 1; }
                [task waitUntilExit];
                if (task.terminationStatus) return 1;
                NSData *part=[NSData dataWithContentsOfURL:[dir URLByAppendingPathComponent:[mode stringByAppendingString:@"-mac001.txt"]]];
                if (!part.length) return 1;
                [report appendData:part];
            }
            return [report writeToURL:[dir URLByAppendingPathComponent:@"compare-result-mac001.txt"] atomically:YES]?0:1;
        }
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [NSApp finishLaunching];
        [NSApp activateIgnoringOtherApps:YES];
        NSWindow *window=[[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,960,540)
            styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskResizable
            backing:NSBackingStoreBuffered defer:NO];
        window.releasedWhenClosed=NO;
        window.contentView.wantsLayer=YES;
        window.backgroundColor=NSColor.blackColor;
        [window center];
        NSString *mode=paired?NSProcessInfo.processInfo.arguments[1]:@"visible-result";
        if (paired && ![mode isEqual:@"asset-first"] && ![mode isEqual:@"caps-first"]) return 2;
        FILE *log=fopen([dir URLByAppendingPathComponent:[mode stringByAppendingString:@"-mac001.txt"]].fileSystemRepresentation,"w");
        if (!log) { perror("log"); return 1; }
        setbuf(log,NULL);
        fprintf(log,"mode=%s uptime=%.1f pid=%d\n",mode.UTF8String,NSProcessInfo.processInfo.systemUptime,getpid());
        if (![mode isEqual:@"asset-first"]) capabilities(log,"before");
        NSArray *files=(!paired && argc>1)?[NSProcessInfo.processInfo.arguments subarrayWithRange:NSMakeRange(1,argc-1)]:
            @[@"fast-main8-mac001.mp4",@"fast-main10-1080p-mac001.mp4",@"fast-main10-2160p-mac001.mp4",@"control-avc-mac001.mp4"];
        for (NSString *name in files) @autoreleasepool {
            NSURL *url=(!paired && argc>1)?[NSURL fileURLWithPath:name]:[dir URLByAppendingPathComponent:name];
            runPlayer(window,url,log,argc==1 || paired,paired);
            if (!window.visible) break;
        }
        capabilities(log,"after");
        fclose(log);
        NSLog(@"Report: %@",dir.path);
    }
}

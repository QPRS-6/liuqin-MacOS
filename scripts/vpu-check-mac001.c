#include <IOKit/IOKitLib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "vpu-request-mac001.h"
#include <VideoToolbox/VideoToolbox.h>
#include <errno.h>
#include <spawn.h>
#include <libproc.h>
#include <sys/wait.h>
#include <mach-o/dyld.h>
extern char **environ;

// The parent can query PROC_PIDEXITREASONBASICINFO until waitpid reaps the child.
static int monitorVT(const char *binary,char *mode) {
    char path[4096];
    uint32_t size=sizeof path;
    if (_NSGetExecutablePath(path,&size)) return 1;
    if (binary) {
        char *base=strrchr(path,'/');
        if (!base || strlcpy(base+1,binary,sizeof path-(base+1-path))>=sizeof path-(base+1-path)) return 1;
    }
    char *args[]={path,mode,NULL};
    pid_t pid;
    int rc=posix_spawn(&pid,path,NULL,NULL,args,environ);
    if (rc) { fprintf(stderr,"spawn: %s\n",strerror(rc)); return 1; }
    siginfo_t info={0};
    do rc=waitid(P_PID,pid,&info,WEXITED|WNOWAIT); while (rc<0 && errno==EINTR);
    if (rc<0) perror("waitid");
    else if (info.si_code!=CLD_EXITED) {
        struct __attribute__((packed)) { uint32_t ns; uint64_t code,flags; uint32_t size; } reason={0};
        int n=proc_pidinfo(pid,25,0,&reason,sizeof reason);
        fprintf(stderr,"VT signal=%d reason bytes=%d errno=%d namespace=%u code=%#llx flags=%#llx data=%u\n",
                info.si_status,n,n<=0?errno:0,reason.ns,reason.code,reason.flags,reason.size);
    }
    int status=0;
    while (waitpid(pid,&status,0)<0) if (errno!=EINTR) { perror("waitpid"); return 1; }
    return WIFEXITED(status)?WEXITSTATUS(status):128+WTERMSIG(status);
}

static unsigned seen, badVT, frameCount=4;
static void output(void *ctx,void *tag,OSStatus err,VTDecodeInfoFlags flags,CVImageBufferRef img,CMTime pts,CMTime duration) {
    unsigned i=(unsigned)(uintptr_t)tag;
    if (err || i>=frameCount || !img || CVPixelBufferGetWidth(img)!=320 || CVPixelBufferGetHeight(img)!=240 ||
        CVPixelBufferGetPixelFormatType(img)!=kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
        !CVPixelBufferGetIOSurface(img) || CVPixelBufferLockBaseAddress(img,kCVPixelBufferLock_ReadOnly)) {
        fprintf(stderr,"callback %u err=%d flags=%u\n",i,err,flags);
        __atomic_store_n(&badVT,1,__ATOMIC_RELAXED);
        return;
    }
    unsigned errors=CMTimeCompare(pts,CMTimeMake(i,30))!=0;
    for (unsigned plane=0;plane<2;plane++) {
        const uint8_t *p=CVPixelBufferGetBaseAddressOfPlane(img,plane);
        size_t stride=CVPixelBufferGetBytesPerRowOfPlane(img,plane);
        int expected=plane?128:64+12*(i%4);
        for (unsigned y=0;y<(plane?120:240);y++)
            for (unsigned x=0;x<320;x++)
                errors+=abs((int)p[y*stride+x]-expected)>3;
    }
    CVPixelBufferUnlockBaseAddress(img,kCVPixelBufferLock_ReadOnly);
    printf("VT frame=%u bad=%u\n",i,errors);
    if ((__atomic_fetch_or(&seen,1u<<i,__ATOMIC_RELAXED)&(1u<<i)) || errors)
        __atomic_store_n(&badVT,1,__ATOMIC_RELAXED);
}

static int vt(int standalone) {
    setvbuf(stdout,NULL,_IONBF,0);
#ifdef __arm64e__
    printf("arm64e pid=%d\n",getpid());
#else
    printf("arm64 pid=%d\n",getpid());
#endif
    const uint8_t *sets[]={request.data+4,request.data+28};
    const size_t lengths[]={20,4};
    CMVideoFormatDescriptionRef fmt=NULL;
    VTDecompressionSessionRef dec=NULL;
    VTDecompressionOutputCallbackRecord cb={output,NULL};
    const void *key=kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder;
    const void *yes=kCFBooleanTrue;
    CFDictionaryRef spec=CFDictionaryCreate(NULL,&key,&yes,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    int32_t nv12=kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    CFNumberRef format=CFNumberCreate(NULL,kCFNumberSInt32Type,&nv12);
    CFDictionaryRef surface=CFDictionaryCreate(NULL,NULL,NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    const void *keys[]={kCVPixelBufferPixelFormatTypeKey,kCVPixelBufferIOSurfacePropertiesKey};
    const void *values[]={format,surface};
    CFDictionaryRef attrs=CFDictionaryCreate(NULL,keys,values,2,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    if (standalone) {
        CVPixelBufferRef pb=NULL;
        puts("CoreVideo create NV12");
        CVReturn r=CVPixelBufferCreate(NULL,320,240,nv12,attrs,&pb);
        printf("CoreVideo create=%d\n",r);
        int ok=pb && CVPixelBufferGetIOSurface(pb)!=NULL;
        printf("CoreVideo IOSurface=%d\n",ok);
        if (pb) CVPixelBufferRelease(pb);
        CFRelease(spec); CFRelease(attrs); CFRelease(surface); CFRelease(format);
        return !ok;
    }
    OSStatus e=CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL,2,sets,lengths,4,&fmt);
    if (!e) e=VTDecompressionSessionCreate(NULL,fmt,spec,attrs,&cb,&dec);
    printf("VT create=%d\n",e);
    CFTypeRef hw=NULL;
    if (!e) e=VTSessionCopyProperty(dec,kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,NULL,&hw);
    printf("VT hardware=%d status=%d\n",hw==kCFBooleanTrue,e);
    if (!e && hw!=kCFBooleanTrue) e=-1;
    if (!e) {
        CFTypeRef pool=NULL;
        OSStatus pe=VTSessionCopyProperty(dec,kVTDecompressionPropertyKey_PixelBufferPool,NULL,&pool);
        printf("VT pool status=%d available=%d\n",pe,pool!=NULL);
        if (pool && CFGetTypeID(pool)==CVPixelBufferPoolGetTypeID()) {
            puts("VT pool type OK; allocating");
            CVPixelBufferRef warm[4]={0};
            for (unsigned i=0;i<4;i++) {
                CVReturn r=CVPixelBufferPoolCreatePixelBuffer(NULL,(CVPixelBufferPoolRef)pool,&warm[i]);
                printf("VT pool %u result=%d\n",i,r);
                printf("VT IOSurface=%d\n",warm[i] && CVPixelBufferGetIOSurface(warm[i])!=NULL);
                if (r) break;
            }
            for (unsigned i=0;i<4;i++) if (warm[i]) CVPixelBufferRelease(warm[i]);
        }
        if (pool) CFRelease(pool);
    }
    size_t offset=0;
    const unsigned mask=(1u<<frameCount)-1;
    for (unsigned i=0;!e && i<frameCount;i++) {
        unsigned k=i%4;
        if (!k) offset=0;
        size_t skip=k?0:32,n=request.length[k]-skip;
        uint8_t bytes[491];
        memcpy(bytes,request.data+offset+skip,n);
        offset+=request.length[k];
        for (size_t a=0;a<n;) {
            if (a+5>n || memcmp(bytes+a,"\0\0\0\1",4)) return 2;
            size_t b=a+4;
            while (b+4<=n && memcmp(bytes+b,"\0\0\0\1",4)) b++;
            if (b+4>n) b=n;
            uint32_t len=CFSwapInt32HostToBig((uint32_t)(b-a-4));
            memcpy(bytes+a,&len,4);
            a=b;
        }
        CMBlockBufferRef block=NULL;
        CMSampleBufferRef sample=NULL;
        CMSampleTimingInfo timing={CMTimeMake(1,30),CMTimeMake(i,30),kCMTimeInvalid};
        e=CMBlockBufferCreateWithMemoryBlock(NULL,NULL,n,NULL,NULL,0,n,0,&block);
        if (!e) e=CMBlockBufferReplaceDataBytes(bytes,block,0,n);
        if (!e) e=CMSampleBufferCreateReady(NULL,block,fmt,1,1,&timing,1,&n,&sample);
        if (!e) e=VTDecompressionSessionDecodeFrame(dec,sample,kVTDecodeFrame_EnableAsynchronousDecompression,(void *)(uintptr_t)i,NULL);
        if (e || frameCount==4) printf("VT submit %u=%d\n",i,e);
        if (sample) CFRelease(sample);
        if (block) CFRelease(block);
    }
    // Allow the asynchronous pool requests to finish before starting a drain.
    if (!e) {
        for (unsigned i=0;i<50 && __atomic_load_n(&seen,__ATOMIC_ACQUIRE)!=mask;i++) usleep(20000);
        printf("VT before drain mask=%x\n",__atomic_load_n(&seen,__ATOMIC_ACQUIRE));
        e=VTDecompressionSessionFinishDelayedFrames(dec);
        printf("VT finish=%d\n",e);
    }
    if (!e) e=VTDecompressionSessionWaitForAsynchronousFrames(dec);
    if (dec) { VTDecompressionSessionInvalidate(dec); CFRelease(dec); }
    if (fmt) CFRelease(fmt);
    if (hw) CFRelease(hw);
    CFRelease(spec); CFRelease(attrs); CFRelease(surface); CFRelease(format);
    int ok=!e && seen==mask && !badVT;
    printf("VT NV12 %s status=%d mask=%x\n",ok?"PASS":"FAIL",e,seen);
    return !ok;
}

static int decode(void) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("LiuqinVideo"));
    if (!svc) { fprintf(stderr,"LiuqinVideo not published\n"); return 1; }
    io_connect_t con = 0;
    kern_return_t rc = IOServiceOpen(svc, mach_task_self(), 0, &con);
    IOObjectRelease(svc);
    if (rc) { fprintf(stderr,"open: %#x\n",rc); return 2; }
    mach_vm_address_t addr = 0;
    mach_vm_size_t size = 0;
    {
        rc = IOConnectCallStructMethod(con,0,&request,16+sizeof(request.data),NULL,NULL);
        if (rc) { fprintf(stderr,"decode: %#x\n",rc); IOServiceClose(con); return 3; }
        for (unsigned i=0;i<750;++i) {
            usleep(20000);
            rc = IOConnectCallScalarMethod(con,1,NULL,0,NULL,NULL);
            if (rc != kIOReturnBusy) break;
        }
        if (rc) { fprintf(stderr,"worker: %#x\n",rc); IOServiceClose(con); return 4; }
    }
    rc = IOConnectMapMemory64(con,1,mach_task_self(),&addr,&size,kIOMapAnywhere|kIOMapReadOnly);
    unsigned bad = 0;
    if (!rc && size >= 4*320*360 && addr) {
        const uint8_t *p = (const uint8_t *)(uintptr_t)addr;
        for (int i=0;i<4;++i,p+=320*360) {
            for (int j=0;j<320*360;++j) {
                int diff = p[j]-(j<320*240 ? 64+12*i : 128);
                if (diff < -3 || diff > 3) ++bad;
            }
            printf("frame %d Y=%u UV=%u\n",i,p[0],p[320*240]);
        }
    } else { fprintf(stderr,"map: %#x size=%llu\n",rc,(unsigned long long)size); ++bad; }
    if (!rc) IOConnectUnmapMemory64(con,1,mach_task_self(),addr);
    IOServiceClose(con);
    printf("NV12 decode: %s bad=%u\n",bad?"FAIL":"PASS",bad);
    return bad != 0;
}

int main(int argc, char **argv) {
    if (argc==2 && !strcmp(argv[1],"stream")) return monitorVT(NULL,"stream-child");
    if (argc==2 && !strcmp(argv[1],"stream-child")) { frameCount=24; return vt(0); }
    if (argc==2 && !strcmp(argv[1],"vt")) {
        monitorVT(NULL,"cv-child");
        int rc=monitorVT(NULL,"vt-child");
        if (rc) {
            monitorVT("vpu-check-e-mac001","cv-child");
            int e=monitorVT("vpu-check-e-mac001","vt-child");
            printf("VT exit arm64=%d arm64e=%d\n",rc,e);
        }
        return rc;
    }
    if (argc==2 && !strcmp(argv[1],"vt-child")) return vt(0);
    if (argc==2 && !strcmp(argv[1],"cv-child")) return vt(1);
    int count = argc != 2 ? 0 : !strcmp(argv[1],"repeat") ? 3 : !strcmp(argv[1],"decode") ? 1 : 0;
    if (!count) { fprintf(stderr,"usage: vpu-check-mac001 decode|repeat|vt|stream\n"); return 64; }
    for (int i=0;i<count;++i) {
        printf("session %d/%d\n",i+1,count);
        int rc=decode();
        if (rc) return rc;
    }
    printf("PASS sessions=%d frames=%d\n",count,4*count);
    return 0;
}

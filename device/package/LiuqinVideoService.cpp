#include <IOKit/IOUserClient.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include "LiuqinVideoBatch.h"

extern "C" { volatile uint32_t liuqin_video_client[3]; }
#include <kern/thread.h>
extern "C" { volatile uint32_t liuqin_video_job[4]; }
extern "C" int liuqin_video_decode(const uint8_t *, size_t, uint8_t *, bool *);
extern "C" int liuqin_video_validate(const uint8_t *, size_t);
extern "C" bool liuqinVideoFits(uint32_t,bool,bool);
extern bool liuqinVTActive();
enum { Cold, Submitting, Running, Idle, Ready, Closed };
static unsigned state;
static IOLock *workLock;
static unsigned shuttingDown;
static bool shutdownNotify;
static IOReturn videoShutdown(void *,void *,natural_t message,IOService *,void *,vm_size_t) {
    if (message!=kIOMessageSystemPagingOff && message!=kIOMessageSystemWillRestart &&
        message!=kIOMessageSystemWillPowerOff) return kIOReturnSuccess;
    IOLockLock(workLock);
    __atomic_store_n(&shuttingDown,1u,__ATOMIC_RELEASE);
    IOLockWakeup(workLock,&state,false);
    IOLockUnlock(workLock);
    return kIOReturnSuccess;
}
// PAS can only authenticate once per boot. Park until work or shutdown.
// The lock covers the check-to-sleep gap; Submitting owns the state until
// either publication or rollback, including a timeout during allocation.
static void publishWork(unsigned value) {
    IOLockLock(workLock);
    __atomic_store_n(&state,value,__ATOMIC_RELEASE);
    IOLockWakeup(workLock,&state,false);
    IOLockUnlock(workLock);
}
bool liuqinVideoOnline() {
    return !__atomic_load_n(&shuttingDown,__ATOMIC_ACQUIRE) && __atomic_load_n(&state,__ATOMIC_ACQUIRE)!=Closed;
}
struct Job {
    uint8_t *data;
    size_t size;
    IOBufferMemoryDescriptor *memory;
    unsigned done;
    unsigned refs;
    int error;
};
static Job jobs[VideoJobSlots];
static Job *activeJob;
static void releaseJob(Job *j) {
    j->memory->release();
    __atomic_sub_fetch(&j->refs,1u,__ATOMIC_ACQ_REL);
}
static void finishJob(int rc,bool reusable=false) {
    Job &j = *activeJob;
    j.error = rc;
    IOFree(j.data,j.size);
    j.data=nullptr;
    IOLockLock(workLock);
    // A woken VT worker can immediately submit the next window.
    if (reusable) __atomic_store_n(&state,Idle,__ATOMIC_RELEASE);
    __atomic_store_n(&j.done,1u,__ATOMIC_RELEASE);
    IOLockWakeup(workLock,&j.done,false);
    IOLockUnlock(workLock);
    releaseJob(&j);
}
extern "C" bool liuqin_video_next(const uint8_t **data, uint8_t **pixels,int result) {
    liuqin_video_job[3] = liuqin_video_job[3]+1;
    liuqin_video_job[0] = 4;
    finishJob(result,true);
    AbsoluteTime deadline=0;
    if (!shutdownNotify) clock_interval_to_deadline(300,kSecondScale,&deadline);
    IOLockLock(workLock);
    for (;;) {
        unsigned s = __atomic_load_n(&state,__ATOMIC_ACQUIRE);
        if (s == Ready) break;
        if (s==Submitting) {
            IOLockSleep(workLock,&state,THREAD_UNINT);
            continue;
        }
        if (__atomic_load_n(&shuttingDown,__ATOMIC_ACQUIRE) ||
            (!shutdownNotify && IOLockSleepDeadline(workLock,&state,deadline,THREAD_UNINT)==THREAD_TIMED_OUT)) {
            s=Idle;
            if (__atomic_compare_exchange_n(&state,&s,Closed,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) {
                IOLockUnlock(workLock);
                return false;
            }
        } else if (shutdownNotify) IOLockSleep(workLock,&state,THREAD_UNINT);
    }
    __atomic_store_n(&state,Running,__ATOMIC_RELEASE);
    IOLockUnlock(workLock);
    liuqin_video_job[0] = 2;
    *data = activeJob->data;
    *pixels = static_cast<uint8_t *>(activeJob->memory->getBytesNoCopy());
    return true;
}
static void decodeWorker(void *, wait_result_t) {
    __atomic_store_n(&state,Running,__ATOMIC_RELEASE);
    liuqin_video_job[0] = 2;
    bool retry=false;
    int rc = liuqin_video_decode(activeJob->data,activeJob->size,static_cast<uint8_t *>(activeJob->memory->getBytesNoCopy()),&retry);
    if (retry) {
        liuqin_video_job[1]=rc;
        liuqin_video_job[0]=3;
        finishJob(rc);
        __atomic_store_n(&state,Cold,__ATOMIC_RELEASE);
        return;
    }
    if (__atomic_exchange_n(&state,Closed,__ATOMIC_ACQ_REL) != Closed) finishJob(rc);
    liuqin_video_job[1] = rc;
    liuqin_video_job[0] = 3;
}

class LiuqinVideo : public IOService {
    OSDeclareDefaultStructors(LiuqinVideo)
};
OSDefineMetaClassAndStructors(LiuqinVideo, IOService)

class LiuqinVideoUserClient : public IOUserClient {
    OSDeclareDefaultStructors(LiuqinVideoUserClient)
    Job *result = nullptr;
    bool admin = false;
public:
    bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *props) override {
        if (type || !IOUserClient::initWithTask(task, security, type, props)) return false;
        admin = clientHasPrivilege(security, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
        return true;
    }
    bool start(IOService *provider) override {
        if (!OSDynamicCast(LiuqinVideo, provider) || !IOUserClient::start(provider)) return false;
        liuqin_video_client[1] = 1;
        return true;
    }
    IOReturn clientClose() override { terminate(); return kIOReturnSuccess; }
    void free() override {
        if (result) releaseJob(result);
        IOUserClient::free();
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                            IOExternalMethodDispatch *, OSObject *, void *) override {
        if (!admin) return kIOReturnNotPrivileged;
        if (selector == 1) {
            auto *j = __atomic_load_n(&result,__ATOMIC_ACQUIRE);
            if (!j) return kIOReturnNotReady;
            if (!__atomic_load_n(&j->done,__ATOMIC_ACQUIRE)) return kIOReturnBusy;
            return j->error ? kIOReturnError : kIOReturnSuccess;
        }
        if (selector || !args || args->scalarInputCount || args->structureInputDescriptor ||
            !args->structureInput || args->structureInputSize>4096 || args->structureInputSize<16)
            return kIOReturnBadArgument;
        return submit(result,args->structureInput,args->structureInputSize,nullptr);
    }
public:
    static IOReturn submit(Job *&result,const void *input,size_t size,IOBufferMemoryDescriptor *vt) {
        unsigned prior = __atomic_load_n(&state,__ATOMIC_ACQUIRE);
        if (prior == Closed || __atomic_load_n(&shuttingDown,__ATOMIC_ACQUIRE)) return kIOReturnOffline;
        if ((prior != Cold && prior != Idle) ||
            !__atomic_compare_exchange_n(&state,&prior,Submitting,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
            return kIOReturnBusy;
        IOReturn status = kIOReturnNoMemory;
        // Submitting serializes allocation. A timed-out VT call and a closed
        // diagnostic client can both leave the worker as the last owner.
        Job *slot=nullptr;
        for (auto &j:jobs) if (!__atomic_load_n(&j.refs,__ATOMIC_ACQUIRE)) { slot=&j; break; }
        if (!slot) {
            publishWork(prior);
            return kIOReturnBusy;
        }
        slot->done=0;
        slot->error=0;
        slot->size=vt ? size : size+VideoHeader-16;
        slot->data=static_cast<uint8_t *>(IOMalloc(slot->size));
        if (!slot->data) {
            publishWork(prior);
            return kIOReturnNoMemory;
        }
        if (!vt) {
            // Preserve selector 0's four-length wire format.
            bzero(slot->data,VideoHeader);
            uint32_t count=4;
            memcpy(slot->data,&count,4);
            memcpy(slot->data+4,input,16);
            memcpy(slot->data+VideoHeader-4,&VideoSD,4);
            memcpy(slot->data+VideoHeader,static_cast<const uint8_t *>(input)+16,size-16);
            size+=VideoHeader-16;
            input=slot->data;
        }
        if (__atomic_load_n(&result,__ATOMIC_ACQUIRE)) status = kIOReturnBusy;
        else if (liuqin_video_validate(static_cast<const uint8_t *>(input), size))
            status = kIOReturnBadArgument;
        else {
            uint32_t count;
            memcpy(&count,input,4);
            uint32_t resolution;
            memcpy(&resolution,static_cast<const uint8_t *>(input)+VideoHeader-4,4);
            // The active VT owner may still hold raw planes after job completion.
            VideoBatch header;
            memcpy(&header,input,VideoHeader);
            if ((!vt && liuqinVTActive()) || !liuqinVideoFits(resolution,header.p010,header.hevc)) {
                IOFree(slot->data,slot->size);
                slot->data=nullptr;
                publishWork(prior);
                return kIOReturnUnsupported;
            }
            const unsigned required=vt?videoGroup(resolution)*(videoStorage(resolution)+1):count*videoStorage(resolution);
            const unsigned bytes = (required+16383)&~16383u;
            auto *m = vt ? vt : IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,kIODirectionOut,bytes,16384);
            if (vt) m->retain();
            if (m && m->getLength()>=bytes && m->getBytesNoCopy()) {
                auto *pixels = static_cast<uint8_t *>(m->getBytesNoCopy());
                if (!vt) bzero(pixels,bytes);
                auto *j = slot;
                j->size = size;
                if (input!=j->data) memcpy(j->data,input,j->size);
                j->memory = m;
                liuqin_video_job[0] = 1;
                liuqin_video_job[2] = 0;
                thread_t thread = nullptr;
                m->retain();
                __atomic_store_n(&j->refs,2u,__ATOMIC_RELEASE);
                activeJob=j;
                if (prior == Idle || kernel_thread_start(decodeWorker,nullptr,&thread) == KERN_SUCCESS) {
                    __atomic_store_n(&result,j,__ATOMIC_RELEASE);
                    if (prior == Idle) publishWork(Ready);
                    else thread_deallocate(thread);
                    status = kIOReturnSuccess;
                } else {
                    __atomic_store_n(&j->refs,0u,__ATOMIC_RELEASE);
                    m->release();
                    liuqin_video_job[0] = 0;
                }
            }
            if (m && status != kIOReturnSuccess) m->release();
        }
        if (status != kIOReturnSuccess) {
            IOFree(slot->data,slot->size);
            slot->data=nullptr;
            publishWork(prior);
        }
        return status;
    }
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override {
        if (type!=1 || !options || !memory) return kIOReturnBadArgument;
        auto *j = __atomic_load_n(&result,__ATOMIC_ACQUIRE);
        if (!j || !__atomic_load_n(&j->done,__ATOMIC_ACQUIRE) || j->error) return kIOReturnNotReady;
        auto *m = j->memory;
        *options = kIOMapReadOnly;
        m->retain();
        *memory = m;
        liuqin_video_client[2] = 1;
        liuqin_video_job[2] = 1;
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(LiuqinVideoUserClient, IOUserClient)

// Only export tightly packed test pixels, never the VPU arena or its padding.
int liuqinVTDecode(const void *input,size_t size,IOBufferMemoryDescriptor *output) {
    if (!output) return 22;
    Job *j=nullptr;
    auto result=LiuqinVideoUserClient::submit(j,input,size,output);
    if (result) return result;
    AbsoluteTime deadline;
    clock_interval_to_deadline(15,kSecondScale,&deadline);
    IOLockLock(workLock);
    while (!__atomic_load_n(&j->done,__ATOMIC_ACQUIRE))
        if (IOLockSleepDeadline(workLock,&j->done,deadline,THREAD_UNINT)==THREAD_TIMED_OUT) break;
    int rc=__atomic_load_n(&j->done,__ATOMIC_ACQUIRE)?j->error:60;
    IOLockUnlock(workLock);
    releaseJob(j);
    return rc;
}
extern "C" int vt_paravirt_attach(void);
extern "C" int liuqin_video_publish(void) {
    auto *service = OSTypeAlloc(LiuqinVideo);
    if (!service) return 5;
    auto *parent = IOService::getPlatform();
    bool attached = service->init() && service->attach(parent);
    if (!attached || !service->start(parent)) {
        if (attached) service->detach(parent);
        service->release();
        return 6;
    }
    workLock=IOLockAlloc();
    if (!workLock) {
        service->stop(parent);
        service->detach(parent);
        service->release();
        return 7;
    }
    shutdownNotify=registerPrioritySleepWakeInterest(videoShutdown,nullptr,nullptr)!=nullptr;
    if (!shutdownNotify)
        IOLog("liuqin video: shutdown notifier unavailable\n");
    service->setProperty("IOUserClientClass", "LiuqinVideoUserClient");
    service->registerService();
    vt_paravirt_attach();
    service->release();
    return 1;
}

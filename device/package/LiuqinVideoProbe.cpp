// SPDX-License-Identifier: BSD-2-Clause-Patent
// liuqin /reserved-memory/video_region@85700000. Validate before any PAS 9 call.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include "ArmSmmu4K.h"
#include "ArmSmmu4KContext.h"
#include "ArmSmmu4KProgram.h"
#include "ArmSmmu4KMmio.h"
#include "QcomRpmh.h"
#include "LiuqinHfi1.h"
#include "LiuqinVideoCc.h"
#include "LiuqinVideoBatch.h"
#include "LiuqinAvcFixture.h"
#include "AppsSmmuLock.h"
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/kmod.h>
#include <sys/errno.h>
extern "C" {
extern kmod_info_t g_kernel_kmod_info;
extern volatile uint32_t liuqin_video_client[3];
void videoStaticInit(void) __asm__("__GLOBAL__sub_I_LiuqinVideoService.cpp");
int liuqin_video_publish(void);
bool liuqin_video_next(const uint8_t **, uint8_t **, int result=0);
#include "QcomMdt.h"
#include "QcomScm.h"
void native_liuqin_pas_lock(void);
void native_liuqin_pas_unlock(void);
int64_t liuqin_pil_call(uint32_t, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t *);
volatile int32_t liuqin_video_pas[7];
int64_t liuqin_video_configure_cp(uint64_t *);
volatile uint32_t liuqin_video_boot[9];
volatile uint32_t liuqin_video_hfi[8];
volatile uint32_t liuqin_video_avc[9];
volatile uint32_t liuqin_video_input[6];
volatile uint32_t liuqin_video_frame[7];
volatile uint32_t liuqin_video_output[10];
volatile uint32_t liuqin_video_sequence[8];
volatile uint32_t liuqin_video_hw[9];
volatile uint32_t liuqin_video_timing[7];
volatile uint32_t liuqin_video_flow[18];
volatile uint32_t liuqin_video_setup[7];
volatile uint32_t liuqin_video_mvs[8];
volatile uint32_t liuqin_video_error[8];
volatile uint32_t liuqin_video_alloc[8];
volatile uint32_t liuqin_video_return[16];
char liuqin_video_fw_errors[4][161];
char liuqin_video_debug[1025];
char liuqin_video_sfr[161];
char liuqin_video_version[97];
extern volatile int native_gpu_addon_stage;
int sheng_fw_open(const char *, void **, uint64_t *);
int sheng_fw_read(void *, uint64_t, void *, size_t);
void sheng_fw_close(void *);
volatile int32_t liuqin_video_stats[7];
volatile uint32_t liuqin_video_clocks[4];
volatile uint32_t liuqin_video_smmu[9];
volatile uint32_t liuqin_video_domain[32];
volatile uint32_t liuqin_video_power[14];
volatile uint32_t liuqin_video_cycle[11];
volatile uint32_t liuqin_video_aux[9];
}

namespace {
constexpr uint64_t base = 0x85700000, capacity = 0x700000;
constexpr uint32_t queueBase=0x25800000, queueSize=VideoArena::queueSize;
constexpr uint32_t surfaces=VideoArena::surfaces, scratchCount=5;
VideoArena allocation;
constexpr char path[] = "/private/var/ngpu/firmware/qcom/sm8475/liuqin/vpu20_4v.mbn";

int inspect(void *file, uint64_t size, QcomMdtImage *image)
{
    uint8_t elf[20];
    if (sheng_fw_read(file, 0, elf, sizeof elf) || elf[4] != 1 ||
        elf[18] != 94 || elf[19] || qcom_mdt_parse(image, size, sheng_fw_read, file) ||
        !image->relocatable || qcom_mdt_span(image) > capacity) return EINVAL;
    const uint64_t bytes = qcom_mdt_metadata_size(image);
    if (!bytes || bytes > 65536) return EINVAL;
    for (unsigned i = 0; i < image->count; ++i) {
        const QcomMdtSegment &s = image->segment[i];
        uint64_t off = 0;
        if (s.file_offset > size || s.file_size > size - s.file_offset ||
            (s.load && qcom_mdt_place(image, i, base, capacity, &off))) return EINVAL;
    }
    uint8_t *meta = static_cast<uint8_t *>(IOMallocData(bytes));
    if (!meta) return ENOMEM;
    int rc = qcom_mdt_metadata(image, sheng_fw_read, file, meta, bytes);
    IOFreeData(meta, bytes);
    if (rc) return EIO;
    liuqin_video_stats[2] = (int32_t)bytes;
    liuqin_video_stats[3] = (int32_t)qcom_mdt_span(image);
    return 0;
}

// Compare both masked DT streams against each active SMR, without changing
// the apps SMMU. Count overlapping matches, not just exact SID matches.
int surveyStreams(volatile uint32_t *regs)
{
    AppsSmmuLock guard;
    if (!guard.ready()) return EBUSY;
    const uint32_t id0 = regs[0x20 / 4];
    liuqin_video_smmu[0] = id0;
    liuqin_video_smmu[1] = regs[0x24 / 4];
    liuqin_video_smmu[2] = regs[0x28 / 4];
    unsigned groups = id0 & 255;
    if (!groups || !(id0 & (1u << 30))) return EINVAL;
    if (groups > 128) groups = 128;
    for (unsigned i = 0; i < groups; ++i) {
        const uint32_t smr = regs[0x800 / 4 + i];
        if (!(smr >> 31)) {
            liuqin_video_smmu[3] = liuqin_video_smmu[3] + 1;
            continue;
        }
        const uint32_t mask = ((smr >> 16) & 0x7fff) | 0x400;
        for (unsigned j = 0; j < 2; ++j) {
            const unsigned sid = j ? 0x2187 : 0x2180;
            if (((smr ^ sid) & 0xffff & ~mask) != 0) continue;
            liuqin_video_smmu[4 + j] = liuqin_video_smmu[4 + j] + 1;
            liuqin_video_smmu[6 + j] = regs[0xc00 / 4 + i];
        }
    }
    return 0;
}

int inspectStreams()
{
    IODeviceMemory *mem = IODeviceMemory::withRange(0x15000000, 0x4000);
    if (!mem) return ENOMEM;
    IOMemoryMap *mapping = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
    mem->release();
    if (!mapping) return ENOMEM;
    auto *regs = reinterpret_cast<volatile uint32_t *>(mapping->getVirtualAddress());
    int rc = regs ? surveyStreams(regs) : EIO;
    mapping->release();
    return rc;
}

// TCS2 is also used by USB and audio. Keep the lock through acknowledgement.
int voteRails(volatile uint32_t *rsc)
{
    AppsSmmuLock guard;
    if (!sm8550_apps_smmu_lock || !guard.ready()) return EBUSY;
    const auto layout = qcom_rsc_layout(rsc[0]);
    constexpr unsigned tcs = 2, bit = 1u << tcs;
    const unsigned base = tcs * layout.tcs_stride;
    auto *t = rsc + 0xd00 / 4;
    auto write = [&](unsigned offset, uint32_t value) {
        t[offset / 4] = value;
        __asm__ volatile("dsb sy" ::: "memory");
    };
    if (t[(base + layout.cmd_enable) / 4] || !(t[(base + layout.status) / 4] & 1)) return EBUSY;
    const uint32_t addresses[] = {liuqin_video_domain[2], liuqin_video_domain[0], liuqin_video_domain[4]};
    const uint32_t values[] = {liuqin_video_domain[3], liuqin_video_domain[1], 0x60000001u};
    if (addresses[0] != 0x300a0 || addresses[1] != 0x30080 || addresses[2] != 0x50034 ||
        values[0] != 4 || values[1] != 4) return EINVAL;
    const bool enabled = t[0] & bit;
    if (!enabled) write(0, t[0] | bit);
    int rc = 0;
    for (unsigned i = 0; i < 3; ++i) {
        QcomRpmhWrite writes[16];
        unsigned n = qcom_rpmh_active_request(&layout, tcs, addresses+i, values+i, 1, writes, 16);
        if (!n) { rc = EINVAL; break; }
        write(layout.irq_clear, bit);
        if (t[layout.irq_status / 4] & bit) { rc = EBUSY; break; }
        for (unsigned j = 0; j < n; ++j) write(writes[j].offset, writes[j].value);
        bool done = false;
        for (unsigned wait = 0; wait < 50; ++wait) {
            IOSleep(1);
            liuqin_video_power[1] = t[layout.irq_status / 4];
            liuqin_video_power[2] = t[(base + layout.status) / 4];
            if ((liuqin_video_power[1] & bit) && (liuqin_video_power[2] & 1)) { done = true; break; }
        }
        n = qcom_rpmh_finish(&layout, tcs, writes, 16);
        for (unsigned j = 0; j < n; ++j) write(writes[j].offset, writes[j].value);
        if (!done) { rc = ETIMEDOUT; break; }
        liuqin_video_power[0] = i + 1;
    }
    if (!enabled) write(0, t[0] & ~bit);
    // Shared active votes: never issue an unowned zero vote on teardown.
    return rc;
}

int mapAction(uint64_t address, int (*action)(volatile uint32_t *))
{
    IODeviceMemory *mem = IODeviceMemory::withRange(address, 0x10000);
    if (!mem) return ENOMEM;
    IOMemoryMap *mapping = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
    mem->release();
    if (!mapping) return ENOMEM;
    auto *regs = reinterpret_cast<volatile uint32_t *>(mapping->getVirtualAddress());
    int rc = regs ? action(regs) : EIO;
    mapping->release();
    return rc;
}

void *pasFile;
QcomMdtImage *pasImage;
bool testPas();
int readVideoCc(volatile uint32_t *cc)
{
    constexpr unsigned offsets[] = {0x804c,0x809c,0x8064,0x80b0,0x8000,0x8004,0x80e4};
    for (unsigned i = 0; i < 7; ++i) {
        uint32_t value = cc[offsets[i] / 4];
        if (value == UINT32_MAX) return EIO;
        liuqin_video_power[4+i] = value;
    }
    liuqin_video::PowerReport report{};
    liuqin_video::exercise([&](unsigned off) { return cc[off / 4]; },
        [&](unsigned off, uint32_t value) {
            cc[off / 4] = value;
            __asm__ volatile("dsb sy" ::: "memory");
        }, [](unsigned us) { IODelay(us); }, report,
        liuqin_video_domain[19] ? testPas : nullptr,liuqin_video_mvs);
    liuqin_video_cycle[0] = report.stage;
    liuqin_video_cycle[1] = report.error;
    liuqin_video_cycle[2] = report.restoreError;
    for (unsigned i = 0; i < 3; ++i) {
        liuqin_video_aux[i] = report.before[i];
        liuqin_video_aux[i+3] = report.requested[i];
        liuqin_video_aux[i+6] = report.restored[i];
    }
    for (unsigned i = 0; i < 4; ++i) {
        liuqin_video_cycle[3+i] = report.on[i];
        liuqin_video_cycle[7+i] = report.off[i];
    }
    if (report.error || report.restoreError) return EIO;
    return 0;
}

static void enableBranch(volatile uint32_t &reg, bool enable)
{
    reg = (reg & ~1u) | (enable ? 1u : 0u);
    __asm__ volatile("dsb sy" ::: "memory");
}

int surveyClocks()
{
    IODeviceMemory *mem = IODeviceMemory::withRange(0x140000, 0x4000);
    if (!mem) return ENOMEM;
    IOMemoryMap *mapping = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
    mem->release();
    if (!mapping) return ENOMEM;
    auto *regs = reinterpret_cast<volatile uint32_t *>(mapping->getVirtualAddress());
    int rc = EIO;
    if (regs) {
        auto &ahb = regs[0x2004 / 4];
        auto &axi = regs[0x2018 / 4];
        const uint32_t a = ahb, x = axi;
        liuqin_video_stats[4] = a;
        liuqin_video_stats[5] = x;
        // Diagnostic vote only. Never deassert AXI reset or change HWCG.
        if (a != UINT32_MAX && !(x & 4u)) {
            if (!(a & 1)) enableBranch(ahb, true);
            IODelay(10);
            bool request = (ahb & 0x80000001u) == 1 && !(x & 1);
            if (request) enableBranch(axi, true);
            IODelay(20);
            liuqin_video_clocks[0] = ahb;
            liuqin_video_clocks[1] = axi;
            liuqin_video_power[11] = ((ahb & 0x80000001u) == 1 && (axi & 0x80000001u) == 1)
                ? mapAction(0xaaf0000, readVideoCc) : EIO;
            if (!liuqin_video_cycle[2]) {
                if (request) enableBranch(axi, false);
                if (!(a & 1)) enableBranch(ahb, false);
            }
            IODelay(20);
            liuqin_video_clocks[2] = ahb;
            liuqin_video_clocks[3] = axi;
            if (!(((ahb ^ a) | (axi ^ x)) & 1)) rc = 0;
        }
    }
    mapping->release();
    return rc;
}

int readRails()
{
    constexpr unsigned bytes = 0x20000;
    IODeviceMemory *mem = IODeviceMemory::withRange(0x80860000, bytes);
    if (!mem) return ENOMEM;
    IOMemoryMap *mapping = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
    mem->release();
    if (!mapping) return ENOMEM;
    auto *regs = reinterpret_cast<volatile uint32_t *>(mapping->getVirtualAddress());
    auto *db = static_cast<uint8_t *>(IOMallocData(bytes));
    int rc = ENOMEM;
    if (regs && db) {
        for (unsigned i = 0; i < bytes / 4; ++i) reinterpret_cast<uint32_t *>(db)[i] = regs[i];
        const char *names[] = {"mmcx.lvl", "mxc.lvl", "MM1"};
        rc = 0;
        for (unsigned i = 0; i < 3; ++i) {
            QcomRpmhResource resource{};
            uint32_t level = 0;
            if (qcom_cmd_db_find(db, bytes, names[i], &resource) ||
                (i < 2 && qcom_rpmh_level_index(&resource, 256, &level))) {
                rc |= 1 << i;
                continue;
            }
            liuqin_video_domain[i * 2] = resource.address;
            liuqin_video_domain[i * 2 + 1] = level;
        }
    }
    if (db) IOFreeData(db, bytes);
    mapping->release();
    return rc;
}

// Local ownership until the context image is validated. Keep the mapped pages
// wired for the lifetime of the translation, including uncertain rollback.
struct DmaBuffer {
    IOBufferMemoryDescriptor *mem = nullptr;
    bool wired = false;
    bool allocate(unsigned bytes, bool contiguous)
    {
        IOOptionBits flags = (IOOptionBits)kIODirectionInOut;
        if (contiguous) flags |= (IOOptionBits)kIOMemoryPhysicallyContiguous;
        mem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, flags, bytes, 0xfffffc000ull);
        wired = mem && mem->prepare() == kIOReturnSuccess;
        return wired && mem->getBytesNoCopy();
    }
    ~DmaBuffer()
    {
        if (wired) mem->complete();
        if (mem) mem->release();
    }
};

IOBufferMemoryDescriptor *gQueueData, *gTableMemory;
IOBufferMemoryDescriptor *reservedTables;
unsigned clientCount=4;
uint32_t clientResolution=VideoSD;
uint8_t *jobPixels;
const uint8_t *clientFrames[VideoFrames];
uint32_t clientLengths[VideoFrames];
ArmSmmu4KConfig gTableConfig;
ArmSmmu4KResult gTableResult;

int prepareQueues()
{
    using namespace liuqin_hfi1;
    constexpr uint32_t start = queueBase, page = 0x4000;
    const unsigned bytes=allocation.mappedBytes,poolBytes=allocation.poolBytes;
    static_assert(regionBytes + 4096 <= queueSize);
    if (bytes<queueSize || bytes>VideoArena::maxBytes || bytes%page) return EINVAL;
    if (liuqin_video_smmu[8] || liuqin_video_smmu[4] || liuqin_video_smmu[5] ||
        liuqin_video_smmu[3] < 2 || (liuqin_video_smmu[2] & 0x10f0) != 0x1010) return EBUSY;
    uint64_t mark=mach_absolute_time();
    auto phase=[&](unsigned i) {
        uint64_t now=mach_absolute_time(), ns=0;
        absolutetime_to_nanoseconds(now-mark,&ns);
        liuqin_video_setup[i]=uint32_t(ns/1000);
        mark=now;
    };
    DmaBuffer data, pool;
    liuqin_video_setup[5]=bytes;
    liuqin_video_setup[6]=1;
    if (reservedTables && reservedTables->getLength()>=poolBytes) {
        pool.mem=reservedTables;
        pool.wired=true;
        reservedTables=nullptr;
    } else if (!pool.allocate(poolBytes,true)) return ENOMEM;
    liuqin_video_setup[6]=2;
    if (!data.allocate(bytes,false)) {
        reservedTables=pool.mem;
        pool.mem=nullptr;
        pool.wired=false;
        return ENOMEM;
    }
    liuqin_video_setup[6]=3;
    phase(0);
    IOByteCount span = 0;
    const uint64_t pa = pool.mem->getPhysicalSegment(0, &span, kIOMemoryMapperNone);
    if (!pa || span < poolBytes) return EFAULT;
    auto *cpu = static_cast<uint8_t *>(data.mem->getBytesNoCopy());
    bzero(cpu, bytes);
    phase(1);
    Transport transport{};
    if (!transport.prepare(cpu, queueSize, start)) return EINVAL;
    *reinterpret_cast<uint32_t *>(cpu + regionBytes) = 4096; // SFR
    auto *ranges = IONewData(ArmSmmu4KRange, bytes / page);
    if (!ranges) return ENOMEM;
    // Feed the builder physical runs, not one range per kernel page.
    // IOVAs are consecutive and all pages have identical DMA attributes.
    unsigned count = 0, offset = 0;
    while (offset < bytes) {
        span=0;
        uint64_t addr = data.mem->getPhysicalSegment(offset, &span, kIOMemoryMapperNone);
        if (!addr || span < page || (addr & 4095)) break;
        const unsigned run=unsigned(span>bytes-offset ? bytes-offset : span)&~(page-1);
        if (count && ranges[count-1].physical+ranges[count-1].bytes==addr)
            ranges[count-1].bytes+=run;
        else
            ranges[count++] = {start + offset, addr, run, ArmSmmu4KRead | ArmSmmu4KWrite, 1, 3};
        offset+=run;
    }
    phase(2);
    ArmSmmu4KConfig config{32, 36, pa, bytes / 4096};
    ArmSmmu4KResult result{};
    auto *tables = static_cast<uint64_t *>(pool.mem->getBytesNoCopy());
    auto status = offset == bytes ? ArmSmmu4KBuild(&config, ranges, count, tables, poolBytes / 4096, &result)
                                        : ArmSmmu4KBadRange;
    phase(3);
    IODeleteData(ranges, ArmSmmu4KRange, bytes / page);
    liuqin_video_domain[7] = count;
    liuqin_video_domain[8] = result.table_pages;
    liuqin_video_domain[9] = result.leaf_pages;
    liuqin_video_domain[10] = status;
    if (status != ArmSmmu4KSuccess || result.leaf_pages != bytes / 4096) return EINVAL;
    ArmSmmu4KContextConfig ctx{};
    ctx.lower = &config;
    ctx.lower_tables = &result;
    ctx.id0 = liuqin_video_smmu[0];
    ctx.id2 = liuqin_video_smmu[2];
    ctx.asid = 0x2180;
    ctx.coherent_walk = 1;
    ArmSmmu4KContextImage image{};
    auto encoded = ArmSmmu4KEncodeContext(&ctx, &image);
    liuqin_video_power[12] = encoded;
    liuqin_video_power[13] = image.tcr;
    if (encoded != ArmSmmu4KSuccess) return EINVAL;
    gTableConfig = config;
    gTableResult = result;
    gQueueData = data.mem;
    gTableMemory = pool.mem;
    liuqin_video_setup[6]=4;
    data.wired = pool.wired = false;
    data.mem = pool.mem = nullptr;
    return 0;
}

void cleanTableMemory(const void *p, size_t n)
{
    uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~uintptr_t(63), e = reinterpret_cast<uintptr_t>(p) + n;
    for (; a < e; a += 64) __asm__ volatile("dc civac,%0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

int stageSegments()
{
    auto *dev = IODeviceMemory::withRange(base, capacity);
    if (!dev) return ENOMEM;
    auto *map = dev->map(kIOMapAnywhere | kIOMapWriteCombineCache);
    dev->release();
    if (!map) return ENOMEM;
    auto *dst = reinterpret_cast<uint8_t *>(map->getVirtualAddress());
    constexpr size_t chunk = 65536;
    auto *buf = static_cast<uint8_t *>(IOMallocData(chunk));
    int rc = dst && buf ? 0 : ENOMEM;
    for (unsigned i = 0; !rc && i < pasImage->count; ++i) {
        const auto &s = pasImage->segment[i];
        if (!s.load) continue;
        uint64_t off = 0;
        if (s.file_size > s.memory_size || qcom_mdt_place(pasImage, i, base, capacity, &off)) {
            rc = EINVAL;
            break;
        }
        for (size_t pos = 0; pos < s.file_size;) {
            size_t n = s.file_size - pos;
            if (n > chunk) n = chunk;
            if (sheng_fw_read(pasFile, s.file_offset + pos, buf, n)) { rc = EIO; break; }
            memcpy(dst + off + pos, buf, n);
            pos += n;
        }
        if (!rc) bzero(dst + off + s.file_size, s.memory_size - s.file_size);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    if (buf) IOFreeData(buf, chunk);
    map->release();
    return rc;
}

// scripts/video-mac001.m -DMAC001_AVC_FIXTURE: 320x240 grey, Y=32.
// Annex B SPS/PPS and both IDR slices; no AVCC length fields.
static const char avcFrame[] =
    "\x00\x00\x00\x01\x27\x64\x00\x0d\xac\x52\x30\x50\x7e\xc0\x5a\x81"
    "\x01\x01\x18\x56\xbd\xef\x80\x80\x00\x00\x00\x01\x28\xfe\x09\x8b"
    "\x00\x00\x00\x01\x25\xb8\x20\x20\xbf\xf0\x84\x35\x75\x7f\x81\xe2"
    "\x6a\x4d\x34\xd4\xdd\xac\x9c\x81\x1e\x48\x04\x7f\xe3\xcb\x14\x82"
    "\xc0\x00\x03\x1d\x81\xd5\xa6\x7e\xba\x9a\x96\x65\x88\x01\x40\xe0"
    "\x00\x02\xf8\x29\x7f\xae\x31\xe4\x00\x00\x00\x01\x25\x01\x2e\xe0"
    "\x80\x82\xff\xf0\x84\x35\x75\x7f\x81\xe2\x6a\x4d\x34\xd4\xdd\xac"
    "\x9c\x81\x1e\x48\x04\x7f\xe6\x7b\x15\xef\xe3\xae\x79\x76\xd0\xcc"
    "\xc2\x06\x01\x34\x44\xb1\xf2\x1f\x65\xfb\xa1\x06\x67\x00\x00\x03"
    "\x00\xc4\xf0\x05\xd5\x76\x92\x62\x58";
static_assert(sizeof(avcFrame)-1 <= videoBudget(VideoSD));

const uint8_t *jobData;
void bindWindow(const VideoBatch &b) {
    clientCount=b.count;
    clientResolution=b.resolution;
    size_t offset=VideoHeader;
    for (unsigned i=0;i<b.count;++i) {
        clientFrames[i]=jobData+offset;
        clientLengths[i]=b.lengths[i];
        offset+=b.lengths[i];
    }
}
// A VT window is a host ownership boundary, not a firmware session.
int queryFirmware(volatile uint32_t *cs, volatile uint32_t *wrapper, unsigned sid,bool &advanced,bool &rejected)
{
    using namespace liuqin_hfi1; // shared queue layout only
    constexpr uint32_t initType = 0x01000001, versionType = 0x03000001;
    // SM8450: ARCH_LX, UBWC channels, MAL, HBB, swizzles, spreading.
    constexpr uint32_t values[] = {1, 8, 32, 16, 0, 1, 1, 1};
    uint32_t cmd[96] = {320, 0, 0, 0, 0, 0, 0, 8};
    for (unsigned i = 0; i < 8; ++i) {
        auto *p = cmd + 8 + 9*i;
        p[0] = 36;
        p[1] = i ? 0x03000002 + i : initType;
        p[2] = i ? 0 : 7;
        p[3] = 1;
        p[5] = i;
        p[8] = values[i];
    }
    const uint32_t version[] = {64,0,1,0,0,0,0,1, 32,versionType,11,0,0,8,0,0};
    memcpy(cmd+80, version, sizeof(version));
    auto *h = liuqin_video_hfi;
    auto *t = static_cast<QueueTable *>(gQueueData->getBytesNoCopy());
    auto *ring = reinterpret_cast<uint32_t *>(t + 1);
    const RingView msg{ring + queueWords};
    volatile QueueHeader &tx = t->q[0], &rx = t->q[1];
    cleanTableMemory(t, sizeof(*t));
    if (sid == 1 && (tx.write || tx.read || rx.read)) return EBUSY;
    if (tx.write != tx.read || tx.write >= queueWords || rx.read >= queueWords)
        return EBUSY;
    constexpr uint32_t openType = 0x01000003, closeType = 0x01000004;
    const uint32_t idBase = (sid-1)*256;
    // OPEN is a system command. The two session properties have no ack.
    VideoBatch window;
    memcpy(&window,jobData,VideoHeader);
    const bool hevc=window.hevc!=0;
    const uint32_t avc[] = {
        104,0,2,0,0,0,0,2, 36,0x0300000a,0,9,0,9,0,0,0, // debug queue
        36,0x0300000b,0,9,0,10,0,0,11, // include VFW_E diagnostics on START failure
        68,0,idBase+3,0,0,0,0,1,   36,openType,3,1,0,idBase+11,0,0,sid,
        68,sid,idBase+4,0,0,0,0,1, 36,0x03000100,0,9,0,idBase+12,0,0,hevc?3u:1u,
        68,sid,idBase+5,0,0,0,0,1, 36,0x03000168,0,1,1,idBase+13,0,0,0, // no default header
    };
    auto *a = liuqin_video_avc;
    auto *input = liuqin_video_input;
    auto *frame = liuqin_video_frame;
    auto *out = liuqin_video_output;
    auto *seq = liuqin_video_sequence;
    const bool p010=window.p010!=0;
    const auto layoutInfo=VideoArena::layout(clientResolution,p010,hevc);
    const unsigned rawCount=VideoArena::rawCount(clientResolution,p010);
    const unsigned scratchSize=layoutInfo.scratchSize;
    const unsigned streamOffset=layoutInfo.streamOffset,dpbOffset=layoutInfo.dpbOffset;
    const unsigned rawOffset=layoutInfo.rawOffset,surfaceBytes=layoutInfo.surfaceBytes;
    const unsigned binBytes=layoutInfo.binBytes,binSpan=layoutInfo.binSpan,comvSpan=layoutInfo.comvSpan;
    if (!layoutInfo.mappedBytes || layoutInfo.mappedBytes>allocation.mappedBytes) return EINVAL;
    // Index zero is codec configuration; frame indices start at one.
    // Keep offsets stable through DRAIN so returned DMA addresses can be checked.
    VideoWindow plan{};
    auto &inputOffsets=plan.offsets;
    if (window.continued || !plan.plan(window,dpbOffset-streamOffset)) return EINVAL;
    auto *flow=liuqin_video_flow;
    flow[0]=sid;
    flow[1]=1;
    flow[2]=inputOffsets[clientCount+1];
    flow[3]=dpbOffset-streamOffset;
    flow[4]=0;
    flow[5]=0;
    flow[6]=window.decodeOrder;
    for (unsigned i=7;i<14;++i) flow[i]=0;
    flow[14]=hevc?3:1;
    flow[15]=p010?10:8;
    flow[16]=0;
    flow[17]=0;
    unsigned missing=0;
    bool drained=false;
    // Gen2 DRAIN acknowledgement pauses bitstream input. LAST is a separate
    // raw-port completion, possibly reported as an HFI info packet.
    bool drainAck=false, drainLast=false;
    liuqin_video_alloc[0]=binBytes;
    liuqin_video_alloc[1]=comvSpan;
    liuqin_video_alloc[2]=scratchSize;
    liuqin_video_alloc[3]=surfaceBytes;
    liuqin_video_alloc[4]=allocation.mappedBytes;
    liuqin_video_alloc[6]=layoutInfo.dpbBytes;
    liuqin_video_alloc[7]=layoutInfo.mappedBytes;
    unsigned mask=(1u<<clientCount)-1;
    unsigned recycled=0;
    // Keep nine firmware slot IDs. A returned UHD slot can be bound to a
    // fresh backing surface, never to pixels still held for VT delivery.
    unsigned backing[surfaces];
    auto *ret=liuqin_video_return;
    for (unsigned i=0;i<16;++i) ret[i]=0;
    ret[12]=queueBase+rawOffset;
    ret[13]=surfaceBytes;
    for (unsigned i=0;i<surfaces;++i) backing[i]=i;
    unsigned available=plan.freeSurfaces(rawCount,backing,surfaces);
    // Initial defaults, replaced by the bitstream port settings notification.
    const uint32_t avcPsc[] = {1,0x03000103,0x03000105,0x0300010f,0x03000120,
                             0x03000124,0x03000128,0x03000107,0x03000108,0x03000155};
    const uint32_t hevcPsc[]={1,0x03000103,0x03000105,0x0300010f,0x03000124,
                             0x03000107,0x03000108,0x03000109,0x03000155};
    const auto *psc=hevc?hevcPsc:avcPsc;
    const unsigned propertyCount=hevc?8:9;
    const unsigned width=clientResolution>>16,height=clientResolution&65535;
    const unsigned stride=VideoArena::stride(clientResolution,p010),scanlines=(height+31)&~31u;
    const unsigned pixels=videoPixels(clientResolution);
    // A decode-order AVC client can serialize each input behind its output.
    // Try single-stage processing for these streams through FHD; retain the
    // throughput path for multi-picture starts, UHD and HEVC.
    const bool lowDelay=window.stream && window.decodeOrder && !hevc &&
                        clientCount==1 && !videoLarge(clientResolution);
    const uint32_t decodeStage=lowDelay || videoArea(clientResolution)<videoArea(VideoHD) ? 1 : 2;
    // Gen2 SetPipe uses the platform VPP count. vpu20_4v rejects zero.
    const uint32_t pipeCount=videoArea(clientResolution)>=videoArea(VideoFHD) ? 4 : 0;
    uint32_t settings[9][2] = {{clientResolution},{0,0},{0x80008},{1},{4},{0},{4},{18},{0}};
    if (hevc) {
        settings[3][0]=layoutInfo.comvCount;
        settings[2][0]=p010?0xa000a:0x80008;
        settings[4][0]=p010?2:0;
        settings[5][0]=11;
        settings[6][0]=1;
        settings[7][0]=0;
    }
    constexpr uint32_t startType = 0x01000005, stopType = 0x01000006;
    unsigned txBase=tx.write;
    if (txBase>=queueWords || tx.read!=txBase) return EINVAL;
    unsigned submitted = 0;
    bool overflow=false;
    auto submit = [&](const uint32_t *data, unsigned words, bool publish) {
        // The ring is empty at OPEN. Preserve the old per-session budget.
        if (overflow || words>4096-submitted) { overflow=true; return; }
        ringFragments((txBase+submitted)%queueWords,words,[&](unsigned at,unsigned src,unsigned len) {
            memcpy(ring+at,data+src,len*4);
            cleanTableMemory(ring+at,len*4);
        });
        submitted += words;
        if (!publish) return;
        cleanTableMemory(t, sizeof(*t));
        tx.write = (txBase+submitted)%queueWords;
        cleanTableMemory(&t->q[0], sizeof(QueueHeader));
        cs[0x150 / 4] = 1;
        __asm__ volatile("dsb sy" ::: "memory");
    };
    // One Gen2 header per command, sequential IDs after DEC_DEFAULT_HEADER.
    unsigned headerId = idBase+6;
    auto command = [&](uint32_t type, uint32_t flags, uint32_t format, unsigned port,
                       const uint32_t *payload, unsigned words) {
        uint32_t packet[32] = {64+words*4,sid,headerId,0,0,0,0,1,
                               32+words*4,type,flags,format,port,headerId+8,0,0};
        ++headerId;
        if (words) memcpy(packet+16, payload, words*4);
        submit(packet, 16+words, type == startType || type == stopType || type == closeType || type == 0x01000007 ||
               (type == 0x01000009 && words == 16 && payload[0] == 1 && payload[1] == 1));
    };
    // SM8475 vpu20_4v: RESPONSE_REQUIRED | INTR_REQUIRED, no payload.
    // See yudi 6d00bfc scripts/yudi_patches/video_venus.py (msm_vdec).
    auto drainInput = [&]() {
        drainAck=drainLast=false;
        drained=true;
        command(0x01000007,3,0,1,nullptr,0);
        flow[9]=flow[9]+1;
    };
    unsigned pos = rx.read;
    if (pos>=queueWords) return EIO;
    if (sid == 1) {
        submit(cmd, 96, true);
        h[0] = 1;
    } else {
        a[0] = 1;
        submit(avc+26, 51, true); // already running; no SYS_INIT or debug config
    }
    auto captureDebug = [&]() {
        IOSleep(10);
        auto *sfr=reinterpret_cast<const uint8_t *>(t)+regionBytes;
        cleanTableMemory(sfr,4096);
        unsigned used=0;
        while (used<sizeof(liuqin_video_sfr)-1 && sfr[4+used]) {
            uint8_t c=sfr[4+used];
            liuqin_video_sfr[used++]=c>=32 && c<127 ? c : ' ';
        }
        liuqin_video_sfr[used]=0;
        cleanTableMemory(t, sizeof(*t));
        const unsigned words = static_cast<volatile QueueTable *>(t)->q[2].write;
        liuqin_video_error[7] = words;
        if (!words || words >= queueWords) return;
        // The most useful line can precede a long dump of the buffer sizes.
        auto *debug=ring+2*queueWords;
        cleanTableMemory(debug,words*4);
        unsigned lines=0;
        for (unsigned p=0;p+4<=words;) {
            unsigned len=debug[p];
            if (len<16 || (len&3) || len/4>words-p) break;
            const auto *record=reinterpret_cast<const uint8_t *>(debug+p);
            unsigned start=16;
            while (start+6<=len && record[start]!='<') ++start;
            const auto *text=record+start;
            if (start+6<=len && (!memcmp(text,"<VFW_E",6) || !memcmp(text,"<VFW_F",6))) {
                auto *line=liuqin_video_fw_errors[lines++%4];
                unsigned j=0;
                while (j<len-start && j<160 && text[j]) {
                    line[j]=text[j]>=32 && text[j]<127 ? text[j] : ' ';
                    ++j;
                }
                line[j]=0;
            }
            p+=len/4;
        }
        const unsigned nbytes = words > 256 ? 1024 : words*4;
        auto *tail = reinterpret_cast<uint8_t *>(ring + 2*queueWords + words) - nbytes;
        cleanTableMemory(tail, nbytes);
        for (unsigned j = 0; j < nbytes; ++j)
            liuqin_video_debug[j] = tail[j] >= 32 && tail[j] < 127 ? tail[j] : ' ';
        liuqin_video_debug[nbytes] = 0;
    };
    // Keep the overall deadline below the VT worker's 15 s wait. Only
    // completed pictures refresh the stall timer, not unrelated HFI traffic.
    auto *timing=liuqin_video_timing;
    timing[0]=sid;
    for (unsigned i=1;i<7;++i) timing[i]=0;
    timing[6]=pipeCount;
    uint64_t cacheTicks=0;
    uint64_t began=mach_absolute_time();
    uint32_t lastFrameMs=0;
    uint64_t finePollTicks=0;
    nanoseconds_to_absolutetime(350000,&finePollTicks);
    bool predict=false;
    unsigned expectedMs=0;
    for (;;) {
        if (overflow) { ret[0]=5; return EIO; }
        // Only tighten polling near the previous single-picture completion.
        // Back off on stalls and keep startup / drain on the normal cadence.
        if (predict && timing[3]+2>=expectedMs && timing[3]<=expectedMs+1) {
            if (assert_wait_deadline((event_t)&finePollTicks,THREAD_UNINT,
                                     mach_absolute_time()+finePollTicks)==THREAD_WAITING)
                thread_block(THREAD_CONTINUE_NULL);
        } else IOSleep(1);
        uint64_t ns=0;
        absolutetime_to_nanoseconds(mach_absolute_time()-began,&ns);
        const uint32_t ms=uint32_t(ns/1000000);
        timing[3]=ms;
        timing[4]=ms-lastFrameMs;
        if (ms>=12000 || ms-lastFrameMs>=4000) break;
        cleanTableMemory(t, sizeof(*t));
        const unsigned write = rx.write;
        if (write>=queueWords) { ret[0]=6; return EIO; }
        const unsigned end = write<pos ? write+queueWords : write;
        auto *log = a[0] ? a : h;
        log[2] = tx.read;
        log[3] = write;
        if (log[2]>=queueWords || (log[2]+queueWords-txBase)%queueWords > submitted) { ret[0]=7; return EIO; }
        auto *hw = liuqin_video_hw;
        uint32_t irq = wrapper[0x0c/4];
        hw[3] = hw[3] | irq;
        if (irq & 8) { captureDebug(); return EIO; } // A2H watchdog
        if ((irq & 4) || end != pos) {
            cs[0x1c/4] = 1; // A2HSOFTINTCLR, polled until IRQ attachment
            __asm__ volatile("dsb sy" ::: "memory");
            hw[4] = hw[4]+1;
        }
        if (end == pos) {
            // With display reordering the last pictures may be held for
            // lookahead. Only ask for a drain when forward progress stops.
            if (out[0]==2 && !drained && seq[0]<clientCount && ms-lastFrameMs>=80) {
                drainInput();
                flow[4]=flow[4]+1;
            }
            if (out[0]!=2 || !plan.ready(clientCount)) continue;
        }
        ringFragments(pos,end-pos,[&](unsigned at,unsigned,unsigned len) {
            cleanTableMemory(ring+queueWords+at,len*4);
        });
        while (pos < end) {
            if (end - pos < 8) return EINVAL;
            const uint32_t bytes = msg[pos], count = msg[pos+7];
            const unsigned session = msg[pos+1];
            if ((session && (!a[0] || session != sid)) || (bytes & 3) || bytes < 64 || bytes/4 > end-pos ||
                !count || count > (bytes-32)/32) return EINVAL;
            const unsigned limit = pos + bytes/4;
            pos += 8;
            for (unsigned n = 0; n < count; ++n) {
                if (limit-pos < 8) return EINVAL;
                const uint32_t size = msg[pos], type = msg[pos+1], flags = msg[pos+2];
                if ((size & 3) || size < 32 || size/4 > limit-pos) return EINVAL;
                log[4] = type;
                log[5] = flags;
                if (a[0]) a[8] = session;
                if (drained && session==sid) {
                    if (type==0x01000007) {
                        if (!(flags&1)) { captureDebug(); return EIO; }
                        if (!drainAck) flow[10]=flow[10]+1;
                        drainAck=true;
                    }
                    if (type==0x06000006 && !drainLast) {
                        flow[11]=flow[11]+1;
                        drainLast=true;
                    }
                }
                if (session==sid && type==0x01000008 && msg[pos+4]==1 && (flags&1))
                    flow[13]=flow[13]+1;
                if (input[0] && input[0] < 3) {
                    input[3] = type;
                    input[4] = flags;
                    input[5] = msg[pos+5];
                }
                if ((flags & 12) || (type >> 24) == 5 || (type >> 24) == 4) {
                    // A flagged START may precede the actual error packet.
                    // Walk validated packets in this RX snapshot only.
                    for (unsigned header=limit-bytes/4;header+16<=end;) {
                        unsigned length=msg[header];
                        if (length<64 || (length&3) || length/4>end-header) break;
                        unsigned next=header+length/4;
                        for (unsigned p=header+8;p+8<=next;) {
                            unsigned len=msg[p],kind=msg[p+1];
                            if (len<32 || (len&3) || len/4>next-p) break;
                            if ((kind>>24)==4 || (kind>>24)==5) liuqin_video_alloc[5]=kind;
                            p+=len/4;
                        }
                        header=next;
                    }
                    auto *e = liuqin_video_error;
                    e[0] = size;
                    e[1] = msg[pos+3];
                    e[2] = msg[pos+4];
                    for (unsigned j = 0; j < 4 && j+8 < size/4; ++j)
                        e[3+j] = msg[pos+8+j];
                    // Snapshot the tail of the debug ring, never follow firmware pointers.
                    captureDebug();
                    return EIO;
                }
                if (session == sid && frame[0] && msg[pos+4] == 1) {
                    for (unsigned j = 0; j < propertyCount; ++j) {
                        if (type != psc[j+1]) continue;
                        if (size < (j == 1 ? 40u : 36u)) return EINVAL;
                        settings[j][0] = msg[pos+8];
                        if (j == 1) settings[j][1] = msg[pos+9];
                    }
                    if (type == 0x0100000c) frame[1] = 1; // SETTINGS_CHANGE
                    if (type == 0x0300010f && size >= 36) flow[16]=msg[pos+8];
                    if (type == 0x03000103 && size >= 36) frame[2] = msg[pos+8];
                    if (type == 0x03000124 && size >= 36) frame[3] = msg[pos+8];
                    if (type == 0x01000009 && size >= 96 && msg[pos+8] == 1 && !msg[pos+11]) {
                        const unsigned idx = msg[pos+9];
                        if (idx > clientCount || msg[pos+10] != queueBase + streamOffset + inputOffsets[idx]) {
                            ret[0]=1;
                            for (unsigned j=0;j<11;++j) ret[1+j]=msg[pos+8+j];
                            return EIO;
                        }
                        plan.returned|=1u<<idx;
                        frame[4] = frame[4] | (1u << idx);
                        frame[5] = msg[pos+15];
                        frame[6] = msg[pos+18];
                    }
                }
                if (session == sid && msg[pos+4] == 2 && type == 0x01000009 &&
                    size >= 96 && msg[pos+8] == 2) {
                    const unsigned bytesOut=msg[pos+15], offset=msg[pos+14];
                    for (unsigned j=0;j<11;++j) ret[1+j]=msg[pos+8+j];
                    const uint64_t address=(uint64_t(msg[pos+11])<<32)|msg[pos+10];
                    const unsigned idx=videoRawSlot(address,queueBase+rawOffset,surfaceBytes,
                                                    backing,surfaces,rawCount,missing);
                    ret[14]=idx;
                    ret[15]=stride*scanlines*3/2;
                    if (drained && !drainLast && (msg[pos+18]&0x10000000u)) {
                        flow[11]=flow[11]+1;
                        drainLast=true;
                    }
                    if (idx>=surfaces || msg[pos+12]) { ret[0]=2; return EIO; }
                    if (!videoRawExtent(surfaceBytes,offset,bytesOut,stride*scanlines*3/2,p010)) {
                        ret[0]=3; return EIO;
                    }
                    out[3] = out[3] | (1u<<idx);
                    missing|=1u<<idx;
                    if (bytesOut) {
                        const unsigned index = seq[0];
                        out[4] = bytesOut;
                        if (index>=clientCount || !jobPixels) { ret[0]=4; return EIO; }
                        out[5] = idx;
                        const auto *base = reinterpret_cast<const uint8_t *>(t)+rawOffset+backing[idx]*surfaceBytes;
                        const auto *raw=base+offset;
                        const uint64_t cacheStart=mach_absolute_time();
                        cleanTableMemory(base, surfaceBytes);
                        cacheTicks+=mach_absolute_time()-cacheStart;
                        uint64_t cacheNs=0;
                        absolutetime_to_nanoseconds(cacheTicks,&cacheNs);
                        timing[5]=uint32_t(cacheNs/1000);
                        // Borrowed pages are not requeued. The arena remains wired
                        // after CLOSE; publish CPU views only upon job success.
                        if (videoRaw(clientResolution)) {
                            if (clientCount>rawCount) return EIO;
                            auto *views=reinterpret_cast<VideoRawView *>(jobPixels);
                            for (unsigned k=0;k<index;++k) if (views[k].y==raw) return EIO;
                            views[index]={raw,raw+scanlines*stride};
                        } else if (stride==width) {
                            auto *dst=jobPixels+index*pixels;
                            memcpy(dst,raw,width*height);
                            memcpy(dst+width*height,raw+scanlines*stride,width*height/2);
                        } else for (unsigned y = 0; y < height*3/2; ++y) {
                            const unsigned row = y < height ? y : scanlines+y-height;
                            memcpy(jobPixels+index*pixels+y*width,raw+row*stride,width);
                        }
                        const unsigned center=p010?width+1:width/2;
                        out[6] = raw[(height/2)*stride+center];
                        out[7] = raw[scanlines*stride+center];
                        unsigned low=255,high=0;
                        for (unsigned y=1;y<9;++y) for (unsigned x=1;x<9;++x) {
                            unsigned sample=raw[(height*y/9)*stride+(width*x/9)*(p010?2:1)+unsigned(p010)];
                            if (sample<low) low=sample;
                            if (sample>high) high=sample;
                        }
                        flow[7]=low;
                        flow[8]=high;
                        if (index<4) seq[4+index] = out[6];
                        seq[1] = seq[1] | (1u<<index);
                        const unsigned stamp=msg[pos+16];
                        if (!stamp || stamp>clientCount || msg[pos+17] || (plan.pictures&(1u<<(stamp-1)))) {
                            seq[3]=seq[3]+1;
                            return EIO;
                        }
                        plan.pictures|=1u<<(stamp-1);
                        seq[2]=plan.pictures;
                        if (window.stream)
                            jobPixels[videoGroup(clientResolution)*videoStorage(clientResolution)+index]=uint8_t(stamp-1);
                        seq[0] = index+1;
                        if (!index) timing[1]=ms;
                        timing[2]=ms;
                        lastFrameMs=ms;
                        out[9] = seq[1] == mask;
                        if (index+1<clientCount) {
                            if (++recycled>VideoFrames || submitted>4096-256) return EIO;
                            if (videoRaw(clientResolution)) {
                                if (!available) return EIO;
                                backing[idx]=__builtin_ctz(available);
                                available&=available-1;
                            }
                            const uint32_t buffer[16]={2,idx,queueBase+rawOffset+backing[idx]*surfaceBytes,0,0,surfaceBytes,0,0,0,0,0x200};
                            command(0x01000009,1,5,2,buffer,16);
                            submit(buffer,0,true);
                            missing&=~(1u<<idx);
                            out[8]=recycled;
                        }
                    }
                }
                if ((type == startType || type == stopType) && session == sid && msg[pos+4] == 2) {
                    if (!(flags & 1)) return EIO;
                    if (type == startType && out[0] == 1) out[1] = 1;
                    if (type == stopType && out[0] == 3) out[2] = 1;
                } else if ((type == startType || type == stopType) && session == sid) {
                    if (!(flags & 1) || msg[pos+4] != 1) return EIO;
                    if (type == startType && input[0] == 1) input[1] = 1;
                    if (type == stopType && input[0] == 2) input[2] = 1;
                } else if (type == openType && a[0] == 1) {
                    if (!(flags & 1)) return EIO;
                    a[6] = 1;
                } else if (type == closeType && a[0] == 2 && session == sid) {
                    if (!(flags & 1)) return EIO;
                    a[7] = 1;
                } else if (type == initType && !session) {
                    if (!(flags & 1)) return EIO;
                    h[6] = 1;
                } else if (type == versionType) {
                    unsigned used = 0;
                    for (unsigned i = 0; i < size-32 && i < 96; ++i) {
                        uint8_t ch = msg.byte(pos+8,i);
                        liuqin_video_version[i] = ch >= 32 && ch < 127 ? ch : ' ';
                        if (ch > 32 && ch < 127) used = i+1;
                    }
                    liuqin_video_version[used] = 0;
                    h[7] = used;
                }
                pos += size/4;
            }
            if (pos != limit) return EINVAL;
        }
        // Return only fully parsed messages. Refresh the shared cache line
        // before touching host-owned fields alongside the producer index.
        cleanTableMemory(&t->q[1], sizeof(QueueHeader));
        rx.rxRequest = 1;
        pos%=queueWords;
        rx.read = pos;
        cleanTableMemory(&t->q[1], sizeof(QueueHeader));
        hw[5] = pos;
        if (rx.txRequest) {
            cs[0x150/4] = 1;
            __asm__ volatile("dsb sy" ::: "memory");
        }
        if (!a[0] && h[6] && h[7]) {
            h[0] = 2;
            a[0] = 1;
            submit(avc, sizeof(avc)/sizeof(avc[0]), true);
        } else if (a[0] == 1 && a[6] && !input[0]) {
            input[0] = 1;
            // SM8450 default AVC input configuration, also used for PSC subscription.
            // The HD fixture reports min-out=7 at its first settings change.
            const uint32_t comvCount = layoutInfo.comvCount;
            struct Property { uint32_t type, format, value[2]; };
            const Property props[] = {
                {0x03000103, 1, {clientResolution}}, // bitstream resolution
                {0x03000105, 13, {0,0}},             // crop
                {0x0300010f, 1, {0x80008}},          // 8-bit luma/chroma
                {0x03000120, 1, {1}},                // frame_mbs_only_flag
                {0x03000124, 1, {comvCount}},        // minimum output count
                {0x03000128, 1, {0}},                // picture order count type
                {0x03000107, 9, {4}},                // H.264 High
                {0x03000108, 9, {18}},               // initial level
                {0x03000155, 10, {0}},               // unspecified signal colour
            };
            uint32_t changes[1 + sizeof(props)/sizeof(props[0])] = {1};
            unsigned nprops = 1;
            if (hevc) for (unsigned j=0;j<propertyCount;++j) {
                changes[nprops++]=psc[j+1];
                command(psc[j+1],0,j==1?13:j>=4 && j<=6?9:j==7?10:1,1,settings[j],j==1?2:1);
            } else for (const auto &prop : props) {
                changes[nprops++] = prop.type;
                command(prop.type, 0, prop.format, 1, prop.value, prop.format == 13 ? 2 : 1);
            }
            const uint32_t one = 1, hostMax = 64;
            if (window.decodeOrder) command(0x0300015b,0,1,1,&one,1);
            command(0x03000123, 0, 1, 1, &hostMax, 1);
            command(0x0300010a, 0, 1, 0, &decodeStage, 1);
            if (pipeCount) command(0x0300010b, 0, 1, 0, &pipeCount, 1);
            command(0x03000169, 0, 1, 1, &one, 1); // start from random access frame
            // PERSIST uses port NONE. BIN, COMV, NON_COMV and LINE use BITSTREAM.
            constexpr uint32_t types[scratchCount] = {12,7,10,11,8};
            uint32_t addr = queueBase + queueSize;
            for (unsigned i = 0; i < scratchCount; ++i) {
                if (types[i] == 10) command(0x03000193, 0, 1, 1, &comvCount, 1);
                const bool bin = types[i] == 7;
                const uint32_t size = bin ? binBytes : types[i]==10 ? comvSpan : scratchSize;
                if (addr > queueBase + streamOffset || size > queueBase + streamOffset - addr) return EINVAL;
                const uint32_t buffer[16] = {types[i],0,addr,0,0,size,0,0,0,0,0x200};
                command(0x01000009, 1, 5, i ? 1 : 0, buffer, 16);
                addr += bin ? binSpan : size;
            }
            if (addr!=queueBase+streamOffset) return EINVAL;
            command(0x0100000b, 3, 11, 1, changes, nprops);
            const uint32_t noOutput[] = {2,0x0300016a};
            command(0x0100000b, 3, 11, 1, noOutput, 2);
            command(startType, 3, 0, 1, nullptr, 0);
        } else if (input[0] == 1 && input[1] && !frame[0]) {
            auto *data = reinterpret_cast<uint8_t *>(t) + streamOffset;
            const uint32_t length = clientFrames[0] ? clientLengths[0] : sizeof(avcFrame)-1;
            const auto *first = clientFrames[0] ? clientFrames[0] : reinterpret_cast<const uint8_t *>(avcFrame);
            unsigned offset=0;
            const uint32_t configBytes = hevc?hevcInitialSets(first,length,offset):videoAvcPrefix(first,length);
            const uint32_t half = inputOffsets[1];
            if (offset) return EINVAL;
            const unsigned firstSpan=inputOffsets[2]-half;
            if (!configBytes || length <= configBytes || length > firstSpan) return EINVAL;
            memcpy(data, first, configBytes);
            memcpy(data+half, first+configBytes, length-configBytes);
            cleanTableMemory(data, configBytes);
            cleanTableMemory(data+half, length-configBytes);
            const uint32_t config[16] = {1,0,queueBase+streamOffset,0,0,half,0,configBytes,0,0,0x300};
            const uint32_t bitstream[16] = {1,1,queueBase+streamOffset+half,0,0,firstSpan,0,length-configBytes,1,0,0x200};
            frame[0] = length;
            command(0x01000009, 1, 5, 1, config, 16);
            command(0x01000009, 1, 5, 1, bitstream, 16);
        } else if (!out[0] && frame[1] && frame[2] && frame[3]) {
            const unsigned codedWidth=frame[2]>>16, codedHeight=frame[2]&65535;
            if (!VideoArena::codedEdge(width,codedWidth,hevc) ||
                !VideoArena::codedEdge(height,codedHeight,hevc) ||
                frame[3] > surfaces || settings[2][0] != (p010?0xa000au:0x80008u)) {
                // RAW has not started. Stop BITSTREAM and wait for both
                // STOP and CLOSE acknowledgements before reusing the arena.
                rejected=true;
                out[0]=4;
                input[0]=2;
                command(stopType,7,0,1,nullptr,0);
                continue;
            }
            out[0] = 1;
            const uint32_t color = p010?3:1;
            const uint32_t layout[]={VideoArena::hfiPlane(clientResolution,false),
                                     VideoArena::hfiPlane(clientResolution,true)};
            flow[17]=stride;
            command(0x03000101, 0, 9, 2, &color, 1);
            command(0x03000104, 0, 3, 2, layout, 2);
            if (decodeStage==2 || lowDelay) {
                // Reapply stage and pipe after the initial settings change, before RESUME.
                command(0x0300010a,0,1,0,&decodeStage,1);
                if (pipeCount) command(0x0300010b,0,1,0,&pipeCount,1);
            }
            // SM8450 resume_without_payload after the first input PSC.
            command(0x01000008, 3, 0, 1, nullptr, 0);
            command(0x0100000b, 3, 11, 2, psc, propertyCount+1);
            for (unsigned j = 0; j < propertyCount; ++j)
                command(psc[j+1], 0, j == 1 ? 13 : 1, 2, settings[j], j == 1 ? 2 : 1);
            const uint32_t props[] = {2,0x03000162,0x03000121};
            command(0x0100000b, 3, 11, 2, props, 3);
            command(startType, 3, 0, 2, nullptr, 0);
        } else if (out[0] == 1 && out[1]) {
            out[0] = 2;
            for (unsigned group = 0; group < 2; ++group) {
                for (unsigned i = 0; i < surfaces; ++i) {
                    const uint32_t span=group?surfaceBytes:layoutInfo.dpbBytes;
                    const uint32_t addr = queueBase+(group ? rawOffset : dpbOffset)+i*span;
                    const uint32_t buffer[16] = {group ? 2u : 6u,i,addr,0,0,span,0,0,0,0,0x200};
                    command(0x01000009, 1, 5, 2, buffer, 16);
                }
            }
            for (unsigned i = 0; i+1 < clientCount; ++i) {
                const uint32_t idx = i+2, offset = streamOffset+inputOffsets[idx];
                auto *dst = reinterpret_cast<uint8_t *>(t)+offset;
                const unsigned length=clientLengths[i+1];
                memcpy(dst,clientFrames[i+1],length);
                cleanTableMemory(dst,length);
                const uint32_t packet[16] = {1,idx,queueBase+offset,0,0,inputOffsets[idx+1]-inputOffsets[idx],0,length,idx,0,0x200};
                frame[0] = frame[0]+length;
                command(0x01000009, 1, 5, 1, packet, 16);
            }
            drained=!window.stream || window.final;
            if (drained) drainInput();
            else submit(nullptr,0,true);
        } else if (out[0] == 2 && plan.ready(clientCount) && tx.read==tx.write &&
                   (!drained || window.final || !window.stream || (drainAck && drainLast))) {
            if (window.stream && !window.final) {
                // Firmware has returned all input addresses and every picture.
                // The next submission implies VT consumed the last raw views.
                cleanTableMemory(&t->q[2],sizeof(QueueHeader));
                if (t->q[2].write>=queueWords) return EIO;
                t->q[2].read=t->q[2].write;
                cleanTableMemory(&t->q[2],sizeof(QueueHeader));
                jobData=nullptr;
                jobPixels=nullptr;
                advanced=true;
                bool more=liuqin_video_next(&jobData,&jobPixels);
                began=mach_absolute_time();
                lastFrameMs=0;
                VideoBatch next{};
                if (more) memcpy(&next,jobData,VideoHeader);
                if (more && next.stream==window.stream && next.hevc==window.hevc && next.p010==window.p010 && next.resolution==clientResolution && next.continued) {
                    if (!plan.plan(next,dpbOffset-streamOffset) || headerId>UINT32_MAX-256) return EINVAL;
                    window=next;
                    bindWindow(window);
                    advanced=false;
                    mask=(1u<<clientCount)-1;
                    flow[1]=flow[1]+1;
                    flow[2]=inputOffsets[clientCount+1];
                    flow[5]=flow[5]+clientCount;
                    txBase=tx.write;
                    submitted=0;
                    recycled=0;
                    cacheTicks=0;
                    expectedMs=timing[1];
                    predict=clientCount==1 && !window.final && window.decodeOrder &&
                            expectedMs>=1 && expectedMs<=16;
                    for (auto &v:liuqin_video_sequence) v=0;
                    for (unsigned i=1;i<6;++i) timing[i]=0;
                    out[9]=0;
                    frame[4]=0;
                    available=plan.freeSurfaces(rawCount,backing,surfaces);
                    if (drained) {
                        // LAST completes output but only BITSTREAM is paused.
                        // RAW RESUME can trigger a VPU2 system fatal.
                        command(0x01000008,3,0,1,nullptr,0);
                        flow[12]=flow[12]+1;
                        drainAck=drainLast=false;
                    }
                    for (unsigned i=0;i<surfaces;++i) if (missing&(1u<<i)) {
                        const uint32_t buffer[16]={2,i,queueBase+rawOffset+backing[i]*surfaceBytes,0,0,surfaceBytes,0,0,0,0,0x200};
                        command(0x01000009,1,5,2,buffer,16);
                    }
                    missing=0;
                    for (unsigned i=0;i<clientCount;++i) {
                        unsigned idx=i+1,offset=streamOffset+inputOffsets[idx];
                        auto *dst=reinterpret_cast<uint8_t *>(t)+offset;
                        memcpy(dst,clientFrames[i],clientLengths[i]);
                        cleanTableMemory(dst,clientLengths[i]);
                        const uint32_t packet[16]={1,idx,queueBase+offset,0,0,inputOffsets[idx+1]-inputOffsets[idx],0,clientLengths[i],idx,0,0x200};
                        command(0x01000009,1,5,1,packet,16);
                    }
                    drained=window.final;
                    if (drained) drainInput();
                    else submit(nullptr,0,true);
                    continue;
                }
            }
            out[0] = 3;
            command(stopType, 7, 0, 2, nullptr, 0);
        } else if (out[0] == 3 && out[2]) {
            out[0] = 4;
            input[0] = 2;
            command(stopType, 7, 0, 1, nullptr, 0);
        } else if (input[0] == 2 && input[2]) {
            input[0] = 3;
            a[0] = 2;
            command(closeType, 7, 0, 0, nullptr, 0);
        } else if (a[7]) {
            a[0] = 3;
            return (rejected || out[9]) ? 0 : EIO;
        }
    }
    captureDebug();
    return ETIMEDOUT;
}

int runSessions(volatile uint32_t *cs, volatile uint32_t *wrapper)
{
    auto *arena = static_cast<uint8_t *>(gQueueData->getBytesNoCopy());
    uint32_t previousStream=0;
    // Reserve 256 command IDs per session; never wrap the protocol ID.
    for (unsigned sid=1; sid<=0x00ffffffu; ++sid) {
        VideoBatch first;
        memcpy(&first,jobData,VideoHeader);
        const uint32_t stream=first.stream;
        const auto layout=VideoArena::layout(first.resolution,first.p010,first.hevc);
        if (!layout.mappedBytes || layout.mappedBytes>allocation.mappedBytes || first.continued)
            return EINVAL;
        if (sid>1) {
            for (auto &v : liuqin_video_avc) v=0;
            for (auto &v : liuqin_video_input) v=0;
            for (auto &v : liuqin_video_frame) v=0;
            for (auto &v : liuqin_video_output) v=0;
            for (auto &v : liuqin_video_sequence) v=0;
            // CLOSE was acknowledged. Keep the device-owned surfaces in place
            // only for the same VT client. Legacy requests use stream zero.
            if (!stream || stream!=previousStream || first.resolution!=clientResolution) {
                bzero(arena+queueSize,layout.mappedBytes-queueSize);
                cleanTableMemory(arena+queueSize,layout.mappedBytes-queueSize);
            }
        }
        IOLog("liuqin video: sid=%u stream=%u size=%ux%u layout=%u capacity=%u views=%u\n",
              sid,stream,first.resolution>>16,first.resolution&65535,layout.mappedBytes,
              allocation.mappedBytes,unsigned(videoRaw(first.resolution)));
        previousStream=stream;
        bindWindow(first);
        bool advanced=false,rejected=false;
        int rc = queryFirmware(cs,wrapper,sid,advanced,rejected);
        if (rc || (!rejected && liuqin_video_sequence[2]!=(1u<<clientCount)-1)) return rc ? rc : EIO;
        if (rejected) previousStream=0;
        // Release only completed sessions' debug records. A failed session
        // keeps its trace for captureDebug, and the data queues are untouched.
        auto *table=reinterpret_cast<liuqin_hfi1::QueueTable *>(arena);
        volatile auto &debug=table->q[2];
        cleanTableMemory(&table->q[2],sizeof(table->q[2]));
        unsigned end=debug.write;
        if (end>=liuqin_hfi1::queueWords) return EIO;
        debug.read=end;
        cleanTableMemory(&table->q[2],sizeof(table->q[2]));
        if (advanced) {
            if (!jobData) return 0;
        } else if (!liuqin_video_next(&jobData,&jobPixels,rejected?EINVAL:0)) return 0;
    }
    return EIO;
}

// Gen2 bootstrap and bounded command probe before PAS shutdown.
int bootQueues(volatile uint32_t *cs, volatile uint32_t *wrapper)
{
    auto *b = liuqin_video_boot;
    auto write = [&](unsigned off, uint32_t v) {
        cs[off / 4] = v;
        __asm__ volatile("dsb sy" ::: "memory");
    };
    b[0] = 3;
    b[4] = cs[0x4c / 4];
    if (b[4] & 0xff) return EBUSY;
    // sm8450_data.set_preset_registers: CORE_CLK_RUN at VPU + 0xb0088.
    auto *hw = liuqin_video_hw;
    hw[0] = wrapper[0x88/4];
    hw[2] = wrapper[0x80/4];
    if (hw[0] == UINT32_MAX || hw[2] == UINT32_MAX) return EIO;
    wrapper[0x88/4] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    hw[1] = wrapper[0x88/4];
    if (hw[1]) return EIO;
    constexpr uint32_t sfr = queueBase + liuqin_hfi1::regionBytes + 1; // ARCH_LX
    write(0x64, queueBase);
    write(0x68, queueSize);
    write(0x54, queueBase);
    write(0x50, 1);
    write(0x5c, sfr);
    b[5] = cs[0x54 / 4];
    if (b[5] != queueBase || cs[0x68 / 4] != queueSize || cs[0x64 / 4] != queueBase)
        return EIO;
    b[0] = 4;
    write(0x48, 1);
    write(0x58, 1);
    for (unsigned i = 0; i < 1000; ++i) {
        IOSleep(1);
        const uint32_t status = cs[0x4c / 4];
        b[6] = status;
        b[7] = i + 1;
        if (status & 0xfe) return EIO;
        if (status & 1) {
            write(0x148, 1);
            write(0x168, 0);
            b[0] = 5;
            const int rc = runSessions(cs, wrapper);
            hw[6] = wrapper[0x80/4];
            hw[7] = cs[0x4c/4];
            hw[8] = wrapper[0x10/4];
            if (liuqin_video_avc[0]) liuqin_video_avc[1] = rc;
            else liuqin_video_hfi[1] = rc;
            return 0;
        }
    }
    return ETIMEDOUT;
}

int checkVideoFault(volatile uint32_t *cb)
{
    const unsigned offset = (liuqin_video_domain[13] % 16) * 4096;
    uint32_t fsr = cb[(offset + 0x58) / 4];
    liuqin_video_boot[8] = fsr;
    return (fsr & 0xc00001feu) ? EIO : 0;
}

int bootVideo()
{
    auto *b = liuqin_video_boot;
    b[0] = 1;
    uint64_t out = 0;
    int64_t ret = liuqin_video_configure_cp(&out);
    b[2] = (uint32_t)ret;
    b[3] = (uint32_t)out;
    if (ret || out) return EIO;
    b[0] = 2;
    b[8] = UINT32_MAX;
    // CPU_CS and WRAPPER occupy two adjacent 64 KiB windows.
    auto *dev = IODeviceMemory::withRange(0x0aa00000 + 0xa0000, 0x20000);
    if (!dev) return ENOMEM;
    auto *map = dev->map(kIOMapAnywhere | kIOMapInhibitCache);
    dev->release();
    if (!map) return ENOMEM;
    auto *cs = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    int rc = cs ? bootQueues(cs, cs + 0x10000/4) : EIO;
    map->release();
    const unsigned bank = liuqin_video_domain[13];
    int fault = mapAction(0x15080000 + (bank / 16) * 65536, checkVideoFault);
    return rc ? rc : fault;
}

// Shut down before releasing clocks, including on bootstrap failure.
int runPas()
{
    auto *p = liuqin_video_pas;
    p[0] = 1;
    const auto bytes = qcom_mdt_metadata_size(pasImage);
    DmaBuffer meta;
    if (!meta.allocate(65536, true)) return ENOMEM;
    IOByteCount span = 0;
    uint64_t pa = meta.mem->getPhysicalSegment(0, &span, kIOMemoryMapperNone);
    auto *va = static_cast<uint8_t *>(meta.mem->getBytesNoCopy());
    if (!pa || span < bytes || qcom_mdt_metadata(pasImage, sheng_fw_read, pasFile, va, bytes)) return EIO;
    cleanTableMemory(va, bytes);
    auto call = [&](unsigned cmd, unsigned args, uint64_t b, uint64_t c, unsigned idx) {
        uint64_t out = 0;
        int64_t ret = liuqin_pil_call(cmd, args, 9, b, c, &out);
        p[idx] = (int32_t)ret;
        p[idx+1] = (int32_t)out;
        return !ret && !out;
    };
    native_liuqin_pas_lock();
    p[0] = 2;
    int rc = EIO;
    if (call(QCOM_SCM_PAS_INIT_IMAGE, qcom_scm_args(2,QCOM_SCM_VAL,QCOM_SCM_RW,0), pa, 0, 2)) {
        p[0] = 3;
        if (call(QCOM_SCM_PAS_MEM_SETUP, 3, base, qcom_mdt_span(pasImage), 2)) {
            p[0] = 4;
            rc = stageSegments();
            if (!rc) {
                p[0] = 5;
                if (call(QCOM_SCM_PAS_AUTH_AND_RESET, 1, 0, 0, 2)) {
                    p[0] = 6;
                    native_liuqin_pas_unlock();
                    // stageSegments has finished all reads. Never carry the
                    // Data vnode's iocount into the firmware's idle wait.
                    sheng_fw_close(pasFile);
                    pasFile=nullptr;
                    IOLog("liuqin video: firmware vnode released before HFI\n");
                    liuqin_video_boot[1] = bootVideo();
                    native_liuqin_pas_lock();
                }
                else rc = EIO;
            }
        }
        p[6] = call(QCOM_SCM_PAS_SHUTDOWN, 1, 0, 0, 4) ? 1 : -1;
        if (p[6] < 0) {
            meta.wired = false;
            meta.mem = nullptr;
            rc = EIO;
        }
    }
    native_liuqin_pas_unlock();
    return rc;
}

bool testPas()
{
    liuqin_video_pas[1] = runPas();
    return liuqin_video_pas[6] >= 0;
}

// Attach both DT streams to a newly enabled SMMU context containing only queue
// pages. VPU stays powered down; firmware is not started by this step.
int attachStreams()
{
    AppsSmmuLock guard;
    if (!sm8550_apps_smmu_lock || !guard.ready()) return EBUSY;
    if (!gQueueData || !gTableMemory || liuqin_video_smmu[8] || liuqin_video_smmu[4] || liuqin_video_smmu[5]) return EBUSY;
    cleanTableMemory(gTableMemory->getBytesNoCopy(), gTableResult.table_pages * 4096);
    cleanTableMemory(gQueueData->getBytesNoCopy(), gQueueData->getLength());
    IODeviceMemory *device = IODeviceMemory::withRange(0x15000000, 0x100000);
    if (!device) return ENOMEM;
    struct MapOwner {
        IOMemoryMap *map;
        ~MapOwner() { if (map) map->release(); }
    } regs{device->map(kIOMapAnywhere | kIOMapInhibitCache)};
    device->release();
    if (!regs.map || !regs.map->getVirtualAddress()) return ENOMEM;
    ArmSmmu4KMmio mmio{};
    mmio.mapping = reinterpret_cast<volatile unsigned char *>(regs.map->getVirtualAddress());
    mmio.bytes = 0x100000;
    ArmSmmu4KIo io{};
    if (ArmSmmu4KBindMmio(&mmio, &io) != ArmSmmu4KSuccess) return EINVAL;
    uint32_t id0, id1, id2;
    if (io.read32(io.cookie, 0x20, &id0) || io.read32(io.cookie, 0x24, &id1) ||
        io.read32(io.cookie, 0x28, &id2)) return EIO;
    liuqin_video_domain[24] = id0;
    if (id0 != liuqin_video_smmu[0] || id1 != liuqin_video_smmu[1] || id2 != liuqin_video_smmu[2]) return ENODEV;
    const unsigned banks = id1 & 255, pageCount = 1u << (((id1 >> 28) & 7) + 1);
    const unsigned groups = id0 & 255, s2Banks = (id1 >> 16) & 255;
    if (banks < 8 || banks > 78 || pageCount != 128 || id1 >> 31 || groups < 2 || groups > 120) return EINVAL;
    bool used[78]{};
    uint32_t savedSmr[2]{}, savedS2cr[2]{};
    int slots[2] = {-1, -1};
    for (unsigned i = 0, found = 0; i < groups; ++i) {
        uint32_t smr = 0, s2cr = 0;
        if (io.read32(io.cookie, 0x800 + 4 * i, &smr) || io.read32(io.cookie, 0xc00 + 4 * i, &s2cr)) return EIO;
        if (!(smr & 0x80000000u)) {
            if (found < 2) {
                slots[found] = (int)i;
                savedSmr[found] = smr;
                savedS2cr[found++] = s2cr;
            }
            continue;
        }
        if (((s2cr >> 16) & 3) == 0 && (s2cr & 255) < banks) used[s2cr & 255] = true;
        const uint32_t mask = ((smr >> 16) & 0x7fff) | 0x400;
        if (((smr ^ 0x2180u) & 0xffff & ~mask) == 0 || ((smr ^ 0x2187u) & 0xffff & ~mask) == 0) return EBUSY;
    }
    if (slots[0] < 0 || slots[1] < 0) return ENOSPC;
    int bank = -1;
    // Match the board's bounded high-bank allocation policy. The last
    // bank belongs to the shared bypass users. Never migrate an existing SID.
    for (unsigned distance = 2; distance <= 8; ++distance) {
        const unsigned b = banks - distance;
        const uint32_t bit = 1u << (distance - 2);
        if (b < s2Banks || used[b]) {
            liuqin_video_domain[28] = liuqin_video_domain[28] | bit;
            continue;
        }
        uint32_t sctlr = 0, cbar = 0, cba2r = 0;
        if (io.read32(io.cookie, (pageCount + b) * 4096u, &sctlr) ||
            io.read32(io.cookie, 0x1000 + 4 * b, &cbar) || io.read32(io.cookie, 0x1800 + 4 * b, &cba2r)) return EIO;
        liuqin_video_domain[21] = sctlr;
        liuqin_video_domain[22] = cbar;
        liuqin_video_domain[23] = cba2r;
        liuqin_video_domain[13] = b;
        // Only SCTLR.M indicates translation on entry. The programming kit
        // clears the disabled bank and checks the full zero readback afterwards.
        if (sctlr & 1u) {
            liuqin_video_domain[29] = liuqin_video_domain[29] | bit;
            continue;
        }
        if ((cba2r & ~1u) || (cbar && cbar != 0x10000)) {
            liuqin_video_domain[30] = liuqin_video_domain[30] | bit;
            continue;
        }
        bank = (int)b;
        break;
    }
    if (bank < 0) return ENOSPC;
    ArmSmmu4KContextConfig ctx{};
    ctx.lower = &gTableConfig;
    ctx.lower_tables = &gTableResult;
    ctx.id0 = id0; ctx.id2 = id2; ctx.asid = 0x2180; ctx.coherent_walk = 1;
    ArmSmmu4KProgramResult programmed{};
    auto rc = ArmSmmu4KProgramDisabledContext(&io, (unsigned)bank, &ctx, 20000, &programmed);
    liuqin_video_domain[25] = rc;
    liuqin_video_domain[31] = programmed.fault_status;
    liuqin_video_domain[13] = bank;
    liuqin_video_domain[14] = programmed.phase;
    liuqin_video_domain[15] = programmed.readback.sctlr;
    liuqin_video_domain[16] = (uint32_t)programmed.readback.ttbr0;
    liuqin_video_domain[20] = (uint32_t)(programmed.readback.ttbr0 >> 32);
    if (rc != ArmSmmu4KSuccess) return EIO;
    auto set = [&](unsigned offset, uint32_t value) {
        uint32_t back = 0;
        return !io.write32(io.cookie, offset, value) && !io.barrier(io.cookie) &&
               !io.read32(io.cookie, offset, &back) && back == value;
    };
    unsigned touched = 0;
    bool ok = true;
    for (unsigned n = 0; n < 2; ++n) {
        const uint32_t sid = n ? 0x2187u : 0x2180u;
        const unsigned off = 4 * slots[n];
        liuqin_video_domain[17+n] = slots[n];
        touched = n + 1;
        if (!set(0xc00 + off, bank) || !set(0x800 + off, 0x84000000u | sid)) {
            ok = false;
            break;
        }
    }
    ArmSmmu4KProgramResult observed{};
    if (ok) {
        liuqin_video_domain[26] = ArmSmmu4KObserveOwnedContext(&io, bank, &ctx, &observed);
        ok = !liuqin_video_domain[26];
    }
    if (!ok) {
        bool detached = true;
        while (touched) {
            unsigned n = --touched, off = 4 * slots[n];
            if (!set(0x800 + off, savedSmr[n]) || !set(0xc00 + off, savedS2cr[n])) detached = false;
        }
        liuqin_video_domain[27] = detached ? (unsigned)ArmSmmu4KDisableOwnedContext(&io, bank, &ctx, 20000, &observed) : EBUSY;
        return EIO;
    }
    liuqin_video_domain[19] = 1;
    return 0;
}

// One cold start per boot. Never re-enter PAS after shutdown in this probe.
static unsigned publishedCapacity;
extern "C" bool liuqinVideoFits(uint32_t resolution,bool p010,bool hevc) {
    const unsigned bytes=VideoArena::layout(resolution,p010,hevc).mappedBytes;
    const unsigned capacity=__atomic_load_n(&publishedCapacity,__ATOMIC_ACQUIRE);
    return bytes && bytes<=VideoArena::maxBytes && (!capacity || bytes<=capacity);
}
extern "C" int liuqin_video_validate(const uint8_t *data, size_t size)
{
    if (size < VideoHeader || !data) return EINVAL;
    uint32_t lengths[VideoFrames],count;
    memcpy(&count,data,4);
    uint32_t resolution;
    memcpy(&resolution,data+VideoHeader-4,4);
    if (!videoSupported(resolution) || !count || count>videoGroup(resolution) ||
        size-VideoHeader>videoBudget(resolution)) return EINVAL;
    VideoBatch header;
    memcpy(&header,data,VideoHeader);
    if (header.hevc>1 || (header.hevc && !header.stream)) return EINVAL;
    if (header.p010>1 || (header.p010 && (!header.hevc || !videoRaw(resolution))) || count>header.limit()) return EINVAL;
    if (header.continued>1 || header.final>1 || (header.continued && !header.stream)) return EINVAL;
    uint32_t stream;
    memcpy(&stream,data+VideoHeader-8,4);
    memcpy(lengths,data+4,sizeof lengths);
    size_t offset = VideoHeader;
    for (unsigned i=0; i<count; ++i) {
        if (lengths[i] > size-offset) return EINVAL;
        const bool first=!i && !header.continued;
        unsigned start=0;
        const unsigned skip = !first?0:header.hevc?hevcInitialSets(data+offset,lengths[i],start):videoAvcPrefix(data+offset,lengths[i]);
        if (start) return EINVAL;
        if (lengths[i]<skip+5 || (first && !skip)) return EINVAL;
        if (!i && resolution==VideoSD && !stream &&
            (skip!=videoConfigBytes(VideoSD) || memcmp(data+offset,avcFrame,skip))) return EINVAL;
        const auto *p = data+offset+skip;
        if (header.hevc) {
            if (!hevcSlice(hevcType(p,lengths[i]-skip),first)) return EINVAL;
        } else if (p[0] || p[1] || p[2] || p[3]!=1 || ((p[4]&31)!=5 && (first || (p[4]&31)!=1))) return EINVAL;
        offset += lengths[i];
    }
    return offset == size ? 0 : EINVAL;
}
int clientDecode(const uint8_t *data, size_t size, uint8_t *pixels)
{
    if (liuqin_video_validate(data,size) || !pixels) return EINVAL;
    if (liuqin_video_pas[0] || liuqin_video_cycle[2] ||
        gQueueData || liuqin_video_boot[1]) return EBUSY;
    uint64_t fileSize = 0;
    int rc = sheng_fw_open(path, &pasFile, &fileSize);
    if (rc) return rc;
    pasImage = IOMallocType(QcomMdtImage);
    rc = pasImage ? inspect(pasFile, fileSize, pasImage) : ENOMEM;
    if (!rc) {
        uint32_t resolution;
        memcpy(&resolution,data+VideoHeader-4,4);
        VideoBatch first;
        memcpy(&first,data,VideoHeader);
        const auto exact=VideoArena::layout(resolution,first.p010,first.hevc);
        // Before PAS only: allow a small first VT stream to be followed
        // by UHD without remapping any live SMMU translations.
        const auto tier=VideoArena::reserve(resolution,first.p010,first.hevc);
        allocation=VideoArena::reserve(resolution,first.p010,first.hevc,first.stream!=0);
        rc=prepareQueues();
        if (rc==ENOMEM && !gQueueData && allocation.mappedBytes>tier.mappedBytes) {
            allocation=tier;
            rc=prepareQueues();
        }
        if (rc==ENOMEM && !gQueueData && allocation.mappedBytes>exact.mappedBytes) {
            allocation=exact;
            rc=prepareQueues();
        }
        liuqin_video_domain[11]=rc;
        if (!rc) {
            rc=mapAction(0x17a20000,voteRails);
            liuqin_video_power[3]=rc;
        }
        if (!rc) {
            rc=attachStreams();
            if (rc) liuqin_video_domain[12]=rc;
            else __atomic_store_n(&publishedCapacity,allocation.mappedBytes,__ATOMIC_RELEASE);
        }
    }
    if (!rc) {
        // attachStreams already cleaned the entire arena before enabling translation.
        jobData = data;
        jobPixels = pixels;
        rc = surveyClocks();
        jobData = nullptr;
        jobPixels = nullptr;
        for (auto &p : clientFrames) p = nullptr;
        if (!rc && (liuqin_video_pas[6]!=1 || liuqin_video_cycle[2] ||
            liuqin_video_boot[1] || liuqin_video_avc[0]!=3 || liuqin_video_avc[1] ||
            liuqin_video_sequence[2]!=(1u<<clientCount)-1)) rc = EIO;
    }
    if (pasImage) IOFreeType(pasImage,QcomMdtImage);
    if (pasFile) sheng_fw_close(pasFile);
    pasFile = nullptr;
    return rc;
}

void probe(void *, wait_result_t)
{
    for (unsigned i = 0; i < 120 && native_gpu_addon_stage < 1; ++i) IOSleep(500);
    void *file = nullptr;
    uint64_t size = 0;
    int rc = native_gpu_addon_stage < 1 ? ETIMEDOUT : sheng_fw_open(path, &file, &size);
    if (!rc) {
        pasImage = IOMallocType(QcomMdtImage);
        pasFile = file;
        rc = pasImage ? inspect(file, size, pasImage) : ENOMEM;
    }
    if (!rc) {
        liuqin_video_smmu[8] = inspectStreams();
        liuqin_video_domain[6] = readRails();
        rc=liuqin_video_smmu[8] ? EIO : liuqin_video_domain[6];
        liuqin_video_domain[11] = EAGAIN;
        liuqin_video_power[11] = EAGAIN;
        liuqin_video_power[3] = EAGAIN;
        liuqin_video_stats[6] = EAGAIN; // clocks and PAS deferred to the decode worker
    }
    if (pasImage) IOFreeType(pasImage, QcomMdtImage);
    if (pasFile) sheng_fw_close(pasFile);
    pasFile = nullptr;
    if (!rc) {
        // Reserve only the contiguous table pool before desktop fragmentation.
        // The much larger scatter/gather arena remains demand allocated.
        DmaBuffer reserve;
        if (reserve.allocate(VideoArena::reserve(VideoUHD,true).poolBytes,true)) {
            reservedTables=reserve.mem;
            liuqin_video_setup[4]=reserve.mem->getLength();
            reserve.mem=nullptr;
            reserve.wired=false;
        }
        liuqin_video_client[0] = 2;
        void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
        if (handle) {
            videoStaticInit();
            if (!OSMetaClass::postModLoad(handle)) {
                liuqin_video_client[0] = liuqin_video_publish();
            }
        }
    }
    liuqin_video_stats[1] = rc;
    liuqin_video_stats[0] = rc ? -1 : 2; // 2: file ready, not firmware running
}
}

extern "C" int liuqin_video_decode(const uint8_t *data, size_t size, uint8_t *pixels, bool *retry)
{
    const int rc = clientDecode(data,size,pixels);
    *retry = rc==ENOMEM && !gQueueData && !gTableMemory;
    liuqin_video_stats[6] = rc;
    return rc;
}

extern "C" void liuqin_video_probe(void)
{
    thread_t thread = nullptr;
    liuqin_video_stats[0] = 1;
    if (kernel_thread_start(probe, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else {
        liuqin_video_stats[1] = EAGAIN;
        liuqin_video_stats[0] = -1;
    }
}

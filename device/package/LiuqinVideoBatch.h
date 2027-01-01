#pragma once
#include <stdint.h>
constexpr unsigned VideoFrames = 24;
// Concurrent job records, including results retained by diagnostic clients.
constexpr unsigned VideoJobSlots=48;
constexpr uint32_t VideoSD=(320u<<16)|240;
constexpr uint32_t VideoHD=(1280u<<16)|720;
constexpr uint32_t VideoFHD=(1920u<<16)|1080;
constexpr uint32_t VideoUHD=(3840u<<16)|2160;
// Bounds for the NV12 adapter, independent of orientation.
constexpr unsigned VideoLongEdge=4096, VideoShortEdge=2160;
constexpr bool videoDynamicAvc(uint32_t r) {
    unsigned w=r>>16,h=r&65535;
    return w>=240 && h>=240 && (w>=320 || h>=320) && !((w|h)&1) &&
        w<=VideoLongEdge && h<=VideoLongEdge && (w<=VideoShortEdge || h<=VideoShortEdge);
}
constexpr bool videoSupported(uint32_t r) {
    return videoDynamicAvc(r);
}
constexpr unsigned videoArea(uint32_t r) { return (r>>16)*(r&65535); }
constexpr bool videoLarge(uint32_t r) { return videoArea(r)>videoArea(VideoFHD); }
// Selector 0 exports packed SD pixels. Other formats are VT-only and
// borrow NV12 planes until the last capture buffer has been returned.
constexpr bool videoRaw(uint32_t r) { return r!=VideoSD; }
// Two UHD GOPs per submission, bounded by the reader's 16-frame window.
constexpr unsigned videoGroup(uint32_t r) { return r==VideoUHD?16:r==VideoSD || r==VideoHD?VideoFrames:12; }
// Limit resident compressed data by picture size, not by frame count.
// This is a safety ceiling, not a request to allocate the whole batch.
constexpr unsigned videoBudget(uint32_t r) {
    unsigned bytes=videoArea(r)*3;
    return bytes<1048576 ? 1048576 : bytes>16777216 ? 16777216 : bytes;
}
constexpr unsigned videoCapacity(unsigned used,unsigned add,unsigned limit) {
    if (used>limit || add>limit-used) return 0;
    unsigned bytes=16384;
    while (bytes<used+add && bytes<limit) bytes*=2;
    return bytes>limit?limit:bytes;
}
constexpr unsigned videoInputSpan(unsigned bytes) {
    return (bytes+65535u)&~65535u;
}
constexpr unsigned VideoConfigLimit=1024;
// Find the end of Annex B SPS/PPS, before SEI, AUD or the first slice.
inline unsigned videoAvcPrefix(const uint8_t *p,unsigned n) {
    bool sps=false,pps=false;
    for (unsigned i=0;i<=VideoConfigLimit && i+5<=n;++i) {
        if (p[i] || p[i+1] || p[i+2] || p[i+3]!=1) {
            if (!i) return 0;
            continue;
        }
        unsigned type=p[i+4]&31;
        if (type==7 && !pps) sps=true;
        else if (type==8 && sps) pps=true;
        else return pps ? i : 0;
    }
    return 0;
}
// VT already expanded length-prefixed avcC samples to four-byte start codes.
// Compare RBSP bytes, ignoring trailing_zero_8bits and nal_ref_idc only.
inline unsigned avcNalEnd(const uint8_t *p,unsigned n,unsigned pos) {
    unsigned end=pos+5;
    while (end+4<=n) {
        if (!p[end] && !p[end+1] && !p[end+2] && p[end+3]==1) return end;
        ++end;
    }
    return n;
}
// Choose a complete in-band SPS/PPS run before the first IDR in preference
// to avcC. Never combine a partial replacement with an unrelated old PPS.
inline unsigned avcInitialSets(const uint8_t *p,unsigned n,unsigned &offset) {
    offset=0;
    const unsigned prefix=videoAvcPrefix(p,n);
    if (!prefix) return 0;
    for (unsigned pos=prefix;pos+5<=n;) {
        if (p[pos] || p[pos+1] || p[pos+2] || p[pos+3]!=1 || (p[pos+4]&128)) return 0;
        const unsigned type=p[pos+4]&31;
        if (type==7) {
            const unsigned bytes=videoAvcPrefix(p+pos,n-pos);
            if (bytes) { offset=pos; return bytes; }
            break;
        }
        if (type!=9 && type!=6 && type!=12) break;
        pos=avcNalEnd(p,n,pos);
    }
    return prefix;
}
inline unsigned hevcType(const uint8_t *p,unsigned n) {
    if (n<7 || p[0] || p[1] || p[2] || p[3]!=1 || (p[4]&0x81) ||
        (p[5]&0xf8) || !(p[5]&7)) return 64;
    return p[4]>>1;
}
inline bool hevcSlice(unsigned type,bool first) {
    return (type>=16 && type<=21) || (!first && type<=9);
}
inline unsigned hevcInitialSets(const uint8_t *p,unsigned n,unsigned &offset) {
    unsigned mask=0,start=0,bytes=0;
    offset=0;
    for (unsigned pos=0;pos<n;) {
        unsigned end=avcNalEnd(p,n,pos),type=hevcType(p+pos,end-pos);
        if (type==32 && (!mask || mask==7)) { start=pos; mask=0; }
        if (type>=32 && type<=34) {
            if ((type==33 && !(mask&1)) || (type==34 && !(mask&2))) return 0;
            mask|=1u<<(type-32);
            if (end-start>VideoConfigLimit) return 0;
            if (mask==7) { offset=start; bytes=end-start; }
        } else if (type!=35 && type!=39 && type!=40 && type!=38) {
            return mask==7 && hevcSlice(type,true)?bytes:0;
        }
        pos=end;
    }
    return 0;
}
inline bool avcRepeatedSet(const uint8_t *config,unsigned size,const uint8_t *nal,unsigned bytes,bool hevc=false) {
    if (bytes<2 || (nal[0]&0x80)) return false;
    while (bytes>1 && !nal[bytes-1]) --bytes;
    for (unsigned pos=0;pos+5<=size;) {
        unsigned end=avcNalEnd(config,size,pos);
        const auto *set=config+pos+4;
        unsigned len=end-pos-4;
        while (len>1 && !set[len-1]) --len;
        if (len==bytes && len>1 && (hevc?set[0]==nal[0]:(set[0]&31)==(nal[0]&31)) &&
            !__builtin_memcmp(set+1,nal+1,len-1)) return true;
        pos=end;
    }
    return false;
}
constexpr unsigned videoPixels(uint32_t resolution) {
    return (resolution>>16)*(resolution&65535)*3/2;
}
// Kernel-only views. Never mapped into the selector-0 diagnostic client.
struct VideoRawView { const uint8_t *y, *uv; };
// Resolve a firmware return only within the currently queued raw surfaces.
// A stale address, duplicate completion or non-unique binding is never usable.
inline unsigned videoRawSlot(uint64_t address,uint64_t base,unsigned span,
                            const unsigned *backing,unsigned slots,unsigned count,unsigned missing) {
    if (!span || address<base || (address-base)%span || (address-base)/span>=count) return ~0u;
    const unsigned page=unsigned((address-base)/span);
    unsigned found=~0u;
    for (unsigned i=0;i<slots;++i) if (backing[i]==page) {
        if (found!=~0u || (missing&(1u<<i))) return ~0u;
        found=i;
    }
    return found;
}
inline bool videoRawExtent(unsigned span,unsigned offset,unsigned bytes,unsigned expected,bool wide) {
    if (offset>span || bytes>span-offset || (wide && (offset&1))) return false;
    return !bytes || bytes==expected || bytes==((expected+4095u)&~4095u);
}
constexpr unsigned videoStorage(uint32_t r) {
    return videoRaw(r) ? sizeof(VideoRawView) : videoPixels(r);
}
constexpr unsigned videoConfigBytes(uint32_t r) { return r==VideoFHD?34:r==VideoSD?32:33; }
constexpr uint8_t videoFHDConfig[]={
    0,0,0,1,0x27,0x64,0,0x29,0xac,0x52,0x30,0x1e,0,0x89,0xf9,0x70,
    0x16,0xa0,0x40,0x40,0x46,0x15,0xaf,0x7b,0xe0,0x20,0,0,0,1,0x28,0xfe,9,0xcb
};
constexpr uint8_t videoUHDConfig[]={
    0,0,0,1,0x27,0x64,0,0x33,0xac,0x52,0x30,0x0f,0,0x10,0xfb,0x01,
    0x6a,0x04,0x04,0x04,0x61,0x5a,0xf7,0xbe,0x02,0,0,0,1,0x28,0xfe,9,0xcb
};
static_assert(sizeof videoFHDConfig==videoConfigBytes(VideoFHD));
static_assert(sizeof videoUHDConfig==videoConfigBytes(VideoUHD));
constexpr uint8_t videoHDConfig[]={
    0,0,0,1,0x27,0x64,0,0x1f,0xac,0x52,0x30,0x14,0x01,0x6e,0xc0,0x5a,
    0x81,0x01,0x01,0x18,0x56,0xbd,0xef,0x80,0x80,0,0,0,1,0x28,0xfe,0x09,0xcb
};
static_assert(sizeof videoHDConfig==videoConfigBytes(VideoHD));
struct VideoBatch {
    uint32_t count;
    uint32_t lengths[VideoFrames];
    uint32_t continued, final, decodeOrder, hevc, p010;
    uint32_t stream;
    uint32_t resolution;
    unsigned limit() const { return p010?4:videoGroup(resolution); }
    unsigned pictureBytes() const { return videoPixels(resolution)*(p010?2:1); }
};
constexpr unsigned VideoHeader = sizeof(VideoBatch);
struct VideoWindow {
    unsigned offsets[VideoFrames+2];
    unsigned returned, pictures;
    bool plan(const VideoBatch &b,unsigned room) {
        if (!b.count || b.count>b.limit()) return false;
        offsets[0]=0;
        offsets[1]=65536;
        unsigned left=videoBudget(b.resolution);
        for (unsigned i=0;i<b.count;++i) {
            if (!b.lengths[i] || b.lengths[i]>left) return false;
            left-=b.lengths[i];
            offsets[i+2]=offsets[i+1]+videoInputSpan(b.lengths[i]);
            if (offsets[i+2]>room) return false;
        }
        returned=b.continued?1u:0u;
        pictures=0;
        return true;
    }
    bool ready(unsigned count) const {
        return returned==(2u<<count)-1 && pictures==(1u<<count)-1;
    }
    // Only pictures from the preceding, fully consumed window are free.
    unsigned freeSurfaces(unsigned count,const unsigned *backing,unsigned slots) const {
        unsigned free=count==32 ? ~0u : (1u<<count)-1;
        for (unsigned i=0;i<slots;++i) free&=~(1u<<backing[i]);
        return free;
    }
};

// Iris H.264: independently align the four CABAC pipes and both MV fields.
struct VideoArena {
    uint32_t scratchSize, comvCount, comvSpan, binBytes, binSpan, streamOffset;
    uint32_t dpbOffset, dpbBytes, surfaceBytes, rawOffset, mappedBytes, poolBytes;
    static constexpr unsigned align(unsigned n,unsigned a) { return (n+a-1)&~(a-1); }
    // HEVC minimum coding blocks can be 8x8. Keep padding within the
    // 16x16 allocation grid; the visible crop and linear pitch do not change.
    static constexpr bool codedEdge(unsigned visible,unsigned coded,bool hevc) {
        return coded==visible || coded==align(visible,16) ||
               (hevc && coded==align(visible,8));
    }
    static constexpr unsigned field(unsigned mbWidth,unsigned rows,unsigned bytes) {
        return align(2*align(align(mbWidth*bytes,16)*rows,64),512);
    }
    static constexpr unsigned queueSize=0x400000, surfaces=9;
    static constexpr unsigned maxBytes=640u*1024*1024;
    // QC10C reference surfaces are not linear P010. Both planes have
    // independent 4 KiB-aligned data and 48x4 luma-equivalent metadata.
    static constexpr unsigned qc10Plane(unsigned w,unsigned h) {
        const unsigned meta=align((w+47)/48,64)*align((h+3)/4,16);
        const unsigned data=align((w*4+2)/3,256)*align(h,16);
        return align(meta,4096)+align(data,4096);
    }
    // Gen2 LINEAR_STRIDE_SCANLINE uses samples; DMA/IOSurface use bytes.
    static constexpr unsigned strideSamples(uint32_t r) { return align(r>>16,128); }
    static constexpr unsigned stride(uint32_t r,bool p010) {
        return strideSamples(r)*(p010?2:1);
    }
    static constexpr uint32_t hfiPlane(uint32_t r,bool chroma) {
        return (strideSamples(r)<<16) | (align(r&65535,32)/(chroma?2:1));
    }
    static constexpr unsigned linearBytes(uint32_t r,bool p010) {
        return stride(r,p010)*align(r&65535,32)*3/2;
    }
    static bool poolLayout(uint32_t r,bool p010,uint64_t base,uint64_t size,
                           uint64_t y,uint64_t uv,uint64_t yPitch,uint64_t uvPitch) {
        if (!videoSupported(r) || !videoRaw(r) || !base || size>UINT64_MAX-base ||
            y>size || ((base+y)&4095)) return false;
        const unsigned pitch=stride(r,p010);
        return yPitch==pitch && uvPitch==pitch && linearBytes(r,p010)<=size-y &&
               uv-y==pitch*align(r&65535,32) && uv>=y;
    }
    static constexpr unsigned rawCount(uint32_t r,bool p010=false) {
        // Keep all nine slots supplied until the final picture. The previous
        // pictures remain pinned for VT and cannot be given back to firmware.
        return videoRaw(r) ? surfaces+(p010?4:videoGroup(r))-1 : surfaces;
    }
    static VideoArena layout(uint32_t r,bool p010=false,bool hevc=false) {
        VideoArena v{};
        if (!videoSupported(r) || (p010 && !videoRaw(r))) return v;
        unsigned w=r>>16,h=r&65535, rows=(h+31)/32, mb=(w+15)/16;
        unsigned yuv=(hevc || p010?align(w,16):w)*align(h,16)*3/2;
        if (yuv<1280*736*3/2) yuv=1280*736*3/2;
        const bool large=r!=VideoSD && r!=VideoHD;
        v.scratchSize=large?0x400000:0x200000;
        // vpu20_4v 720p/1080p fit the smaller allocations. At UHD the
        // firmware reported 0x4f4700 required and only 0x3b5800 usable
        // on START. Preserve headroom for the internal suballocations.
        if (videoLarge(r))
            v.scratchSize=align(0x4f4700+(v.scratchSize-0x3b5800),0x200000);
        v.comvCount=r==VideoSD?4:7;
        // Reserve extra collocated-picture storage before the initial PSC.
        // Capacity and the count signalled to the firmware are independent.
        const unsigned capacity=large?10:v.comvCount;
        v.comvSpan=align((field(mb,rows,128)+field(mb,rows,4)+512)*capacity+512,0x200000);
        // Iris hfi_buffer_comv_h265d: 256 bytes per 16x16 block per
        // signalled picture, not AVC's pair of motion-vector fields.
        if (hevc || p010) {
            const unsigned picture=align(mb*((h+15)/16)*256,512);
            v.comvSpan=align(picture*v.comvCount+512,0x200000);
            if (videoLarge(r)) v.scratchSize=0x800000;
        }
        v.binBytes=(align(yuv/4,256)+align(3*yuv/4,256))*4;
        v.binSpan=align(v.binBytes,16384);
        v.streamOffset=queueSize+3*v.scratchSize+v.binSpan+v.comvSpan;
        v.dpbOffset=v.streamOffset+align(videoBudget(r)+(videoGroup(r)+1)*65536u,0x40000);
        // Reserve metadata headroom for the firmware's compressed reference pictures.
        v.surfaceBytes=align(stride(r,p010)*align(h,32)*3/2+0x10000,0x40000);
        v.dpbBytes=p010?align(qc10Plane(w,h)+qc10Plane(w,h/2)+0x10000,0x40000):v.surfaceBytes;
        v.rawOffset=v.dpbOffset+surfaces*v.dpbBytes;
        v.mappedBytes=v.rawOffset+rawCount(r,p010)*v.surfaceBytes;
        // Root plus up to two L2 tables: UHD now crosses IOVA 0x40000000.
        v.poolBytes=align((align(v.mappedBytes,0x200000)/0x200000+3)*4096,0x10000);
        return v;
    }
    // The HFI queue and its DMA mappings survive CLOSE. Size a reusable
    // aperture before PAS; only the active layout is cleared on a switch.
    static VideoArena reserve(uint32_t r,bool p010=false,bool hevc=false,bool full=false) {
        auto v=layout(r,p010,hevc);
        if (!v.mappedBytes) return v;
        unsigned tier=(full || videoLarge(r))?maxBytes:208u*1024*1024;
        if (tier>v.mappedBytes) v.mappedBytes=tier;
        v.poolBytes=align((align(v.mappedBytes,0x200000)/0x200000+3)*4096,0x10000);
        return v;
    }
};
static_assert(VideoArena::surfaces+VideoFrames-1<=32);

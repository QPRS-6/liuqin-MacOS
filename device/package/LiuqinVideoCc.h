// SM8475 VideoCC. Register offsets relative to 0xaaf0000.
#pragma once
#include <stdint.h>

namespace liuqin_video {
struct PowerReport {
    uint32_t stage, error, restoreError, on[4], off[4], before[3], requested[3], restored[3];
};

// Cape videocc-waipio: Lucid OLE PLL0, 19.2 MHz * 30, MVS0 RCG source 1.
// Change parents only while the firmware is stopped. A failed switch back
// must leave the parent and the power domains up.
template<class Read, class Write, class Delay>
bool withMvsClock(Read read, Write write, Delay delay, bool (*powered)(), volatile uint32_t *log)
{
    constexpr uint32_t lock=1u<<31, select=0x71f;
    const uint32_t mode=read(0), op=read(4), cfg=read(0x8004), user=read(0x18);
    log[0]=1; log[1]=mode; log[2]=read(0x10); log[3]=cfg;
    log[4]=read(0x80b8); log[5]=read(0x806c);
    if ((mode&(lock|1u|(1u<<20))) || op || (user&(1u<<25)) ||
        (cfg&0x700) || (read(0x8000)&1)) {
        log[0]=10;
        return powered();
    }
    constexpr uint32_t values[]={0x4444001e,0,7,5,0x20485699,0x00182261,0x82aa299c,0,3,0x9000,0x34};
    uint32_t saved[11];
    for (unsigned i=0;i<11;++i) saved[i]=read(0x10+i*4);
    auto wait=[&](unsigned reg,uint32_t mask,uint32_t bits) {
        for (unsigned i=0;i<500;++i) {
            delay(2);
            uint32_t v=read(reg);
            if (v!=UINT32_MAX && (v&mask)==bits) return true;
        }
        return false;
    };
    auto selectRoot=[&](uint32_t next) {
        write(0x8004,next);
        write(0x8000,read(0x8000)|1u);
        return wait(0x8000,1,0) && (read(0x8004)&select)==(next&select);
    };
    write(0,mode&~4u);
    for (unsigned i=0;i<11;++i) write(0x10+i*4,values[i]);
    write(0,mode|4u);
    write(4,1);
    const bool locked=wait(0,lock,lock);
    if (locked) write(0,mode|5u);
    log[6]=read(0);
    const bool switched=locked && selectRoot((cfg&~select)|0x101);
    log[7]=read(0x8004);
    log[0]=switched?2:locked?12:11;
    if (switched && !powered()) return false;
    if (locked && (!wait(0x8000,1,0) || !selectRoot(cfg))) { log[0]=13; return false; }
    write(0,mode|4u);
    write(4,0);
    write(0,mode&~4u);
    if (!wait(0,lock,0)) { log[0]=14; return false; }
    for (unsigned i=0;i<11;++i) write(0x10+i*4,saved[i]);
    write(0,mode);
    if (switched) { log[0]=3; return true; }
    return powered();
}

template<class Read, class Write, class Delay>
void exercise(Read read, Write write, Delay delay, PowerReport &report,
              bool (*powered)() = nullptr, volatile uint32_t *clockLog = nullptr)
{
    constexpr uint32_t mask = 0x80000000u;
    constexpr unsigned offsets[] = {0x80e4, 0x8114, 0x8130, 0x804c, 0x8064, 0x809c, 0x80b0};
    uint32_t original[7];
    for (unsigned i = 0; i < 7; ++i) {
        original[i] = read(offsets[i]);
        if (i < 3) report.before[i] = original[i];
        const bool domain = i == 3 || i == 5;
        if (original[i] == UINT32_MAX ||
            (domain && (original[i] & (mask | 3u)) != 1) ||
            ((i == 4 || i == 6) && (original[i] & (mask | 5u)) != mask)) {
            report.error = 100 + i;
            return;
        }
    }
    auto wait = [&](unsigned offset, uint32_t bits, uint32_t target) {
        for (unsigned tries = 0; tries < 500; ++tries) {
            delay(2);
            uint32_t reg = read(offset);
            if (reg != UINT32_MAX && (reg & bits) == target) return true;
        }
        return false;
    };
    unsigned touched = 0;
    for (unsigned i = 0; i < 7; ++i) {
        const bool domain = i == 3 || i == 5;
        const unsigned off = offsets[i];
        touched = i + 1;
        if (!(original[i] & 1) || domain)
            write(off, domain ? original[i] & ~1u : original[i] | 1u);
        // Cape videocc-waipio.c requests both critical clocks before registering
        // the branches. Their vote bit is not an acknowledgement. Check CLK_OFF
        // after both writes; keep the raw values distinct from domain evidence.
        if (i == 0) continue;
        if (i == 1) {
            for (unsigned j = 0; j < 2; ++j) {
                const bool running = wait(offsets[j], mask, 0);
                report.requested[j] = read(offsets[j]);
                if (!running && !report.error) report.error = j + 1;
            }
            if (report.error) break;
            report.stage = 2;
            continue;
        }
        // MVS0 uses BRANCH_HALT_SKIP: capture CLK_OFF separately from enable.
        const bool ready = wait(off, i == 6 ? 1u : mask | 1u, domain ? mask : 1u);
        if (i == 2) report.requested[i] = read(off);
        if (i >= 3) report.on[i-3] = read(off);
        if (!ready) { report.error = i + 1; break; }
        if (domain) {
            delay(2);
            write(off, read(off) | (1u << 11)); // RETAIN_FF_ENABLE
        }
        report.stage = i + 1;
    }
    if (report.stage == 7 && powered &&
        !(clockLog ? withMvsClock(read,write,delay,powered,clockLog) : powered())) {
        report.restoreError = 8; // shutdown unconfirmed: keep both domains powered
        return;
    }
    while (touched) {
        const unsigned i = --touched, off = offsets[i];
        const bool domain = i == 3 || i == 5;
        uint32_t bits = domain ? 0x801u : 1u;
        if (domain || !(original[i] & 1))
            write(off, (read(off) & ~bits) | (original[i] & bits));
        if (domain || i == 4) bits |= mask;
        if (!wait(off, bits, original[i] & bits)) {
            report.restoreError = i + 1;
            break; // do not remove the parent clock beneath a live child
        }
    }
    for (unsigned i = 0; i < 4; ++i) report.off[i] = read(offsets[3+i]);
    for (unsigned i = 0; i < 3; ++i) report.restored[i] = read(offsets[i]);
}
}

#include "../LiuqinVideoCc.h"
#include <cassert>
#include <map>

int main()
{
    for (unsigned fault : {0u,1u,2u,3u}) {
        static std::map<unsigned,uint32_t> regs;
        regs.clear();
        regs[0x8004]=0x100000;
        static unsigned calls;
        calls=0;
        uint32_t trace[8]={};
        bool ok=liuqin_video::withMvsClock([&](unsigned off){return regs[off];},
            [&](unsigned off,uint32_t v) {
                if (off==0) v=(v&0x7fffffff)|(regs[0]&0x80000000);
                if (off==4 && fault!=1) regs[0]=(regs[0]&0x7fffffff)|(v?0x80000000:0);
                if (off==0x8000 && !(fault==2 && calls)) v&=~1u;
                regs[off]=v;
            },[](unsigned){},[](){
                ++calls;
                if (regs[0x8004]&0x700) assert((regs[0]&0x80000005)==0x80000005 && regs[0x10]==0x4444001e);
                return regs[0x100]!=3;
            },(regs[0x100]=fault,trace));
        assert(calls==1);
        if (fault>=2) assert(!ok && (regs[0]&1));
        else assert(ok && !regs[0] && !regs[4] && regs[0x8004]==0x100000 && trace[0]==(fault?11:3));
    }
    for (unsigned stuck : {0u, 0x80e4u, 0x8114u, 0x8130u, 0x804cu, 0x8064u, 0x809cu, 0x80b0u}) {
        std::map<unsigned, uint32_t> regs = {{0x80e4,0},{0x8114,1},{0x8130,0},
            {0x804c,0x226001},{0x809c,0x226001},{0x8064,0x80000220},{0x80b0,0x80000220}};
        if (stuck == 0x8114) regs[stuck] = 0x80000000u;
        const auto initial = regs;
        liuqin_video::PowerReport r{};
        liuqin_video::exercise([&](unsigned off){ return regs.at(off); },
            [&](unsigned off, uint32_t val){
                if (off == stuck) return;
                if (off == 0x809c && !(val & 1)) assert(regs.at(0x8064) & 1);
                if (off == 0x804c && (val & 1)) assert(regs.at(0x809c) & 1);
                if (off == 0x804c || off == 0x809c)
                    val = (val & 0x7fffffff) | ((val & 1) ? 0 : 0x80000000u);
                if (off == 0x8064 || off == 0x80b0)
                    val = (val & 0x7fffffff) | ((val & 1) ? 0 : 0x80000000u);
                regs.at(off) = val;
            }, [](unsigned){}, r);
        if (stuck == 0x80e4) assert(r.requested[0] == 0 && r.stage == 7 && !r.error);
        else if (stuck == 0x8114) assert(r.error == 2 && !r.on[0]);
        else assert((stuck ? r.error != 0 : r.error == 0 && r.stage == 7));
        assert(!r.restoreError && regs == initial);
    }
}

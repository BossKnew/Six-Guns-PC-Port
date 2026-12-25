#pragma once
#include "cpu.hpp"
#include <bit>

namespace sg {
// The guest mixer advances a Q14 cursor in a ring of PCM blocks. Stage
// all reads before committing. Rollover, overlap or a short input must
// leave the destination untouched for the original callback.
struct MixBlock {
    std::vector<std::int16_t> input;
    std::vector<u32> output;
    u64 object{},cursor{},scratch{},destination{},src{};
    u32 position{},fraction{},delivered{},step{},bytes{};

    static bool disjoint(u64 a,u64 n,u64 b,u64 m) {
        return n<=~u64{}-a && m<=~u64{}-b && (a+n<=b || b+m<=a);
    }
    // ARM MUL wraps at 32 bits before the arithmetic shift.
    static u32 scaled(u32 a,u32 b) {return u32(std::bit_cast<std::int32_t>(a*b)>>14);}

    bool validSource(const Cpu& cpu,u64 source,u64 dest,u32 frames,u32 frameBytes) const {
        return frames && frames<=4096 && source && dest &&
               cpu.load<u32>(source+0x7c)==1 && cpu.load<u32>(source+0x88)==frameBytes;
    }
    bool prepareBlock(const Cpu& cpu,u64 source,u64 dest,u32 frames,u32 frameBytes) {
        step=cpu.load<u32>(source+0x6c);
        const auto index=cpu.load<u32>(source+0x78);
        if(index>=cpu.load<u32>(source+0x70) || index>4095 || !step || step>65536) return false;
        cursor=cpu.load<u64>(source+0x90)+index*32;
        if(cpu.load<u8>(cursor+24)) return false;
        fraction=cpu.load<u32>(cursor+16);
        position=cpu.load<u32>(cursor+20);
        // Both paths require stereo-sized scratch capacity including the
        // three lookahead frames. Mono only copies two bytes per input frame.
        const auto samples=(step*frames>>14)+3;
        bytes=samples*frameBytes;
        const auto work=cpu.load<u64>(0x319a1868);
        if(!work || cpu.load<u32>(work)<samples*4 || fraction>=16384 ||
           u64(position)*frameBytes+bytes>=cpu.load<u32>(cursor+8)) return false;
        scratch=cpu.load<u64>(work+8);
        src=cpu.load<u64>(cursor)+u64(position)*frameBytes;
        if(!scratch || !disjoint(src,bytes,scratch,bytes) || !disjoint(src,bytes,dest,frames*8) ||
           !disjoint(scratch,bytes,dest,frames*8)) return false;
        object=source;destination=dest;
        delivered=cpu.load<u32>(source+0x84)+bytes;
        return true;
    }
    void readSamples(const Cpu& cpu,u32 frames) {
        input.resize(bytes/2);
        output.resize(frames*2);
        fetchArray(cpu,src,input);
        fetchArray(cpu,destination,output);
    }
    bool equal(const Cpu& cpu) const {
        return cpu.equalsBytes(scratch,raw(input)) && cpu.equalsBytes(destination,raw(output)) &&
            fraction==cpu.load<u32>(cursor+16) && position==cpu.load<u32>(cursor+20) &&
            delivered==cpu.load<u32>(object+0x84);
    }
    void commit(Cpu& cpu) const {
        cpu.put(scratch,raw(input));
        cpu.store<u32>(cursor+16,fraction);
        cpu.store<u32>(cursor+20,position);
        cpu.store<u32>(object+0x84,delivered);
        cpu.put(destination,raw(output));
    }
};

// Only the stereo path requires a constant gain for the entire block.
struct StereoMix : MixBlock {
    u32 gain{};
    bool prepare(const Cpu& cpu,u64 source,u64 dest,u32 frames) {
        if(!validSource(cpu,source,dest,frames,4) || !cpu.load<u8>(source+0x50)) return false;
        gain=cpu.load<u32>(source+0x58);
        if(gain!=cpu.load<u32>(source+0x54) || !prepareBlock(cpu,source,dest,frames,4)) return false;
        readSamples(cpu,frames);
        for(u32 i=0;i<frames;++i,fraction+=step) {
            const auto j=(fraction>>14)*2;
            for(u32 c=0;c<2;++c) {
                const int a=input[j+c],b=input[j+c+2];
                const int sample=a+(((b-a)*int(fraction&16383))>>14);
                output[2*i+c]+=scaled(u32(sample),gain);
            }
        }
        position+=fraction>>14;fraction&=16383;
        return true;
    }
    bool equal(const Cpu& cpu) const {
        return MixBlock::equal(cpu) && gain==cpu.load<u32>(object+0x58);
    }
};

// Complete, contiguous mono PCM buffers only. Spatial attenuation and pan
// remain guest calls. Preserve wrapping Q14 products in the sample loop.
struct MonoMix : MixBlock {
    using Pair=std::array<u32,2>;
    Pair gains{};
    bool prepare(Cpu& cpu,u64 source,u64 dest,u32 frames,u64 pan) {
        if(!validSource(cpu,source,dest,frames,2) || !prepareBlock(cpu,source,dest,frames,2)) return false;
        auto vol=cpu.load<u32>(source+0x54);
        vol=scaled(vol,u32(cpu.call(0x31322a04,{source})));
        vol=scaled(vol,u32(cpu.call(0x31322c2c,{source})));
        cpu.call(0x31322d94,{source,pan,pan+4});
        Pair target=cpu.load<Pair>(pan);
        for(auto& g:target) g=scaled(g,vol);
        gains=cpu.load<u8>(source+0x50)?cpu.load<Pair>(source+0x58):target;
        const auto ramp=std::clamp(std::bit_cast<int>(cpu.load<u32>(source+0x4c)),0,int(frames));
        Pair inc{};
        if(ramp) for(int ch=0;ch<2;++ch)
            inc[ch]=u32(std::bit_cast<int>(target[ch]-gains[ch])/ramp);
        readSamples(cpu,frames);
        for(u32 i=0;i<frames;++i,fraction+=step) {
            const auto j=fraction>>14;
            const int lo=input[j],hi=input[j+1];
            const int sample=lo+(((hi-lo)*int(fraction&16383))>>14);
            for(u32 ch=0;ch<2;++ch) {
                if(i<u32(ramp)) gains[ch]+=inc[ch];
                output[i*2+ch]+=scaled(u32(sample),gains[ch]);
            }
        }
        if(inc[0] || inc[1]) gains=target;
        position+=fraction>>14;fraction&=16383;
        return true;
    }
    bool equal(const Cpu& cpu) const {
        return MixBlock::equal(cpu) && cpu.load<u8>(object+0x50)==1 &&
            cpu.load<Pair>(object+0x58)==gains;
    }
    void commit(Cpu& cpu) const {
        MixBlock::commit(cpu);
        cpu.store<u8>(object+0x50,1);
        cpu.store(object+0x58,gains);
    }
};}

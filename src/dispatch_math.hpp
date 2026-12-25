#pragma once
#include "cpu.hpp"
#include <cmath>

namespace sg::dispatch {
using Vec=std::array<float,3>;
using Quat=std::array<float,4>;

// Match the order of FMUL and FNMSUB in TVector3D<float>::CrossProduct,
// including the rounded second product. This image uses v cross q first.
inline Vec rotate(const Quat& q,const Vec& v) {
    auto cross=[&](const Vec& a) {
        return Vec{std::fma(a[1],q[2],-(q[1]*a[2])),
                   std::fma(q[0],a[2],-(a[0]*q[2])),
                   std::fma(a[0],q[1],-(q[0]*a[1]))};
    };
    const auto uv=cross(v),uuv=cross(uv);
    Vec result;
    for(int i=0;i<3;++i) result[i]=(v[i]+uv[i]*(q[3]+q[3]))+uuv[i]*2.f;
    return result;
}

// Chest::Update's dormant state reads the player position, advances a
// signed timer and may call the respawn routine. The remote/expired case
// must reach the original entry with the old timer intact.
inline bool dormantChest(Cpu& cpu,u64 a) {
    if(!cpu.load<u8>(a+0x1f0)) return true;
    if(cpu.load<u32>(a+0x1ec)!=~0u) return false;
    const auto mgr=cpu.load<u64>(cpu.load<u64>(0x31998458));
    if(!mgr) return false;
    const auto info=cpu.load<u64>(mgr+0x70);
    if(!info) return false;
    const auto player=cpu.load<u64>(info+0x388);
    if(!player || cpu.load<u64>(cpu.load<u64>(player)+0x178)!=0x30a4396c) return false;
    const auto app=cpu.load<u64>(cpu.load<u64>(0x3199f270));
    if(!app) return false;
    const u32 elapsed=cpu.load<u32>(a+0x1e8)+cpu.load<u32>(app+24);
    if(std::int32_t(elapsed)>cpu.load<std::int32_t>(a+0x268)) {
        auto driver=cpu.load<u64>(player+0xa50);
        const auto source=cpu.load<u64>(a+0x48),dest=cpu.load<u64>((driver?driver:player)+0x48);
        if(!source || !dest) return false;
        auto p=cpu.load<Vec>(source),q=cpu.load<Vec>(dest);
        const float x=p[0]-q[0],y=p[1]-q[1],z=p[2]-q[2];
        const float sq=std::fma(z,z,std::fma(y,y,x*x));
        if(!std::isfinite(sq) || sq>cpu.load<float>(0x313d837c)) return false;
    }
    cpu.store(a+0x1e8,elapsed);
    return true;
}

// The caller has completed its own velocity integration. See 0x9f38a8:
// x21=count, x22=index, x28=vector, x19=self, fp-160=position and
// fp-164=radius+0.1. Only advance over a prefix with no observable effects.
// Never keep an actor pointer past a guest callback.
struct Elastic {
    static constexpr u64 npc=0x318f1400,player=0x318f1960,vehicle=0x318f2820;
    static bool candidateCanBeIgnored(const Cpu& cpu,u64 obj,u64 self,const Vec& origin,float radius,bool evading) {
        auto vt=cpu.load<u64>(obj);
        // Only these exact vtables have pure ID and collision predicates.
        if(vt!=npc && vt!=player && vt!=vehicle) return false;
        if(obj==self || cpu.load<u16>(obj+0x4e4)!=0) return true;
        if(vt==npc && cpu.load<u32>(obj+0x488)==12 && cpu.load<u32>(obj+0xa70)==4) return true;
        const auto flags=cpu.load<u32>(obj+32);
        if(!(flags&16)) return true;
        if(flags&128) return false;
        if(flags&64) return true;
        if((flags&4) || (evading && cpu.load<u32>(obj+0x86c)!=2)) return true;
        if(vt!=vehicle && cpu.load<u64>(obj+0xa50)) return true;
        auto pos=cpu.load<u64>(obj+0x48);
        auto shape=cpu.load<u64>(obj+0x558);
        if(!pos || !shape) return false;
        const Vec other=cpu.load<Vec>(pos);
        const float limit=radius+(cpu.load<float>(shape+0xa0)+0.1f);
        const float x=other[0]-origin[0],y=other[1]-origin[1],z=other[2]-origin[2];
        // GetLength promotes the three rounded float deltas to double.
        const double square=std::fma(double(z),double(z),
                                    std::fma(double(y),double(y),double(x)*x));
        return std::isfinite(square) && std::isfinite(limit) && float(std::sqrt(square))>limit;
    }
    static u64 prefix(const Cpu& cpu,u64 self,u64 head,u64 count,u64 first,u64 current,
                      u64 fp,bool evading) {
        if(!self || !head || first>=count || count>4096 || fp<164) return 0;
        const auto range=cpu.load<std::array<u64,2>>(head);
        if(!range[0] || range[1]-range[0]!=8*count ||
           cpu.load<u64>(range[0]+8*first)!=current) return 0;
        // IsInCover can initialize a singleton. Its first call must be native
        // guest code. Once constructed, its getters only read local state.
        const u64 manager=cpu.load<u64>(0x3199c3a8);
        if(!manager || !cpu.load<u64>(manager)) return 0;
        auto origin=cpu.load<Vec>(fp-160);
        const float radius=cpu.load<float>(fp-164);
        u64 i=first;
        for(;i<count;++i) {
            auto obj=cpu.load<u64>(range[0]+8*i);
            if(!obj || !candidateCanBeIgnored(cpu,obj,self,origin,radius,evading)) break;
        }
        return i-first;
    }
};
}
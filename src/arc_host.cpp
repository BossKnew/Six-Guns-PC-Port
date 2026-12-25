#include "arc_host.hpp"
#include "dispatch_math.hpp"
#include "math.inc"
#include <arm64_context.h>
#include "arc_targets.inc"
#include <mutex>
#include <execution>
#include <thread>

namespace sg::arc {
namespace {
#include "visibility.inl"
constexpr u64 base=0x30000000;
struct Route {const char* name;const char* symbol;u32 pc,first;};
struct Entry {unsigned route,pc;};
struct Counts {u64 calls{},resumes{},direct{},delegated{},completed{},skips{},tails{};};
struct Totals {u64 lookup{},linked{},flags{},ps{},text{},time{};};
thread_local Totals totals{};
thread_local bool traceCallbacks{};
thread_local std::unordered_map<u64,u64> delegates,updateKinds;
static_assert(std::size(arcTargets)==std::size(aot::arcLeaves));

bool enabled() {
    static const bool on=hostOption("SG_ARC")!="off";
    return on;
}

#include "arc_scene.inl"
#include "arc_callbacks.inl"

// These audited library entries see local data only. Guest pointers remain
// integers at all other times and can be dereferenced only via Cpu.
static bool inlineChild(Cpu& cpu,Arm64Ctx* c,u32 rva,u64 target,Counts& count) {
    auto& a=c->x[0];
    if(useCallbacks() && callbackChild(cpu,c,rva,target)) {++count.direct;return true;}
    switch(rva) {
    case 0xb7c130: {
        // IsShouldLocatedInMostWantedSection is a pair of scalar queries.
        // Always re-read the item after a UI callback can have rebuilt it.
        const auto item=cpu.load<u64>(cpu.load<u64>(a+8));
        a=(cpu.load<u8>(item+0x16d)&1) || cpu.load<u32>(item+0x170)!=0;
        break;
    }
    case 0x9f913c: {
        std::array<u32,7> app{};
        app[6]=cpu.load<u32>(a+24);
        c->x[0]=reinterpret_cast<u64>(app.data());
        fn0_9f913c(c);
        ++totals.time;break;
    }
    case 0x124b78c:
        if(!allMeshesCurrent(cpu,a,u32(c->x[1]))) return false;
        a=0;++level.retired;break;
    case 0x124f1b8:cpu.store(a,cpu.load<u64>(c->x[1]));break;
    case 0x124f1d8:a=0;break;
    case 0x124f3cc:a=cpu.load<u64>(a)!=cpu.load<u64>(c->x[1]);break;
    case 0x124f3e8:{
        const auto link=cpu.load<u64>(cpu.load<u64>(a)+0x30);
        cpu.store(a,link?link-0x30:0);
        break;
    }
    case 0x124f374:case 0x124f3e0:case 0x124f3c0:a=cpu.load<u64>(a);break;
    case 0xa5a984:a+=0x128;break;
    case 0xb116d0:a+=0xf8;break;
    case 0xa5ce7c: case 0xb12230:a=cpu.load<u64>(a+16)>>3;break;
    case 0xb1222c: case 0xb12244:
        a=cpu.load<u64>(cpu.load<u64>(a+8)+u64(u32(c->x[1]))*8);break;
    case 0xce4d84: {
        const auto p=cpu.load<u64>(a+0x30);
        if(p) {
            std::array<u8,25> system{};
            system[24]=cpu.load<u8>(p+24);
            a=reinterpret_cast<u64>(system.data());
            fn0_a5ac98(c);++totals.ps;
        } else a=0;
        break;
    }
    case 0xb12248:
        if(cpu.load<u8>(a+20)) return false;
        ++count.skips;break;
    case 0: {
        if(target==base+0xb47944) a=cpu.load<u8>(a+0x29);
        else if(target==base+0xab2044 && c->x[30]==base+0xb0bea0) {
            if(!level.unchanged(cpu,c,a)) {++level.changing;return false;}
        } else if(target==base+0xab5804 && c->x[30]==base+0xb0c4e0) {
            if(!level.draw(cpu,a)) return false;
        } else if(target==base+0xabbe38 && c->x[30]==base+0xb0bea0) {
            if(!LevelBatch::noEffects(cpu,a,cpu.load<u32>(a+32))) return false;
            ++count.skips;
        } else if(target==Cpu::gates+40 || target==base+0xa43a54 || target==base+0xabc1b4) {
            const auto flags=cpu.load<u32>(a+32);
            if((flags&16) && ((flags&128) || cpu.load<u64>(cpu.load<u64>(a)+0x88)!=base+0x9fca98)) return false;
            std::array<u32,9> local{};
            local[8]=flags;
            a=reinterpret_cast<u64>(local.data());
            c->x[1]=16;
            fn0_9ff6dc(c);
            ++totals.flags;
        } else if(target>=base+0x880000 && target<base+0x13c3000 &&
                  !(target&3) && cpu.load<u32>(target)==0xd65f03c0) ++count.skips;
        else return false;
        break;
    }
    default:return false;
    }
    ++count.direct;return true;
}

#include "arc_flows.inc"
static_assert(std::size(entries)*8<=Cpu::gates+Cpu::gateSize-Cpu::arcBase);
}

bool active() {return enabled();}
bool callbacks() {return useCallbacks();}
bool dispatchEnabled() {
    static const bool on=hostOption("SG_DISPATCH")!="off";
    return on && useCallbacks();
}
u64 originalReturn(u64 lr) {
    if(lr<Cpu::arcBase || lr>=Cpu::arcBase+8*std::size(entries) || (lr&7)) return lr;
    return base+entries[(lr-Cpu::arcBase)/8].pc;
}
void allowLeaf(u64 gate) {
    if(gate>=Cpu::gates && gate<Cpu::arcBase && !(gate&7))
        verifiedServices[(gate-Cpu::gates)/8]=true;
}
void initialize(Cpu& cpu) {
    totals={};level={};drawBatch={};cb={};verifiedServices.reset();
    traceCallbacks=hostOption("SG_CALLBACKS_TRACE")=="1";
    delegates.clear();updateKinds.clear();
    for(auto& x:stats) x={};
    for(size_t i=0;i<std::size(entries);++i)
        cpu.leafGates[(Cpu::arcBase-Cpu::gates)/8+i]=true;
    std::cout<<format("STATIC_ROUTES enabled={} routes={} continuations={}\n",
        enabled(),std::size(routes),std::size(entries)-std::size(routes));
}

u64 bind(u64 pc,string_view key) {
    if(!dispatchEnabled() && (pc==base+0x9dd29c || pc==base+0xa45414 || pc==base+0xb42bb8)) return 0;
    if(!useCallbacks() && (pc==base+0xb125e0 || pc==base+0xa45200 || pc==base+0xcd894c || pc==base+0xb7da54)) return 0;
    if(enabled()) for(auto& path:routes)
        if(pc==base+path.pc && key==path.symbol) return Cpu::arcBase+8*path.first;
    return 0;
}

u64 resume(Cpu& cpu,u64 address) {
    const auto slot=unsigned((address-Cpu::arcBase)/8);
    require(slot<std::size(entries),"invalid flow continuation");
    const auto& entry=entries[slot];
    const auto& path=routes[entry.route];
    auto& stat=stats[entry.route];
    if(slot==path.first) ++stat.calls;else ++stat.resumes;
    // Each resume reconstructs its context from the guest's own stack and
    // registers. No suspended host stack, thread affinity or saved pointers.
    Arm64Ctx state{};
    constexpr int live[]={0,1,2,3,4,5,6,7,8,9,10,19,20,21,22,23,24,25,26,27,28};
    const bool direct=cpu.readIntegerState(state.x,state.sp);
    if(!direct) {
        for(int r:live) state.x[r]=cpu.reg(UC_ARM64_REG_X0+r);
        state.x[29]=cpu.reg(UC_ARM64_REG_FP);
        state.x[30]=cpu.reg(UC_ARM64_REG_LR);
        state.sp=cpu.reg(UC_ARM64_REG_SP);
    }
    if(slot!=path.first) state.x[30]=base+entry.pc;
    const auto next=execute(cpu,&state,slot);
    if(traceCallbacks && state.x[30]>=Cpu::arcBase && state.x[30]<Cpu::arcBase+8*std::size(entries)) {
        const auto from=entries[(state.x[30]-Cpu::arcBase)/8].pc;
        auto& calls=delegates[(u64(from)<<32)|u32(next)];
        if(++calls==16384 || calls%262144==0)
            std::cout<<format("ARC_BUSY site={:x} target={:x} calls={}\n",from,next,calls)<<std::flush;
    }
    if(direct) cpu.writeIntegerState(state.x,state.sp);
    else {
        for(int r:live) cpu.set(UC_ARM64_REG_X0+r,state.x[r]);
        cpu.set(UC_ARM64_REG_FP,state.x[29]);
        cpu.set(UC_ARM64_REG_LR,state.x[30]);
        cpu.set(UC_ARM64_REG_SP,state.sp);
    }
    return cpu.forward(next);
}

u64 leaf(unsigned i,void* a,void* b,bool checking) {
    if(!enabled()) return aot::executeArc(i,a,b);
    alignas(16) u8 stack[32]{};
    Arm64Ctx ctx{};
    ctx.x[0]=reinterpret_cast<u64>(a);ctx.x[1]=reinterpret_cast<u64>(b);
    ctx.sp=reinterpret_cast<u64>(stack+sizeof(stack));
    arcTargets[i](&ctx);
    if(checking) ++totals.lookup;else ++totals.linked;
    return ctx.x[0];
}
u32 utf8(const u8* text,u32& used) {
    const u8* current=text;
    Arm64Ctx ctx{};
    ctx.x[0]=reinterpret_cast<u64>(&current);
    fn0_d02a40(&ctx);
    used=u32(current-text);
    ++totals.text;
    return u32(ctx.x[0]);
}

void report() {
    std::cout<<format("ARC_CALLBACKS enabled={} npc={} vehicle={} hidden={} plants={} zones={} plantTicks={} timers={} models={} items={} rejected={} collections={} refs={} names={} saves={} service={} quests={} particles={} buttonInit={} buttonGrid={}\n",
        useCallbacks(),cb.npc,cb.vehicle,cb.hidden,cb.plants,cb.zones,cb.plantTicks,cb.timers,cb.models,cb.items,cb.rejected,cb.collections,cb.refs,cb.names,cb.saves,cb.service,cb.quests,cb.particles,cb.buttonInit,cb.buttonGrid);
    std::cout<<format("ARC_DRAW batches={} tasks={} workers={} consumed={} writes={}\n",
        drawBatch.batches,drawBatch.tasks,drawBatch.workers,drawBatch.consumed,drawBatch.writes);
    std::cout<<format("ARC_DISPATCH enabled={} chests={} quests={} triggers={} emptySave={} arrays={} pointers={} widgets={}\n",
        dispatchEnabled(),cb.chests,cb.questIdle,cb.triggers,cb.emptySave,cb.arrays,cb.pointers,cb.allocated);
    for(auto [key,calls]:updateKinds) if(calls>128)
        std::cout<<format("ARC_KIND fn={:x} state={:x} calls={}\n",key>>32,u32(key),calls);
    for(auto [key,calls]:delegates)
        std::cout<<format("ARC_CHILD site={:x} target={:x} calls={}\n",key>>32,u32(key),calls);
    std::cout<<format("ARC_SCENE batches={} tasks={} workers={} accepted={} inspected={} updated={} rendered={} retired={} changed={}\n",
        level.batches,level.tasks,level.helpers,level.accepted,level.inspected,level.staticUpdates,level.staticDraws,level.retired,level.changing);
    std::cout<<format("ARC_CALLS dispatch={} linked={} flags={} particles={} text={} clock={}\n",
        totals.lookup,totals.linked,totals.flags,totals.ps,totals.text,totals.time);
    for(size_t i=0;i<std::size(routes);++i) {
        const auto& s=stats[i];
        std::cout<<format("ARC_FLOW {} calls={} resumes={} inline={} guest={} returns={} skipped={} tails={}\n",
            routes[i].name,s.calls,s.resumes,s.direct,s.delegated,s.completed,s.skips,s.tails);
    }
}
}

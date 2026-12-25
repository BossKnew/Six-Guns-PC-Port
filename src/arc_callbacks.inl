// Bound to the pinned ARM64 image only. A miss must leave every guest byte
// untouched, so a child is always safe to run at its original entry.
struct CallbackCounts {
    u64 particles{},quests{},npc{},vehicle{},plants{},zones{},plantTicks{},timers{},models{},
        items{},rejected{},collections{},refs{},names{},saves{},service{},hidden{},buttonInit{},buttonGrid{},chests{},questIdle{},triggers{},emptySave{},arrays{},pointers{},allocated{};
};
static thread_local CallbackCounts cb;
static thread_local std::bitset<Cpu::gateSize/8> verifiedServices;
static bool useCallbacks() {
    static const bool value=hostOption("SG_CALLBACKS")!="off";
    return value && enabled();
}
static bool service(Cpu& cpu,Arm64Ctx* c,u64 target) {
    const auto gate=cpu.serviceTarget(target);
    if(gate<Cpu::gates || gate>=Cpu::arcBase || (gate&7) ||
       !verifiedServices[(gate-Cpu::gates)/8] || !cpu.leafGates[(gate-Cpu::gates)/8])
        return false;
    // This small allowlist accepts only nonblocking integer services. The
    // host's ordinary validation runs first, outside the fast path.
    for(int i=0;i<3;++i) cpu.set(UC_ARM64_REG_X0+i,c->x[i]);
    cpu.set(UC_ARM64_REG_LR,c->x[30]);
    u64 value{};
    if(!cpu.callVerifiedLeaf(gate,value)) return false;
    c->x[0]=value;
    ++cb.service;
    return true;
}
// The render list is ordered. Worker threads can classify contiguous runs of
// non-animated models, but only the owner may update a shared model's rim or
// clear a vehicle flag. A dynamic callback invalidates every later result.
struct DrawBatch {
    struct Draw { u64 rim{},reset{};u8 value{}; };
    u64 batches{},tasks{},workers{},consumed{},writes{};
    std::array<Draw,1536> result{};
    std::array<u64,1536> objects{};
    void extend(Cpu& cpu,Arm64Ctx* c) {
        const auto first=u32(c->x[20]);
        if((first&31) || !first || first>32768) return;
        auto v=cpu.load<std::array<u64,2>>(c->x[19]+0x250);
        if(v[1]-v[0]>8*32768 || (v[1]-v[0])%8 || (v[1]-v[0])/8<first+96) return;
        const bool adaptive=dispatchEnabled();
        const auto n=std::min<size_t>(adaptive?result.size():768,(v[1]-v[0])/8-first);
        if(!cpu.kernelRead(v[0]+8ull*first,{reinterpret_cast<u8*>(objects.data()),n*8})) return;
        const LevelBatch::Span mem{cpu};
        u64 holder{},game{},aim{},hideA{},hideB{};u8 h1{},h2{};
        if(!mem.read(base+0x1998868,holder) || !mem.read(holder,game) || !game ||
           !mem.read(game+0x2b0,aim) || !mem.read(base+0x199fd00,hideA) ||
           !mem.read(base+0x19997e8,hideB) || !mem.read(hideA,h1) || !mem.read(hideB,h2)) return;
        // Capture the owner's array. Accessing the thread_local variable
        // inside a worker would consult that worker's unrelated scene.
        const auto* entities=objects.data();
        const auto classify=[&](size_t i) noexcept {
            const u64 obj=entities[i];
            std::array<u64,5> head;
            u64 fn{},model{},check{};
            if(!mem.read(obj,head) || !head[0] || !mem.read(head[0]+0x130,fn)) return false;
            const auto flags=u32(head[4]);
            Draw d{};
            if(fn==base+0xa20bf0 || fn==base+0xa49428) {
                if(fn!=base+0xa20bf0 || !(h1|h2)) {
                    if(!(flags&64) || !mem.read(obj+0x130,model) || !model) return false;
                    d.rim=model+0xd9;
                    if(fn==base+0xa49428) d.reset=obj+0xc78;
                }
            } else if(fn==base+0xab5804 || fn==base+0xac9d80) {
                if(!(flags&64)) {
                    if((flags&128) || !mem.read(head[0]+0x88,check) || check!=base+0x9fca98 ||
                       !mem.read(obj+0x130,model)) return false;
                    if(model) {
                        if(!mem.read(model+0x100,check) || check) return false;
                        d.rim=model+0xd9;
                    }
                }
            } else return false;
            d.value=u8(aim==obj);
            result[i]=d;
            return true;
        };
        size_t kept=0;
        const auto probe=adaptive?(n<1024?n:size_t(256)):(n<384?n:size_t(96));
        while(kept<probe && classify(kept)) ++kept;
        if(kept==probe && kept<n) {
            struct Part {size_t begin,end,done;bool helper;};
            std::array<Part,3> parts{};
            const auto count=std::min<size_t>(parts.size(),1+(n-kept)/(adaptive?512:256));
            for(size_t j=0;j<count;++j) parts[j]={kept+(n-kept)*j/count,kept+(n-kept)*(j+1)/count};
            const auto owner=std::this_thread::get_id();
            std::for_each(std::execution::par,parts.begin(),parts.begin()+count,[&](Part& part) noexcept {
                part.helper=std::this_thread::get_id()!=owner;
                for(auto i=part.begin;i<part.end && classify(i);++i) ++part.done;
            });
            ++batches;tasks+=count;
            for(auto& p:parts) {
                workers+=p.helper;
                if(p.begin==kept) kept+=p.done;
            }
        }
        for(size_t i=0;i<kept;++i) {
            const auto& d=result[i];
            if(d.rim) {cpu.store<u8>(d.rim,d.value);++writes;}
            if(d.reset) {cpu.store<u8>(d.reset,0);++writes;}
        }
        c->x[20]=first+kept;
        consumed+=kept;
    }
};
static thread_local DrawBatch drawBatch;
static bool actorDraw(Cpu& cpu,u64 a,bool vehicle) {
    if(!vehicle && (cpu.load<u8>(cpu.load<u64>(base+0x199fd00)) ||
                    cpu.load<u8>(cpu.load<u64>(base+0x19997e8)))) {
        ++cb.hidden;return true;
    }
    // NPC and Vehicle both set the aiming rim *before* testing visibility.
    if(!(cpu.load<u32>(a+32)&64)) return false;
    const auto model=cpu.load<u64>(a+0x130);
    const auto game=cpu.load<u64>(cpu.load<u64>(base+0x1998868));
    if(!model || !game) return false;
    cpu.store<u8>(model+0xd9,u8(cpu.load<u64>(game+0x2b0)==a));
    if(vehicle) {cpu.store<u8>(a+0xc78,0);++cb.vehicle;}
    else ++cb.npc;
    return true;
}
static bool spawnIdle(Cpu& cpu,u64 a) {
    if(cpu.load<u8>(a+0xe1)) return false;
    if(!cpu.load<u8>(a+0xe3)) return !cpu.load<u8>(a+0xdd);
    const auto n=cpu.load<u32>(a+0x13c);
    if(!n || n>1024) return false;
    const auto actors=cpu.load<u64>(a+0x150);
    if(!actors) return false;
    for(u32 i=0;i<n;++i) {
        const auto obj=cpu.load<u64>(actors+8*i);
        if(obj && !cpu.load<std::uint16_t>(obj+0x4e4)) return true;
    }
    return false;
}
// QuestStep::IsWaitingForCollect is a read-only search of live quest
// collections. Never memoize quest state across scripts or between frames.
static int forQuest(Cpu& cpu,u64 def) {
    auto head=cpu.load<u64>(base+0x199f200);
    if(!head) return -1;
    auto range=cpu.load<std::array<u64,2>>(head);
    if(range[1]-range[0]>4096*8 || ((range[1]-range[0])&7)) return -1;
    auto item=cpu.load<u64>(def+0x88);
    for(auto p=range[0];p<range[1];p+=8) {
        auto collection=cpu.load<u64>(cpu.load<u64>(p)+0x80);
        if(!collection) return -1;
        auto n=cpu.load<u32>(collection+0x70);
        if(n>4096) return -1;
        auto list=cpu.load<u64>(collection+0x78);
        for(u32 i=0;i<n;++i)
            if(cpu.load<u64>(list+8*i)==item) return 1;
    }
    return 0;
}
static bool particleIdle(Cpu& cpu,u64 a) {
    const auto flags=cpu.load<u32>(a+32);
    if(!LevelBatch::noEffects(cpu,a,flags) || cpu.load<u64>(a+0xc8)) return false;
    const auto system=cpu.load<u64>(a+0xb8);
    if(!system || (cpu.load<u16>(system+0x18)&0x101)) return false;
    auto day=cpu.load<u64>(cpu.load<u64>(base+0x199bcb0));
    // For an already disabled effect, a matching time-of-day switch avoids
    // resetting or updating the system. Animation and attachment stay live.
    return day && !(cpu.load<u8>(a+((cpu.load<u8>(day)&1)?0xa8:0xa9))&1);
}
static bool plantUpdate(Cpu& cpu,Arm64Ctx* c,u64 a) {
    const auto state=cpu.load<u32>(a+0x1c4);
    u32 elapsed=0;
    bool timer=false;
    if(state<=1) {
        const auto def=cpu.load<u64>(a+0x1c8);
        if(!def) return false;
        const bool single=(cpu.load<u8>(def+0x91)&1)!=0;
        if(state==1) {
            if(!(cpu.load<u32>(a+32)&64)) return false;
            if(!single && forQuest(cpu,def)!=1) return false;
        } else {
            if(single) return false;
            timer=cpu.load<u8>(a+0x1d4)!=0;
            if(timer) {
                const auto app=cpu.load<u64>(cpu.load<u64>(base+0x199f270));
                if(!app) return false;
                elapsed=cpu.load<u32>(a+0x1d0)+cpu.load<u32>(app+24);
                if(std::int32_t(elapsed)>=std::int32_t(cpu.load<u32>(def+0x80))) {
                    if(forQuest(cpu,def)!=0) return false;
                    ++cb.quests;
                }
            }
        }
    }
    if(!level.unchanged(cpu,c,a)) return false;
    if(timer) {cpu.store(a+0x1d0,elapsed);++cb.timers;}
    ++cb.plantTicks;return true;
}
// Distinct from Model::UnloadUnused. ModelBase owns groups of mesh pointers,
// not the per-instance mesh bindings. A single eviction must run on ARM64.
static bool baseCurrent(Cpu& cpu,u64 obj,u32 age) {
    auto v=cpu.load<std::array<u64,2>>(obj+0xf8);
    auto bytes=v[1]-v[0];
    if(bytes>40*4096 || bytes%40) return false;
    if(!bytes) return true;
    const auto sys=cpu.load<u64>(cpu.load<u64>(base+0x199b600));
    if(!sys) return false;
    const auto frame=cpu.load<u32>(cpu.load<u64>(sys+8)+0x4c);
    for(u64 p=v[0];p<v[1];p+=40) {
        const auto row=cpu.load<std::array<u64,2>>(p+8);
        if(row[1]>4096*8 || row[1]%8) return false;
        for(u64 i=0;i<row[1];i+=8) {
            auto mesh=cpu.load<u64>(row[0]+i);
            if(!mesh) continue;
            auto n=cpu.load<u32>(mesh+24);
            if(n>4096) return false;
            auto subs=cpu.load<u64>(mesh+32);
            for(u32 j=0;j<n;++j) {
                auto sub=cpu.load<u64>(subs+8*j);
                if(!sub || (std::int32_t(frame-cpu.load<u32>(sub+0x6c))>=std::int32_t(age)
                    && cpu.load<u64>(sub+0x60))) return false;
            }
        }
    }
    return true;
}
// Prove that this entry cannot build an item. Leave every positive or
// state-dependent case to the game's original item factory.
static bool skipItem(Cpu& cpu,u64 menu,u32 index,u32 fn) {
    auto list=cpu.load<std::array<u64,2>>(menu+0x240);
    if(index>=65536 || list[1]<list[0] || 16ull*(index+1)>list[1]-list[0]) return false;
    auto item=cpu.load<u64>(cpu.load<u64>(list[0]+16ull*index+8));
    if(!item || (cpu.load<u8>(item+0x169)&1)) return false;
    const auto type=cpu.load<u32>(item+0x198);
    if(fn==0xb7da54)
        return !(cpu.load<u8>(item+0x160)&1) || (type!=5 && type!=10);
    if(fn==0xb7d67c) return type!=7;
    return (cpu.load<u8>(item+0x161)&1) && type!=3 && type!=4 && type!=18 && type!=19;
}
// Leaf operations for the lifted ResetWeaponsById. Pricing, availability,
// achievements, button initialization and grid mutations remain game calls.
// No state is retained across these calls.
static bool weaponPart(Cpu& cpu,Arm64Ctx* c,u32 fn) {
    auto& a=c->x[0];const auto b=c->x[1];
    switch(fn) {
    case 0x9f942c:a=cpu.load<u64>(cpu.load<u64>(base+0x199a0f0));break;
    case 0x9f943c:{
        const auto manager=cpu.load<u64>(cpu.load<u64>(base+0x1998458));
        if(!manager) return false;
        const auto info=cpu.load<u64>(manager+0x70);
        if(!info) return false;
        a=cpu.load<u64>(info+0x388);break;
    }
    case 0xaff3bc:a=cpu.load<u8>(a+0x169);break;
    case 0xb8e184:a=cpu.load<u8>(a+0x160);break;
    case 0xa41d0c:a=cpu.load<u32>(a+0x198);break;
    case 0xa16328:a=cpu.load<u32>(a+0xf8);break;
    case 0xa16330:{
        const auto i=std::int32_t(b);
        a=i<0 || i>=std::int32_t(cpu.load<u32>(a+0xf8))?0:
            cpu.load<u64>(cpu.load<u64>(a+0x100)+0xd0ull*i+0x28);
        break;
    }
    case 0xa40d7c:a=cpu.load<u64>(a+0x258);break;
    case 0xaff7ac:a=cpu.load<u32>(a+0x2e0);break;
    case 0x9f9454:a=cpu.load<u64>(a+0x108);if(a) a=cpu.load<u64>(a+0x28);break;
    case 0xa41594:a=cpu.load<u64>(cpu.load<u64>(a+0x858)+0x3a8);break;
    case 0xa4290c:a=cpu.load<u32>(a+0xb64);break;
    case 0xb8e0a8:cpu.store(a+0xbc,cpu.load<u32>(b));break;
    case 0xaffac8:a=cpu.load<u8>(a+0x1d4);break;
    case 0xb8e0b4:cpu.store<u8>(a+0x125,u8(b&1));break;
    case 0xb8e0c0:cpu.store<u8>(a+0x170,u8(b&1));break;
    case 0xaff374:a=cpu.load<u32>(a+0xd8);break;
    case 0xb54eb0:a=cpu.load<u32>(a+0x1d0);break;
    case 0xcb12fc:++cb.buttonInit;return false;
    case 0xb4a408:++cb.buttonGrid;return false;
    default:return false;
    }
    return true;
}
static bool callbackChild(Cpu& cpu,Arm64Ctx* c,u32 fn,u64 target) {
    auto& a=c->x[0];auto b=c->x[1];auto lr=c->x[30];
    if(lr>=base+0xb7da54 && lr<base+0xb7df00) return weaponPart(cpu,c,fn);
    switch(fn) {
    case 0:
        if(lr==base+0xb0c4e0) {
            if(target==base+0xa20bf0 || target==base+0xa49428) {
                if(!actorDraw(cpu,a,target==base+0xa49428)) return false;
            } else if(target==base+0xac9d80 || target==base+0xab5804) {
                if(!level.draw(cpu,a)) return false;
                if(target==base+0xac9d80) ++cb.plants;
            } else return false;
            drawBatch.extend(cpu,c);
            return true;
        } else if(lr==base+0xb0bea0) {
            if(traceCallbacks) {
                u64 key=(target-base)<<32;
                if(target==base+0xab18ec) ++updateKinds[key+(cpu.load<u8>(a+0x1f0)<<8)+cpu.load<u8>(a+0x1ec)];
                if(target==base+0xadcaf0) ++updateKinds[key+(u32(!!cpu.load<u64>(a+0xd8))<<8)+cpu.load<u32>(a+0xac)];
                if(target==base+0xac4498 && cpu.load<u64>(a+0xb8))
                    ++updateKinds[key+(u32(!!cpu.load<u64>(a+0xc8))<<16)+cpu.load<u16>(cpu.load<u64>(a+0xb8)+0x18)];
            }
            if(dispatchEnabled()) {
                if(target==base+0xab18ec && dispatch::dormantChest(cpu,a)) {++cb.chests;return true;}
                if(target==base+0xaf71fc && (cpu.load<u32>(a+0xf4)!=2 || !cpu.load<u64>(a+0x218))) {
                    if(cpu.load<u32>(a+0xdc)==3
                        ? cpu.load<u64>(cpu.load<u64>(base+0x199cc08))!=a
                        : !cpu.load<u64>(a+0xf8) || !cpu.load<u64>(a+0xd0)) {
                        ++cb.questIdle;return true;
                    }
                }
                if(target==base+0xadcaf0 && !cpu.load<u64>(a+0xd8) &&
                   (cpu.load<u8>(base+0x19c7520)&1) && (cpu.load<u8>(base+0x19c7598)&1) &&
                   (cpu.load<u8>(base+0x19c7650)&1) && cpu.load<u64>(cpu.load<u64>(base+0x199c3a8))) {
                    ++cb.triggers;return true;
                }
            }
            if(target==base+0xac3220 && spawnIdle(cpu,a)) {++cb.zones;return true;}
            if(target==base+0xac9a38) return plantUpdate(cpu,c,a);
            if(target==base+0xac4498 && particleIdle(cpu,a)) {++cb.particles;return true;}
            if(target==base+0xcdad04 && !(cpu.load<u32>(a+32)&4)) return true;
        } else if(lr==base+0xcd8a58) {
            if(dispatchEnabled() && (target==base+0xac6ccc || target==base+0xab21c8)) {
                a=0;++cb.emptySave;return true;
            }
            return service(cpu,c,target);
        }
        return false;
    case 0x9dd374:case 0xa45504:case 0x9a7364:
        if(!service(cpu,c,target)) return false;
        if(fn==0x9dd374) ++cb.arrays;
        else if(fn==0xa45504) ++cb.pointers;
        else ++cb.allocated;
        return true;
    case 0xb47598:a=cpu.load<u32>(a+16);return true;
    case 0xb42430:{
        const auto idx=std::int32_t(b),field=std::int32_t(c->x[2]);
        if(idx<0 || field<0) return false;
        const auto row=cpu.load<u64>(cpu.load<u64>(a)+8ull*idx);
        if(!row) return false;
        a=u32(std::int32_t(cpu.load<std::int16_t>(row+2ull*field)));return true;
    }
    case 0x124d540:
        if(!baseCurrent(cpu,a,u32(b))) return false;
        a=0;++cb.models;return true;
    case 0xb7da54:case 0xb7d67c:case 0xb7cb58:
        if(!cpu.linkedImage()) return false;
        ++cb.items;
        if(!skipItem(cpu,a,u32(b),fn)) return false;
        ++cb.rejected;return true;
    case 0xb1464c:cpu.store(a,cpu.load<u64>(b));return true;
    case 0xb14658:a=cpu.load<u64>(a)!=cpu.load<u64>(b);return true;
    case 0xb1466c:a=cpu.load<u64>(a);return true;
    case 0xb14ef4:{
        // The guest still owns the database lock and performs every erase.
        // Follow only consecutive positive refcounts. End at the first dead
        // node or the sentinel; never free or cache a node across a callback.
        auto p=cpu.load<u64>(a);
        for(unsigned n=0;n<4096;++n) {
            auto link=cpu.load<u64>(p+0x30);
            p=link?link-0x30:0;
            ++cb.refs;
            if(!p || std::int32_t(cpu.load<u32>(p+8))<=0) break;
        }
        cpu.store(a,p);++cb.collections;return true;
    }
    case 0xb14684:case 0xa03514:case 0xa03380:a=cpu.load<u64>(a+16)>>3;return true;
    case 0xb1469c:case 0xa03394:a=cpu.load<u64>(a+8)+8*b;return true;
    case 0x9f975c:a+=0x68;return true;
    case 0xb12064:a=cpu.load<u64>(cpu.load<u64>(a+8)+8ull*u32(b));return true;
    case 0x9f9240:{
        const auto flag=cpu.load<u64>(base+0x199e470);
        if(!flag || !(cpu.load<u8>(flag)&1)) return false;
        auto name=cpu.load<u64>(a+8);
        a=name?name:cpu.load<u64>(base+0x199c1d0);
        ++cb.names;return true;
    }
    case 0x9fa518:a=cpu.load<u32>(a+0x18)==0;return true;
    case 0xa41b50:a+=0x58;return true;
    case 0xa41b58:{
        auto x=cpu.load<std::array<u64,3>>(a+8);
        auto y=cpu.load<std::array<u64,3>>(b+8);
        cpu.store(a+8,y);cpu.store(b+8,x);
        a+=24;++cb.saves;return true;
    }
    case 0x9f8aa8:
        if(lr!=base+0xcd8a2c || b!=4) return false;
        cpu.store<u8>(a,0);cpu.store<u64>(a+4,4);
        cpu.store(a+16,std::array<u64,7>{});
        a+=40;return true;
    case 0xa45370:
        // unordered_map::operator[] returns the value field of the pair.
        if(!service(cpu,c,base+0x8a3740)) return false;
        a+=32;return true;
    case 0x125a870:case 0x125a958:
    case 0x9f88c4:case 0xa41af0:case 0x9dd1d0:
        return service(cpu,c,target);
    default:return false;
    }
}

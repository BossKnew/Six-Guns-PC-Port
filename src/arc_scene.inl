// All reads occur while both ARM engines are parked. Compute a prefix of
// unchanged decorations, never step past a callback that could edit the list.
struct LevelBatch {
    u64 batches{},tasks{},helpers{},accepted{},inspected{},staticUpdates{},staticDraws{},retired{},changing{};
    std::array<u64,768> objects{};
    std::array<u8,768> matches{};
    struct Span {
        const Cpu& cpu;
        template<class T> bool read(u64 p,T& v) const {
            return p && cpu.kernelRead(p,{reinterpret_cast<u8*>(&v),sizeof(v)});
        }
        bool idle(u64 entity,u8 day) const {
            std::array<u64,21> h;
            if(!read(entity,h)) return false;
            const auto flags=u32(h[4]);
            std::array<u64,18> v;
            if(!read(h[0],v) || (v[16]!=base+0xabc1b4 && v[16]!=Cpu::gates+40 && v[16]!=base+0xa43a54)) return false;
            if(!(flags&16)) return true;
            if((flags&128) || v[17]!=base+0x9fca98) return false;
            if(v[4]==base+0xac3220 && callbacks()) {
                std::array<u8,7> area;
                return read(entity+0xdd,area) && !area[0] && !area[4] && !area[6];
            }
            if(flags&4) return false;
            if(v[4]==base+0xcdad04) return true;
            if(h[15]!=h[16] || h[18]!=h[19]) return false;
            if(v[4]==base+0xabbe38) return true;
            if(v[4]!=base+0xab2044) return false;
            u8 state{};
            if(!read(entity+0x178,state) || day!=state) return false;
            if(flags&64) return true;
            u64 model{},primary{},secondary{};
            return read(entity+0x130,model) && (!model || (read(model+0x100,primary) &&
                   !primary && read(model+0x160,secondary) && !secondary));
        }
    };
    void extend(Cpu& cpu,Arm64Ctx* c,u8 day) {
        const auto first=u32(c->x[22]);
        if((first&15) || c->x[30]!=base+0xb0bea0 || !first || c->x[19]<4096) return;
        const auto range=cpu.load<std::array<u64,2>>(c->x[19]+0x238);
        if(range[0]>=range[1] || (range[1]-range[0])%8) return;
        const u64 count=(range[1]-range[0])/8;
        if(count>32768 || first+128>count || cpu.load<u64>(range[0]+8ull*(first-1))!=c->x[21]) return;
        auto n=std::min<size_t>(objects.size(),count-first);
        if(!cpu.kernelRead(range[0]+8ull*first,{reinterpret_cast<u8*>(objects.data()),n*8})) return;
        const Span scan{cpu};
        size_t kept=0;
        // Most lists end at the next dynamic update. Delay worker wakeups
        // until there is a long, consecutive run of unchanged entities.
        const bool adaptive=dispatchEnabled();
        const size_t probe=adaptive?(n<512?n:96):32;
        while(kept<probe && scan.idle(objects[kept],day)) ++kept;
        if(kept==probe && kept<n) {
            const auto owner=std::this_thread::get_id();
            struct Slice {size_t begin,end,done;bool worker;};
            std::array<Slice,6> pieces{};
            const size_t num=std::min<size_t>(6,1+(n-kept)/(adaptive?256:128));
            for(size_t i=0;i<num;++i) pieces[i]={kept+i*(n-kept)/num,kept+(i+1)*(n-kept)/num};
            std::for_each(std::execution::par,pieces.begin(),pieces.begin()+num,[&](Slice& s) noexcept {
                s.worker=std::this_thread::get_id()!=owner;
                // Each slice publishes only a contiguous prefix. The owner
                // stops at the first miss, so later entries are never read.
                for(size_t i=s.begin;i<s.end;++i) {
                    ++s.done;
                    matches[i]=scan.idle(objects[i],day);
                    if(!matches[i]) break;
                }
            });
            ++batches;tasks+=num;inspected+=probe;
            for(auto& s:pieces) {helpers+=s.worker;inspected+=s.done;}
            while(kept<n && matches[kept]) ++kept;
        }
        if(kept) {c->x[22]=first+kept;c->x[21]=objects[kept-1];accepted+=kept;}
    }
    static bool noEffects(Cpu& cpu,u64 a,u32 flags) {
        if(flags&4) return false;
        auto v=cpu.load<std::array<u64,5>>(a+0x78);
        return v[0]==v[1] && v[3]==v[4];
    }
    bool unchanged(Cpu& cpu,Arm64Ctx* c,u64 a) {
        const auto flags=cpu.load<u32>(a+32);
        if(!noEffects(cpu,a,flags) || (flags&128) || cpu.load<u64>(cpu.load<u64>(a)+0x88)!=base+0x9fca98)
            return false;
        const auto cycle=cpu.load<u64>(cpu.load<u64>(base+0x199bcb0));
        if(!cycle) return false;
        const u8 day=cpu.load<u8>(cycle)&1;
        if(cpu.load<u8>(a+0x178)!=day) return false;
        if(!(flags&64)) {
            const auto model=cpu.load<u64>(a+0x130);
            if(model && (cpu.load<u64>(model+0x100) || cpu.load<u64>(model+0x160))) return false;
        }
        ++staticUpdates;
        extend(cpu,c,day);
        return true;
    }
    bool draw(Cpu& cpu,u64 a) {
        const auto flags=cpu.load<u32>(a+32);
        if(flags&64) return true;
        if((flags&128) || cpu.load<u64>(cpu.load<u64>(a)+0x88)!=base+0x9fca98) return false;
        auto model=cpu.load<u64>(a+0x130);
        if(!model) return true;
        // A model with an animation controller must run the complete
        // animation path. For static meshes only the aiming light can change.
        if(cpu.load<u64>(model+0x100)) return false;
        const auto gp=cpu.load<u64>(cpu.load<u64>(base+0x1998868));
        if(!gp) return false;
        cpu.store<u8>(model+0xd9,cpu.load<u64>(gp+0x2b0)==a?1:0);
        ++staticDraws;
        return true;
    }
};
static thread_local LevelBatch level;

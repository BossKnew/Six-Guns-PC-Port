// Included inside namespace sg. All execution targets are compiled at build
// time. The game image supplies only data, relocations and address identities.
extern "C" void sg_install_extra(SgFunction*);
namespace {
const SgFunction* staticTable() {
    static const auto table=[] {
        std::vector<SgFunction> t((SG_TEXT_END-SG_TEXT_BEGIN)/4);
        sg_install(t.data());
        sg_install_extra(t.data());
        std::cout<<"STATIC x64 entries="<<std::count_if(t.begin(),t.end(),[](auto p){return p!=nullptr;})
                 <<" runtime_translation=0\n";
        return t;
    }();
    return table.data();
}
// A guest null access or write to RELRO must not bring down the host.
// Handle only faults whose address belongs to this reservation (incl. guard).
int windowFault(EXCEPTION_POINTERS* info,SgState& s,u64& fault) {
    auto* e=info->ExceptionRecord;
    if(e->ExceptionCode!=EXCEPTION_ACCESS_VIOLATION || e->NumberParameters<2 ||
       e->ExceptionInformation[0]>1) return EXCEPTION_CONTINUE_SEARCH;
    fault=e->ExceptionInformation[1]-reinterpret_cast<u64>(s.memory);
    return fault<SG_SPACE+4096?EXCEPTION_EXECUTE_HANDLER:EXCEPTION_CONTINUE_SEARCH;
}
}

void Cpu::FreeArena::operator()(u8* p) const {VirtualFree(p,0,MEM_RELEASE);}
void Cpu::setProtection(u64 base,u64 len,u32 flags) {
    DWORD old{};
    const DWORD prot=flags&UC_PROT_WRITE?PAGE_READWRITE:flags&UC_PROT_READ?PAGE_READONLY:PAGE_NOACCESS;
    require(VirtualProtect(arena.get()+base,len,prot,&old)!=0,"static guest protection failed");
}
Cpu::Cpu() {
    staticTable();
    poolFiles=hostOption("SG_FILE_POOL")!="off";
    arena.reset(static_cast<u8*>(VirtualAlloc(nullptr,SG_SPACE+4096,MEM_RESERVE,PAGE_NOACCESS)));
    if(!arena) throw std::bad_alloc();
    state.memory=arena.get();state.owner=this;
    state.cpu.image_base=SG_BASE;
    gpr=state.cpu.x;
    map(stack,0x400000);
    map(tls,0x10000);
    map(stop,4096,UC_PROT_READ|UC_PROT_EXEC);
    map(gates,gateSize,UC_PROT_READ|UC_PROT_EXEC);
    state.tp=tls+0x8000;
    store<u64>(state.tp+40,0x53aa91d17b08ca00ull);
    state.cpu.sp=stack+0x400000-256;
}
Cpu::~Cpu() {
    if(fileMaps) std::cout<<format("STATIC file_maps={} bytes={}\n",fileMaps,fileBytes);
    if(fileMaps) std::cout<<format("FILE_POOL enabled={} reused_bytes={} retained_bytes={}\n",
        poolFiles,recycledBytes,fileWatermark-firstFile);
}
u64 Cpu::reg(int id) const {
    if(unsigned(id)<31) return gpr[id];
    if(id==UC_ARM64_REG_SP) return state.cpu.sp;
    if(id==UC_ARM64_REG_PC) return state.cpu.pc;
    if(id==UC_ARM64_REG_TPIDR_EL0) return state.tp;
    if(unsigned(id-UC_ARM64_REG_S0)<32) return state.cpu.q[id-UC_ARM64_REG_S0].u32[0];
    if(unsigned(id-UC_ARM64_REG_D0)<32) return state.cpu.q[id-UC_ARM64_REG_D0].u64[0];
    throw Unsupported("bad x64 service register");
}
void Cpu::set(int id,u64 v) {
    if(unsigned(id)<31) gpr[id]=v;
    else if(id==UC_ARM64_REG_SP) state.cpu.sp=v;
    else if(id==UC_ARM64_REG_PC) state.cpu.pc=v;
    else if(id==UC_ARM64_REG_TPIDR_EL0) state.tp=v;
    else if(unsigned(id-UC_ARM64_REG_S0)<32) arc_su_w(&state.cpu,id-UC_ARM64_REG_S0,u32(v));
    else if(unsigned(id-UC_ARM64_REG_D0)<32) arc_du_w(&state.cpu,id-UC_ARM64_REG_D0,v);
    else throw Unsupported("bad x64 service register");
}
std::array<u64,2> Cpu::quadResult() const {
    return {state.cpu.q[0].u64[0],state.cpu.q[0].u64[1]};
}
u64 Cpu::directTarget(u32 site,u64 target) const {
    auto it=directSites.find(site);
    return it!=directSites.end() && it->second.first==target?it->second.second:target;
}
extern "C" u64 sg_direct(SgState* s,u32 site,u64 target) {
    return static_cast<Cpu*>(s->owner)->directTarget(site,target);
}
extern "C" u64 sg_trap(SgState* s,u64 pc) {
    throw Unsupported(format("static trap PC={:#x} LR={:#x}",pc,s->cpu.x[30]));
}
// A single owner runs each guest address space. Invalidate the reservation
// on a context switch. The decoder owns a separate window, never this one.
extern "C" u64 sg_reserve(SgState* s,u64 a,int n) {
    auto& cpu=*static_cast<Cpu*>(s->owner);
    require((n==1 || n==2 || n==4 || n==8) && !(a&(n-1)),"bad exclusive load");
    s->exclusive=a;s->width=n;s->observed=0;
    cpu.get(a,{reinterpret_cast<u8*>(&s->observed),size_t(n)});
    return s->observed;
}
extern "C" u32 sg_commit(SgState* s,u64 a,u64 v,int n) {
    const auto width=std::exchange(s->width,0);
    if(!width || n!=width || a!=s->exclusive) return 1;
    auto& cpu=*static_cast<Cpu*>(s->owner);
    if(!cpu.equalsBytes(a,{reinterpret_cast<u8*>(&s->observed),size_t(n)})) return 1;
    cpu.put(a,{reinterpret_cast<u8*>(&v),size_t(n)});
    return 0;
}

// Each function returns a guest PC. Keep ordinary calls and tail calls in
// this loop until a service, scheduler boundary, or unknown address is hit.
// This SEH frame must not contain objects requiring C++ unwinding.
u64 Cpu::step() {
    auto& r=state.cpu;
    const auto* table=staticTable();
    const bool bound=!immutableCalls.empty();
    u64 fault=0;
    __try {
        do {
            const auto pc=r.pc;
            if(pc&3) break;
            if(pc>=SG_BASE+SG_TEXT_BEGIN && pc<SG_BASE+SG_TEXT_END) {
                if(!bound) {
                    const auto page=findPage(pc);
                    if(!page || !(page->flags&UC_PROT_EXEC)) break;
                }
                auto f=table[(pc-SG_BASE-SG_TEXT_BEGIN)/4];
                if(!f) break;
                r.pc=f(&state);
            } else if(pc>=0x3088bf90 && pc<SG_BASE+SG_TEXT_BEGIN) {
                if((pc-0x3088bf90)&15) break;
                const auto index=(pc-0x3088bf90)/16;
                const auto slot=0x3194d560+index*8;
                if(!bound) {
                    const auto page=findPage(pc);
                    if(!page || !(page->flags&UC_PROT_EXEC)) break;
                }
                r.x[16]=slot;
                r.x[17]=bound && immutableCalls[index]?immutableCalls[index]:load<u64>(slot);
                r.pc=r.x[17];
            } else return 0;
        } while(--state.fuel>0);
        if(state.fuel<=0) return 0;
        return UINT64_MAX;
    } __except(windowFault(GetExceptionInformation(),state,fault)) {
        return fault+1;
    }
}

u64 Cpu::call(u64 pc,std::initializer_list<u64> args) {
    require(args.size()<=8 && depth<12 && pc && !(pc&3),"bad AAPCS64 call");
    const auto sp=state.cpu.sp;
    require(!(sp&15),"unaligned guest SP");
    Checkpoints checkpoints;
    struct Restore {
        Cpu& cpu;
        Checkpoints* prior;
        Context parent;
        ~Restore() {
            cpu.active=prior;
            if(parent) {cpu.state=*parent;cpu.state.width=0;}
            --cpu.depth;
            cpu.forwardPc=0;
            cpu.reschedule=cpu.retryImport=cpu.finishing=false;
            if(cpu.instrumentCore && !cpu.depth) cpu.executingOn.store(-1,std::memory_order_relaxed);
        }
    } restore{*this,active,depth?Context{state}:std::nullopt};
    const u64 owner=currentTask?*currentTask:0;
    callOwners[depth]=owner;
    ++depth;active=&checkpoints;
    auto& r=state.cpu;
    std::copy(args.begin(),args.end(),r.x);
    std::fill(r.x+args.size(),r.x+8,0);
    r.x[30]=stop;r.pc=pc;
    const auto deadline=Perf::Clock::now()+std::chrono::seconds(75);
    unsigned calls=0;
    constexpr int quantum=6144;
    state.fuel=quantum;
    if(instrumentCore) executingOn.store(int(GetCurrentProcessorNumber()),std::memory_order_relaxed);
    for(u64 iter=0;;++iter) {
        if(!(iter&1023)) {
            if(cancelled && cancelled()) throw Unsupported("guest execution cancelled");
            if(Perf::Clock::now()>=deadline)
                throw Unsupported(format("static timeout PC={:#x} LR={:#x}",r.pc,r.x[30]));
        }
        if(r.pc==stop) {
            const bool workerExit=currentTask?(*currentTask!=owner):(depth==1);
            if(scheduling && workerExit && onSlice && onSlice(true)) {state.fuel=quantum;calls=0;continue;}
            require(!currentTask || *currentTask==owner,"unexpected guest task at return");
            require(r.sp==sp,"static guest stack imbalance");
            if(restore.parent) lastScalar=r.q[0].u32[0];
            return r.x[0];
        }
        if(r.pc>=gates && r.pc<gates+gateSize && !(r.pc&7)) {
            const auto entry=r.pc;
            // setjmp observes the continuation after this service. A matching
            // longjmp restores that PC along with the thread's registers.
            r.pc=r.x[30];
            const auto result=onImport(entry);
            if(forwardPc) r.pc=std::exchange(forwardPc,0);
            else if(retryImport) {r.pc=entry;retryImport=false;}
            else r.x[0]=result;
            ++calls;
        } else if(r.pc>=gates+gateSize && r.pc<gates+gateSize+128) {
            const auto a=u32(r.x[0]);
            switch(r.pc-gates-gateSize) {
            case 0:r.x[0]=a-'a'<26?a-32:a;break;
            case 20:r.x[0]=a-'A'<26?a+32:a;break;
            case 40:r.x[0]=length(r.x[0],1<<20);require(r.x[0]<(1<<20),"unterminated string");break;
            case 80: {
                const auto diff=compare(r.x[0],r.x[1],4096,true);
                require(diff || length(r.x[0],4096)<4096,"unterminated static strcmp");
                r.x[0]=u64(diff);
                break;
            }
            default:sg_trap(&state,r.pc);
            }
            r.pc=r.x[30];
            --state.fuel;
        } else {
            if(r.pc<0x3088bf90 || r.pc>=SG_BASE+SG_TEXT_END) sg_trap(&state,r.pc);
            auto* perf=Perf::active;
            const auto begin=perf?Perf::Clock::now():Perf::Clock::time_point{};
            const auto before=state.fuel;
            const auto fault=step();
            if(fault==UINT64_MAX) throw Unsupported(format("static missing target PC={:#x} LR={:#x} SP={:#x}",
                r.pc,r.x[30],r.sp));
            if(fault) throw Unsupported(format("static memory fault PC={:#x} LR={:#x} address={:#x} SP={:#x}",
                r.pc,r.x[30],fault-1,r.sp));
            if(perf) {
                perf->armNs+=Perf::elapsed(begin);
                ++perf->runs;
                if(state.fuel<=0) ++perf->hot[r.pc];
            }
            if(peer && (before>>8)!=(state.fuel>>8)) {
                ++workerSamples;
                int p=peer->load(std::memory_order_relaxed);
                if(p>=0 && unsigned(p)!=GetCurrentProcessorNumber()) ++concurrentSamples;
            }
        }
        if(reschedule || finishing || calls>=256 || state.fuel<=0) {
            const bool exited=finishing;
            reschedule=finishing=false;
            if(scheduling && onSlice) onSlice(exited);
            state.fuel=quantum;calls=0;
        }
    }
}

#include "android.hpp"
#include "arc_host.hpp"
#include "performance.hpp"
#include <bit>
#include <zlib.h>
#include <charconv>
#include <cmath>
#include <ctime>
#include <random>
#include <windows.h>
#include <bcrypt.h>

namespace sg {
namespace {
thread_local u64 quickHidden=0,quickEnabled=0;
}
Android::Android() {
    bulkRecycle=hostOption("SG_HEAP_BINS")!="small";
    quickHidden=quickEnabled=0;
    // Reserve the forward-only slot before resolving any guest imports.
    resolve("memcpy");resolve("memmove");
    require(resolve("native.tile")==Cpu::gates+16,"unexpected tile gate");
    cpu.leafGates[2]=true;
    require(resolve("native.releaseString")==Cpu::gates+24,"unexpected string release gate");
    require(resolve("native.hidden")==Cpu::gates+32 && resolve("native.enabled")==Cpu::gates+40,
            "unexpected entity gates");
    // Keep address identities for the four compiled libc services.
    constexpr u64 ascii=Cpu::gates+Cpu::gateSize;
    cpu.map(ascii,4096,UC_PROT_READ|UC_PROT_EXEC);
    imports.emplace("toupper",ascii);
    imports.emplace("tolower",ascii+5*sizeof(u32));
    imports.emplace("strlen",ascii+10*sizeof(u32));
    imports.emplace("strcmp",ascii+20*sizeof(u32));
    addFree(heap,capacity);
    tasks.try_emplace(mainId).first->second.started=true;
    cpu.onSlice=[this](bool done){return schedule(done);};
    cpu.onImport=[this](u64 addr){return dispatch(addr);};
}
Android::~Android() {
    for(auto [name,n]:{std::pair{"native.hidden",quickHidden},std::pair{"native.enabled",quickEnabled}}) {
        if(auto it=kernels.find(name);it!=kernels.end()) {it->second.calls+=n;it->second.units+=n;}
    }
    std::cout<<format("ENTITY direct_hidden={} direct_enabled={}\n",quickHidden,quickEnabled);
    if(viewFeed.enabled) std::cout<<format("CAMERA runs={} samples={}\n",viewFeed.runs,viewFeed.samples);
    logKernels();
    std::cout<<format("HEAP small_reused={}\n",smallHits);
    std::cout<<format("HEAP_BINS expanded={} bulk_returns={}\n",bulkRecycle,bulkReturns);
    std::cout<<format("HEAP mapped={} peak_live={} live={} reused={} blocks={}\n",
                      mappedEnd-heap,peakLive,liveBytes,reusedBytes,allocations.size());
    if(created) std::cout<<format("SCHED summary created={} switched={} exited={} current={:#x}\n",created,switched,exited,running);
    const auto zipReaders=std::ranges::count_if(inputs,[](auto& entry){return entry.second.zip!=0;});
    if(streamCount) std::cout<<format("ZIP streams={} bytes_read={} open={} files_open={}\n",
        streamCount,streamBytes,zipReaders,openZips.size());
    for(const auto& [name,n]:dexCalls) std::cout<<"DEX_CALLS "<<name<<" "<<n<<'\n';
    for(const auto& [name,n]:counts) std::cout<<"CALLS "<<name<<" "<<n<<'\n';
}
void Android::addFree(u64 addr,u64 bytes) {
    if(!bytes) return;
    require(freeByAddress.emplace(addr,bytes).second && freeBySize.emplace(bytes,addr).second,
            "duplicate guest free range");
}
void Android::removeFree(u64 addr) {
    auto it=freeByAddress.find(addr);
    require(it!=freeByAddress.end() && freeBySize.erase({it->second,addr})==1,"bad guest heap index");
    freeByAddress.erase(it);
}
// A best-fit allocation usually leaves a suffix. Rekey its two existing
// index nodes instead of freeing and allocating two host nodes per split.
// The address and size orderings, including best-fit tie breaks, stay intact.
void Android::consumeFree(decltype(freeBySize)::iterator extent,u64 bytes) {
    require(extent!=freeBySize.end() && bytes && bytes<=extent->first,"invalid guest heap split");
    const auto [size,base]=*extent;
    const auto addr=freeByAddress.find(base);
    require(addr!=freeByAddress.end() && addr->second==size,"guest heap index mismatch");
    if(size==bytes) {
        freeByAddress.erase(addr);
        freeBySize.erase(extent);
        return;
    }
    auto byAddress=freeByAddress.extract(addr);
    auto bySize=freeBySize.extract(extent);
    byAddress.key()=base+bytes;
    byAddress.mapped()=size-bytes;
    bySize.value()={size-bytes,base+bytes};
    require(freeByAddress.insert(std::move(byAddress)).inserted &&
            freeBySize.insert(std::move(bySize)).inserted,"overlapping guest heap suffix");
}
void Android::deallocate(u64 addr) {
    if(!addr) return;
    auto it=allocations.find(addr);
    require(it!=nullptr,"unknown guest allocation");
    u64 size=up(std::max<u64>(*it-1,1),16);
    allocations.erase(it);
    liveBytes-=size;
    if(assets && size<=256) {
        auto& bin=smallFree[size/16-1];
        // A mission save retires thousands of equally sized record nodes,
        // vectors and shared owners together. Bound each hot bin by 1 MiB.
        // On pressure allocate() still drains all bins before reporting OOM.
        const auto limit=bulkRecycle && size<=128?std::min<u64>(16384,(1u<<20)/size):768;
        if(bin.size()<limit) {
            if(bin.size()>=768) ++bulkReturns;
            bin.push_back(addr);
            return;
        }
    }
    returnExtent(addr,size);
}
void Android::flushSmall() {
    for(size_t i=0;i<smallFree.size();++i) {
        for(auto addr:smallFree[i]) returnExtent(addr,(i+1)*16);
        smallFree[i].clear();
    }
}
void Android::returnExtent(u64 addr,u64 size) {
    auto right=freeByAddress.lower_bound(addr);
    if(right!=freeByAddress.begin()) {
        const auto left=std::prev(right);
        if(left->first+left->second==addr) {
            addr=left->first;
            size+=left->second;
            removeFree(addr);
        }
    }
    if(right!=freeByAddress.end() && addr+size==right->first) {
        size+=right->second;
        removeFree(right->first);
    }
    addFree(addr,size);
}
u64 Android::resizeAllocation(u64 addr,u64 bytes) {
    if(!addr) return allocate(bytes);
    const auto record=allocations.find(addr);
    require(record && bytes<=capacity,"invalid realloc");
    if(!bytes) {deallocate(addr);return 0;}
    const u64 old=*record-1,span=up(std::max<u64>(old,1),16);
    const u64 next=up(bytes,16),end=addr+span;
    // A large part of level initialization is guest vector growth. Keep
    // the same address if the following extent is available. Preserve the
    // zero-fill behaviour of the original allocate/copy/free implementation.
    if(next>span) {
        const auto right=freeByAddress.find(end);
        const auto more=next-span;
        if(right==freeByAddress.end() || right->second<more) {
            const auto result=allocate(bytes);
            for(u64 i=0;i<old;i+=64ull<<20) cpu.move(result+i,addr+i,std::min<u64>(old-i,64ull<<20));
            deallocate(addr);
            return result;
        }
        while(mappedEnd<addr+next) {
            cpu.map(mappedEnd,growth);
            mappedEnd+=growth;
        }
        consumeFree(freeBySize.find({right->second,end}),more);
        liveBytes+=more;
        peakLive=std::max(peakLive,liveBytes);
        highWater=std::max(highWater,addr+next);
    } else if(next<span) {
        u64 available=span-next;
        if(auto right=freeByAddress.find(end);right!=freeByAddress.end()) {
            available+=right->second;
            removeFree(end);
        }
        addFree(addr+next,available);
        liveBytes-=span-next;
    }
    for(u64 i=std::min(old,bytes);i<next;i+=64ull<<20)
        cpu.fill(addr+i,0,std::min<u64>(next-i,64ull<<20));
    *record=u32(bytes+1);
    return addr;
}
u64 Android::allocate(u64 size,u64 align) {
    require(align && !(align&(align-1)) && align<=65536,"bad allocation alignment");
    require(size<=capacity,"guest allocation too large");
    const auto needed=up(std::max<u64>(size,1),16);
    if(needed<=256 && align<=16) {
        auto& bin=smallFree[needed/16-1];
        if(!bin.empty()) {
            const auto addr=bin.back();
            bin.pop_back();
            require(allocations.insert(addr,size),"duplicate small allocation");
            cpu.fill(addr,0,needed);
            liveBytes+=needed;reusedBytes+=needed;++smallHits;
            peakLive=std::max(peakLive,liveBytes);
            return addr;
        }
    }
    auto fit=freeBySize.lower_bound({needed,0});
    while(fit!=freeBySize.end() && up(fit->second,align)-fit->second>fit->first-needed) ++fit;
    if(fit==freeBySize.end()) {
        flushSmall();
        fit=freeBySize.lower_bound({needed,0});
        while(fit!=freeBySize.end() && up(fit->second,align)-fit->second>fit->first-needed) ++fit;
    }
    if(fit==freeBySize.end()) throw Unsupported(format("guest heap exhausted requested={} live={}",size,liveBytes));
    const auto base=fit->second;
    const auto addr=up(base,align),end=addr+needed;
    while(mappedEnd<end) {
        cpu.map(mappedEnd,growth);
        mappedEnd+=growth;
    }
    consumeFree(fit,end-base);
    addFree(base,addr-base);
    require(allocations.insert(addr,size),"overlapping guest allocations");
    liveBytes+=needed;
    peakLive=std::max(peakLive,liveBytes);
    // Preserve zero-initialization for calloc, JNI tables and ABI structs. Fresh
    // pages already read as zero, only previously used bytes need clearing.
    if(addr<highWater) {
        const auto limit=std::min(end,highWater);
        reusedBytes+=limit-addr;
        for(auto p=addr;p<limit;p+=64ull<<20)
            cpu.fill(p,0,std::min<u64>(64ull<<20,limit-p));
    }
    highWater=std::max(highWater,end);
    return addr;
}
u64 Android::copyString(string_view t) {
    const auto a=allocate(t.size()+1);
    cpu.put(a,{reinterpret_cast<const u8*>(t.data()),t.size()});
    cpu.store<u8>(a+t.size(),0);
    return a;
}
u64 Android::resolve(string_view name,bool weak,unsigned kind) {
    if(auto it=imports.find(name);it!=imports.end()) return it->second;
    if(name=="__sF") return imports[string(name)]=allocate(4096);
    if(weak) return 0;
    if(kind==1) {
        // A relocation can reference an external data object before the game uses it.
        // Leave its page inaccessible, never present a fabricated zero or a code stub.
        const u64 addr=0x60000000ull+imports.size()*4096;
        require(addr<0x70000000,"imported data limit");
        cpu.map(addr,4096,UC_PROT_NONE);
        std::cout<<format("GUARD data {} {:#x}\n",name,addr);
        return imports[string(name)]=addr;
    }
    const auto entry=Cpu::gates+gates.size()*8;
    require(entry<Cpu::arcBase,"out of host gates");
    gates.emplace_back(name);
    if(name=="memchr" ||
        name=="memcpy" || name=="memcmp" || name=="fread" || name=="memset" ||
        name=="isalnum" || name=="isspace" || name=="isalpha" || name=="isdigit" || name=="free" ||
        name=="strcasecmp" || name=="strncasecmp" || name=="rand" || name=="memmove" || name=="strncmp" || name=="strncpy" ||
        name=="pthread_mutex_unlock" || name=="pthread_mutex_trylock" || name=="pthread_mutex_lock" ||
        name=="malloc" || name=="calloc" || name=="realloc" || name=="strstr" || name=="strpbrk" ||
        name=="atanf" || name=="sinf" || name=="cosf" || name=="sqrtf" || name=="atan2f" ||
        name=="floorf" || name=="ceilf" || name=="powf" || name=="__errno" || name=="pthread_self" ||
        (name.starts_with("gl") && name.size()>2 && name[2]>='A' && name[2]<='Z') ||
        name=="VM[6]" || name=="JNI[222]" || name=="JNI[223]" ||
        name=="acosf" || name=="asinf" || name=="cos" || name=="sin" || name=="fmodf" ||
        name=="clock_gettime" || name=="gettimeofday" || name=="strchr")
        cpu.leafGates[(entry-Cpu::gates)/8]=true;
    return imports[string(name)]=entry;
}
Module& Android::open(string name,u64 base,Bytes b) {
    auto resolveSymbol=[&](string_view sym,bool weak,unsigned kind){ return resolve(sym,weak,kind); };
    Override replace;
    const auto mode=hostOption("SG_NATIVE");
    if(name=="libAndroid.so" && base==0x30000000 && mode!="off")
        replace=[&](string_view key,u64 pc){return substitute(key,pc);};
    auto& module=modules.emplace_back(link(cpu,std::move(name),base,b,resolveSymbol,replace));
    if(module.name=="libAndroid.so" && base==0x30000000) {
        auto pcm=kernels.find("native.pcm16");
        bindCalls(pcm==kernels.end()?0:pcm->second.gate);
    }
    if(reportApis) for(const auto& sym:module.imports) std::cout<<"IMPORT "<<sym<<'\n';
    return module;
}
void Android::constructors(Module& m) {
    size_t index=0;
    for(auto f:m.init) {
        if(index<3) std::cout<<format("CTOR {} +{:#x}\n",m.name,f-m.base);
        try {cpu.call(f);} catch(...) {
            std::cout<<format("CTOR_STOP {} index={} +{:#x}\n",m.name,index,f-m.base);
            throw;
        }
        ++index;
    }
    std::cout<<"INIT "<<m.name<<" ok count="<<index<<"\n";
}
thread_local u32 traceFrame{};
static void traceImport(Cpu& cpu,string_view name) {
    if(!traceFrame) return;
    static thread_local std::array<unsigned,7> counts{};
    const unsigned id=name=="native.memoryWrite"?0:name=="calloc"?1:name=="free"?2:
        name=="native.intern"?3:name=="strdup"?4:name=="native.pointerKey"?5:
        name=="native.copyKey"?6:7;
    if(id>=counts.size() || (++counts[id]&127)!=1) return;
    auto fp=cpu.reg(UC_ARM64_REG_FP);
    auto row=format("STACK {} {} {:x}",traceFrame,name,cpu.reg(UC_ARM64_REG_LR));
    for(unsigned i=0;i<15 && fp && !(fp&7);++i) {
        std::array<u64,2> f;
        if(!cpu.kernelRead(fp,{reinterpret_cast<u8*>(f.data()),16}) || f[1]<0x30000000 || f[1]>0x318db000) break;
        row+=format(" {:x}",f[1]);
        if(f[0]<=fp || f[0]-fp>1048576) break;
        fp=f[0];
    }
    std::cout<<row<<"\n";
}
u64 Android::dispatch(u64 address) {
    if(address>=Cpu::arcBase && address<Cpu::gates+Cpu::gateSize) return arc::resume(cpu,address);
    // These two leaf slots are armed *after* differential validation. Keep
    // the game thread out of string dispatch on millions of common queries.
    // Calls on subtypes and diagnostics still go through the full handler.
    if((address==Cpu::gates+32 || address==Cpu::gates+40) && !Perf::active && !Perf::verbose &&
       cpu.leafGates[(address-Cpu::gates)/8]) {
        const auto a=cpu.arg(0);
        const auto flags=cpu.load<u32>(a+0x20);
        const bool hidden=address==Cpu::gates+32;
        const bool result=(flags & (hidden?0x40u:0x10u))!=0;
        if(result==hidden || (!(flags&0x80) && cpu.load<u64>(cpu.load<u64>(a)+0x88)==0x309fca98)) {
            ++(hidden?quickHidden:quickEnabled);
            return result;
        }
    }
    const auto& name=gates.at((address-Cpu::gates)/8);
    if(Perf::verbose && ++counts[name]==1) std::cout<<format("FIRST {} LR={:#x}\n",name,cpu.reg(UC_ARM64_REG_LR));
    static const bool trace=hostOption("SG_SETTLE_TRACE")=="1";
    if(trace) traceImport(cpu,name);
    auto* perf=Perf::active;
    auto* gate=perf?&perf->gates[name]:nullptr;
    if(gate) {++perf->imports;++gate->count;}
    Perf::Timer timer(gate?&gate->ns:nullptr);
    try {
        const auto slot=(address-Cpu::gates)/8;
        if(slot<nativeByGate.size() && nativeByGate[slot])
            return accelerated(name,*nativeByGate[slot]);
        return invoke(name);
    }
    catch(...) {
        std::cout<<format("IMPORT_STOP {} tid={:#x} lr={:#x}\n",name,running,cpu.reg(UC_ARM64_REG_LR));
        throw;
    }
}
void Android::setupJNI() {
    application=newRef({"android/app/Application",pkg},true);
    appInfo=newRef({"android/content/pm/ApplicationInfo",pkg},true);
    apksource=newRef({"java/lang/String",baseDir+"/base.apk"},true);
    nativeDir=newRef({"java/lang/String",baseDir+"/lib/arm64"},true);
    dexStatics["android/os/Build$VERSION.SDK_INT"]=28;
    for(auto [key,value]:std::map<string,string>{{"MODEL","SixGunsHost x64"},{"MANUFACTURER","SixGunsHost"},
        {"BRAND","SixGunsHost"},{"DEVICE","sg_host"},{"PRODUCT","sg_host"},{"BOARD","win_x64"},
        {"HARDWARE","sg_host"},{"CPU_ABI","arm64-v8a"},{"CPU_ABI2",""},{"$VERSION.RELEASE","9"}})
        dexStatics["android/os/Build"+string(key.starts_with('$')?"":".")+key]=newRef({"java/lang/String",value},true);
    dexStatics["android/system/OsConstants.SEEK_SET"]=0;
    dexStatics["android/system/OsConstants.SEEK_CUR"]=1;
    dexStatics["android/system/OsConstants.SEEK_END"]=2;
    appLoader=newRef({"java/lang/ClassLoader","apk"},true);
    vm=allocate(8);
    env=allocate(8);
    const auto vmt=allocate(8*8), et=allocate(234*8);
    envTable=et;
    cpu.store<u64>(vm,vmt); cpu.store<u64>(env,et);
    for(int i=3;i<8;i++) cpu.store<u64>(vmt+8*i,resolve(format("VM[{}]",i)));
    for(int i=4;i<234;i++) cpu.store<u64>(et+8*i,resolve(format("JNI[{}]",i)));
}
u64 Android::invoke(const string& name) {
    if(name.starts_with("native.")) return accelerated(name,kernels.at(name));
    const auto a=cpu.arg(0),b=cpu.arg(1),c=cpu.arg(2),d=cpu.arg(3);
    // Compare by checked page spans instead of routing each byte through
    // two guest-address translations. Preserve the signed libc return value.
    if(name=="strcasecmp") return u64(std::int64_t(std::bit_cast<std::int32_t>(cpu.compareAscii(a,b))));
    // Common traps return before the generic Android service dispatch.
    if(name=="memcpy" || name=="memmove") {cpu.move(a,b,c);return a;}
    if(name=="memset") {cpu.fill(a,u8(b),c);return a;}
    if(name=="memcmp" || name=="strncmp") return u64(cpu.compare(a,b,c,name=="strncmp"));
    if(name=="strncpy") {cpu.copyStringN(a,b,c);return a;}
    if(name=="pthread_mutex_unlock" || name=="pthread_mutex_lock") return threadCall(name);
    if(name=="free") {deallocate(a);return 0;}
    if(name=="malloc") return allocate(a);
    if(name=="realloc") return resizeAllocation(a,b);
    if(name=="srand" || name=="rand") {
        // Preserve the host's existing 31-bit sequence across calls.
        static thread_local std::mt19937 engine(1);
        if(name=="srand") {engine.seed(u32(a));return 0;}
        return engine()>>1;
    }
    if(name=="calloc") {
        require(!a || b<=capacity/a,"calloc overflow");
        return allocate(a*b);
    }
    if(name=="__cxa_atexit") {destructors.push_back({a,b,c});return 0;}
    if(name=="__errno") return tlsBase+0x100;
    // No DNS, network descriptors or host socket calls in the offline guest.
    if(name=="getaddrinfo") {
        cpu.store<u64>(d,0);
        return 2; // Android EAI_AGAIN
    }
    if(name=="freeaddrinfo" && !a) return 0;
    if(name=="gethostbyname" || name=="gethostbyaddr") {
        cpu.store<u32>(tlsBase+0x100,101);
        return 0;
    }
    if(name=="socket" || name=="connect" || name=="send" || name=="sendto" || name=="sendmsg" ||
       name=="recv" || name=="recvfrom" || name=="recvmsg" || name=="bind" || name=="listen" ||
       name=="accept" || name=="setsockopt" || name=="getsockopt" || name=="shutdown") {
        cpu.store<u32>(tlsBase+0x100,name=="socket"?13:101);
        return ~0ull;
    }
    if(name=="getuid" || name=="geteuid" || name=="getgid" || name=="getegid") return 10164;
    if(name=="getpid") return 1000;
    if(name=="getenv") {
        const auto key=cpu.text(a);
        if(key=="ANDROID_DATA") return copyString("/data");
        if(key=="ANDROID_ROOT") return copyString("/system");
        if(key=="EXTERNAL_STORAGE") return copyString("/storage/emulated/0");
        if(key=="TMPDIR") return copyString(privateDir+"/cache");
        return 0;
    }
    if(name=="strerror" || name=="strerror_r") {
        static const std::map<u32,string> errors={{0,"Success"},{1,"Operation not permitted"},
            {2,"No such file or directory"},{3,"No such process"},{5,"I/O error"},{9,"Bad file descriptor"},
            {11,"Try again"},{12,"Out of memory"},{13,"Permission denied"},{16,"Device or resource busy"},
            {17,"File exists"},{20,"Not a directory"},{21,"Is a directory"},{22,"Invalid argument"},
            {28,"No space left on device"},{30,"Read-only file system"},{34,"Result too large"},
            {38,"Function not implemented"},{101,"Network is unreachable"},{110,"Connection timed out"}};
        const auto code=u32(a);
        const string message=errors.contains(code)?errors.at(code):format("Unknown error {}",code);
        const bool local=name=="strerror";
        const u64 dest=local?tlsBase+0x600:b,space=local?256:c;
        if(space) {
            const auto len=std::min<u64>(space-1,message.size());
            cpu.put(dest,{reinterpret_cast<const u8*>(message.data()),len});
            cpu.store<u8>(dest+len,0);
        }
        return local?dest:(space<=message.size()?34:0);
    }
    if(name=="__android_log_print" || name=="__android_log_vprint" || name=="__android_log_write") {
        // No logcat daemon. Count by priority only, never persist guest payloads or IDs.
        const auto priority=u32(a);
        ++counts[format("logcat.priority.{}",priority)];
        if(priority>=6) std::cout<<format("ANDROID_LOG priority={} lr={:#x}\n",priority,cpu.reg(UC_ARM64_REG_LR));
        return 1;
    }
    if(name=="eventfd" || name.starts_with("epoll_") || (name=="close" && pollers.contains(a)) ||
       ((name=="read" || name=="write" || name=="close") && eventCounters.contains(a)))
        return threadCall(name);
    if(name=="setjmp" || name=="_setjmp") return cpu.jump(false);
    if(name=="longjmp" || name=="_longjmp") return cpu.jump(true);
    if(name=="newlocale") {
        const auto locale=cpu.text(b,64);
        if(locale!="C" && locale!="POSIX" && locale!="C.UTF-8" && locale!="")
            throw Unsupported("locale requested beyond C/UTF-8");
        if(c) return c;
        auto tag=allocate(16);
        cpu.store<u32>(tag,(locale=="C" || locale=="POSIX")?1:4);
        return tag;
    }
    if(name=="uselocale") {
        auto old=cpu.load<u64>(tlsBase+0x108);
        if(a) cpu.store<u64>(tlsBase+0x108,a);
        return old?old:~0ull;
    }
    if(name=="freelocale") {
        deallocate(a);return 0;
    }
    if(name=="__ctype_get_mb_cur_max") {
        auto locale=cpu.load<u64>(tlsBase+0x108);
        return !locale || locale==~0ull?1:cpu.load<u32>(locale);
    }
    if(name=="mbtowc") {
        if(!b) return 0; // query/reset a stateless encoding
        auto invalid=[&](){cpu.store<u32>(tlsBase+0x100,84);return ~0ull;};
        if(!c) return invalid();
        const auto first=cpu.load<u8>(b);
        auto locale=cpu.load<u64>(tlsBase+0x108);
        u32 cp=first,n=1;
        if(first>=128 && locale && locale!=~0ull && cpu.load<u32>(locale)==4) {
            if(first<0xc2 || first>0xf4) return invalid();
            n=first<0xe0?2:first<0xf0?3:4;
            if(c<n) return invalid();
            cp=first&(0x7f>>n);
            for(u32 i=1;i<n;++i) {
                auto v=cpu.load<u8>(b+i);
                if((v&0xc0)!=0x80) return invalid();
                cp=(cp<<6)|(v&0x3f);
            }
            if((n==3 && cp<0x800) || (n==4 && cp<0x10000) ||
               cp>0x10ffff || (cp>=0xd800 && cp<=0xdfff)) return invalid();
        }
        if(a) cpu.store<u32>(a,cp);
        return cp?n:0;
    }
    if(name=="mktime" || name=="timegm") {
        std::tm fields{};
        int* parts[]={&fields.tm_sec,&fields.tm_min,&fields.tm_hour,&fields.tm_mday,&fields.tm_mon,&fields.tm_year,
                      &fields.tm_wday,&fields.tm_yday,&fields.tm_isdst};
        for(size_t i=0;i<std::size(parts);++i) *parts[i]=cpu.load<int>(a+i*4);
        if(fields.tm_year<69 || fields.tm_year>1101) return ~0ull;
        const auto result=name=="mktime"?_mktime64(&fields):_mkgmtime64(&fields);
        if(result>=0) {
            for(size_t i=0;i<std::size(parts);++i) cpu.store<int>(a+i*4,*parts[i]);
            auto copy=fields;
            cpu.store<u64>(a+40,u64(_mkgmtime64(&copy)-result));
        }
        return u64(result);
    }
    if(name=="difftime") {
        cpu.set(UC_ARM64_REG_D0,std::bit_cast<u64>(double(std::int64_t(a))-double(std::int64_t(b))));
        return 0;
    }
    if(name=="localtime" || name=="localtime_r" || name=="gmtime" || name=="gmtime_r") {
        const auto seconds=cpu.load<__time64_t>(a);
        const bool local=name.starts_with("local");
        std::tm fields{};
        if((local?_localtime64_s(&fields,&seconds):_gmtime64_s(&fields,&seconds))!=0) {
            cpu.store<u32>(tlsBase+0x100,75);
            return 0;
        }
        const auto out=name.ends_with("_r")?b:tlsBase+0x400;
        const std::int32_t parts[]={fields.tm_sec,fields.tm_min,fields.tm_hour,fields.tm_mday,fields.tm_mon,
            fields.tm_year,fields.tm_wday,fields.tm_yday,fields.tm_isdst,0};
        cpu.put(out,{reinterpret_cast<const u8*>(parts),sizeof(parts)});
        auto copy=fields;
        const auto offset=local?(_mkgmtime64(&copy)-seconds):0;
        const auto zone=local?tlsBase+0x480:tlsBase+0x4c0;
        const auto magnitude=std::abs(offset);
        auto label=local?format("UTC{}{:02}:{:02}",offset<0?'-':'+',magnitude/3600,(magnitude%3600)/60):"UTC";
        cpu.put(zone,{reinterpret_cast<const u8*>(label.c_str()),label.size()+1});
        cpu.store<u64>(out+40,u64(offset));
        cpu.store<u64>(out+48,zone);
        return out;
    }
    if(name=="strftime") {
        if(!b) return 0;
        require(b<=65536,"strftime destination limit");
        const auto fmt=cpu.text(c,512);
        for(size_t i=0;i<fmt.size();++i) {
            if(fmt[i]=='%' && (++i==fmt.size() || "aAbBcdHIjmMpSUwWxXyY%"sv.find(fmt[i])==string::npos))
                throw Unsupported("guest time format "+fmt);
        }
        std::tm stamp{};
        int* fields[]={&stamp.tm_sec,&stamp.tm_min,&stamp.tm_hour,&stamp.tm_mday,&stamp.tm_mon,
                      &stamp.tm_year,&stamp.tm_wday,&stamp.tm_yday,&stamp.tm_isdst};
        for(size_t i=0;i<std::size(fields);++i) *fields[i]=cpu.load<int>(d+i*4);
        require(u32(stamp.tm_sec)<61 && u32(stamp.tm_min)<60 && u32(stamp.tm_hour)<24 &&
                stamp.tm_mday>=1 && stamp.tm_mday<=31 && u32(stamp.tm_mon)<12 && u32(stamp.tm_wday)<7 &&
                u32(stamp.tm_yday)<366 && u32(stamp.tm_year)<8100,"invalid calendar fields");
        string temp(b,'\0');
        auto n=std::strftime(temp.data(),temp.size(),fmt.c_str(),&stamp);
        if(n) cpu.put(a,{reinterpret_cast<const u8*>(temp.c_str()),n+1});
        return n;
    }
    if(name=="time") {
        const auto seconds=u64(std::time(nullptr));
        if(a) cpu.store<u64>(a,seconds);
        return seconds;
    }
    if(name=="clock") {
        FILETIME start{},end{},kernel{},user{};
        require(GetProcessTimes(GetCurrentProcess(),&start,&end,&kernel,&user)!=0,"process times");
        auto ticks=[](FILETIME x){return (u64(x.dwHighDateTime)<<32)|x.dwLowDateTime;};
        return (ticks(kernel)+ticks(user))/10;
    }
    if(name=="glGetIntegerv" && screen.ready && screen.graphics) {
        if(u32(a)==0x86a3) return 0; // No compressed formats to write.
        const auto value=screen.graphics->integer(u32(a));
        cpu.store<u32>(b,value);
        std::cout<<format("GLES native glGetIntegerv({:#x}) value={}\n",a,value);
        return 0;
    }
    if(name=="glGetError" && screen.ready && screen.graphics) return 0; // all unsupported GL requests throw
    if(name=="glGetString" && screen.ready && screen.graphics) {
        const auto value=screen.graphics->query(u32(a));
        const auto key=format("glGetString({:#x})",u32(a));
        if(!imports.contains(key)) {
            imports[key]=copyString(value);
            std::cout<<format("GLES native {} value={}\n",key,value);
        }
        return imports.at(key);
    }
    if(screen.ready && name.starts_with("gl") && name.size()>2 && name[2]>='A' && name[2]<='Z') {
        if(auto result=screen.graphics->shaderCommand(cpu,name)) return *result;
        if(name=="glGenBuffers" || name=="glDeleteBuffers" || name=="glBufferData" || name=="glBufferSubData" ||
           name=="glCompressedTexImage2D" ||
           name=="glGenTextures" || name=="glDeleteTextures" || name=="glTexImage2D" || name=="glTexSubImage2D") {
            screen.graphics->resourceCommand(cpu,name);
        } else if(name=="glTexParameterf") {
            auto param=std::bit_cast<float>(u32(cpu.reg(UC_ARM64_REG_S0)));
            if(!(param>=0 && param<=65535) || float(u32(param))!=param) throw Unsupported("glTexParameterf value");
            screen.graphics->setState("glTexParameteri",u32(a),u32(b),u32(param),0);
        } else if(name=="glClearDepthf" || name=="glClearColor" || name=="glDepthRangef" || name=="glLineWidth") {
            auto scalar=[&](int i){return u32(cpu.reg(UC_ARM64_REG_S0+i));};
            screen.graphics->setState(name,scalar(0),scalar(1),scalar(2),scalar(3));
        } else screen.graphics->setState(name,u32(a),u32(b),u32(c),u32(d));
        return 0;
    }
    if(screen.game) if(auto answer=nativeIo(name)) return *answer;
    if(name=="fopen" || name=="fopen64" || name=="open") {
        auto path=cpu.text(a,1024);
        const auto mode=name=="open"?format("{:#x}",b):cpu.text(b,32);
        if(path=="/dev/urandom" && (mode=="rb" || mode=="r" || (name=="open" && (u32(b)&~0x80000u)==0))) {
            auto handle=name=="open"?nextFd++:allocate(256);
            randomStreams.insert(handle);
            return handle;
        }
        if(path.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:/")!=path.npos)
            throw Unsupported("non-ASCII guest file name");
        throw Unsupported(format("{} {} mode={}",name,path,mode));
    }
    if((name=="fread" && randomStreams.contains(d)) || (name=="read" && randomStreams.contains(a))) {
        auto step=name=="fread"?b:1ull;
        if(!step || !c) return 0;
        require(c<=(16ull<<20)/step,"urandom request too large");
        Buffer random(step*c);
        require(BCryptGenRandom(nullptr,random.data(),ULONG(random.size()),BCRYPT_USE_SYSTEM_PREFERRED_RNG)==0,
                "system random provider failed");
        cpu.put(name=="fread"?a:b,random);
        return c;
    }
    if(name=="fclose" && randomStreams.erase(a)) {
        deallocate(a);
        return 0;
    }
    if(name.starts_with("pthread_") || name.starts_with("sched_") || name=="usleep" || name=="nanosleep" ||
       name=="gettid" || name=="clock_gettime" || name=="gettimeofday" || name=="times" ||
       (name=="sysconf" && a==6))
        return threadCall(name);
    if(name=="close") {
        if(randomStreams.erase(a)) return 0;
        if(!descriptors.erase(u32(a))) throw Unsupported(format("close unknown descriptor {}",a));
        return 0;
    }
    if(name=="dlsym") {
        auto symbol=cpu.text(b,2048);
        for(const auto& m:modules) if(m.base==a) {
            auto addr=m.symbol(symbol);
            if(symbol=="JNI_OnLoad" || symbol.ends_with("_GameRenderer_nativeInit") ||
                symbol.ends_with("_GameRenderer_nativeRender") || symbol.ends_with("_GameGLSurfaceView_nativeOnTouch"))
                std::cout<<format("DLSYM {}!{} +{:#x}\n",m.name,symbol,addr-m.base);
            return addr;
        }
        throw Unsupported("dlsym handle for "+symbol);
    }
    if(name=="dladdr") {
        for(const auto& mod:modules) {
            if(a<mod.base || a>=mod.base+mod.extent) continue;
            const auto path=baseDir+"/lib/arm64/"+mod.name;
            cpu.store<u64>(b,copyString(path));
            cpu.store<u64>(b+8,mod.base);
            cpu.store<u64>(b+16,0);
            cpu.store<u64>(b+24,0);
            for(const auto& [sym,addr]:mod.symbols) if(addr==a) {
                cpu.store<u64>(b+16,copyString(sym));
                cpu.store<u64>(b+24,addr);
                break;
            }
            return 1;
        }
        return 0;
    }
    if(name=="__system_property_get") {
        const auto key=cpu.text(a,128);
        static const std::map<string,string> props={{"ro.build.version.sdk","28"},
            {"ro.product.cpu.abi","arm64-v8a"},{"ro.product.cpu.abilist","arm64-v8a"}};
        auto it=props.find(key);
        const string value=it==props.end()?"":it->second;
        std::cout<<"PROPERTY "<<key<<" "<<(value.empty()?"absent":value)<<"\n";
        cpu.put(b,{reinterpret_cast<const u8*>(value.c_str()),value.size()+1});
        return value.size();
    }
    if(name=="getauxval") {
        if(a==16) return 3; // ASIMD + FP
        if(a==26) return 0; // HWCAP2
        if(a==6) return 4096;
        throw Unsupported(format("getauxval({})",a));
    }
    if(name=="posix_memalign") {
        if(b<8 || (b&(b-1))) return 22;
        cpu.store<u64>(a,allocate(c,b));
        return 0;
    }
    // Android AArch64 wchar_t is 32 bits. Never route it to Windows wchar_t APIs.
    if(name=="wmemcpy" || name=="wmemmove") {
        require(c<=16ull<<20,"wide copy size");
        cpu.put(a,cpu.bytes(b,c*4));return a;
    }
    if(name=="wmemset") {
        require(c<=16ull<<20,"wide fill size");
        std::vector<u32> data(c,u32(b));
        cpu.put(a,{reinterpret_cast<const u8*>(data.data()),c*4});return a;
    }
    if(name=="wcslen" || name=="wmemcmp" || name=="wcscmp") {
        for(u64 i=0;i<(1ull<<20);++i) {
            if(name=="wmemcmp" && i>=c) return 0;
            auto x=cpu.load<std::int32_t>(a+i*4);
            if(name=="wcslen") {if(!x) return i;continue;}
            auto y=cpu.load<std::int32_t>(b+i*4);
            if(x!=y) return x<y?u64(-1):1;
            if(!x && name=="wcscmp") return 0;
        }
        throw Unsupported("wide string size");
    }
    if(name=="puts" || name=="putchar") {
        const auto bytes=name=="puts"?cpu.text(a,65536).size()+1:1;
        std::cout<<"GUEST_LOG "<<name<<" bytes="<<bytes<<" content=omitted\n";
        return name=="puts"?bytes:u8(a);
    }
    if(name=="sprintf" || name=="snprintf" || name=="vsnprintf" || name=="vsprintf" || name=="printf") {
        const bool log=name=="printf",list=name=="vsnprintf" || name=="vsprintf",bounded=name=="snprintf" || name=="vsnprintf";
        auto va=bounded?d:c;
        auto fmt=cpu.text(log?a:bounded?c:b,1024);
        const u64 capacityBytes=bounded?b:65536;
        unsigned gp=0,fp=0;
        auto nextWord=[&](){return list?javaArg(1,va,gp++):cpu.arg((log?1:bounded?3:2)+gp++);};
        string out;
        for(size_t at=0;at<fmt.size();++at) {
            if(fmt[at]!='%') {out+=fmt[at];continue;}
            require(++at<fmt.size() && gp<64 && out.size()<65536,"guest printf limit");
            unsigned width=0,precision=6;
            const bool alternate=fmt[at]=='#';
            if(alternate) require(++at<fmt.size(),"truncated alternate printf field");
            const bool pad=fmt[at]=='0';
            while(at<fmt.size() && fmt[at]>='0' && fmt[at]<='9') {
                width=width*10+fmt[at++]-'0';
                require(width<=4096,"printf width");
            }
            if(at<fmt.size() && fmt[at]=='.') {
                ++at;precision=0;
                while(at<fmt.size() && fmt[at]>='0' && fmt[at]<='9') {
                    precision=precision*10+fmt[at++]-'0';
                    require(precision<=128,"printf precision");
                }
                if(at==fmt.size() || string_view("fgGeE").find(fmt[at])==string_view::npos)
                    throw Unsupported("printf precision specifier");
            }
            require(at<fmt.size(),"truncated printf field");
            if(alternate && string_view("fgGeE").find(fmt[at])==string_view::npos)
                throw Unsupported("printf alternate form");
            auto begin=out.size();
            if(fmt[at]=='l' || fmt[at]=='z') {
                const char length=fmt[at++];
                if(length=='l' && at<fmt.size() && fmt[at]=='l') ++at;
                require(at<fmt.size(),"truncated guest printf field");
                switch(fmt[at]) {
                case 'i':case 'd':out+=std::to_string(std::int64_t(nextWord()));break;
                case 'u':out+=std::to_string(nextWord());break;
                case 'x':out+=format("{:x}",nextWord());break;
                default:throw Unsupported("guest printf long specifier");
                }
            } else switch(fmt[at]) {
            case '%':out+='%';break;
            case 's':{auto p=nextWord();out+=p?cpu.text(p,16384):"(null)";break;}
            case 'd':case 'i':out+=std::to_string(std::int32_t(nextWord()));break;
            case 'u':out+=std::to_string(u32(nextWord()));break;
            case 'x':out+=format("{:x}",u32(nextWord()));break;
            case 'X':out+=format("{:X}",u32(nextWord()));break;
            case 'p':out+=format("{:#x}",nextWord());break;
            case 'c':out+=char(nextWord());break;
            case 'f':case 'e':case 'E':case 'g':case 'G':{
                double number;
                if(list) {
                    const auto off=std::int64_t(cpu.load<std::int32_t>(va+28))+16ll*fp++;
                    if(off>=0) throw Unsupported("stack float in vsnprintf");
                    number=cpu.load<double>(cpu.load<u64>(va+16)+off);
                } else {
                    require(fp<8,"stack float in printf");
                    number=std::bit_cast<double>(cpu.reg(UC_ARM64_REG_D0+fp++));
                }
                // Only fixed host format strings reach the formatter. Keep the
                // decimal point and significant trailing zeroes with %#.16g.
                switch(fmt[at]) {
                case 'g':out+=alternate?format("{:#.{}g}",number,precision):format("{:.{}g}",number,precision);break;
                case 'G':out+=alternate?format("{:#.{}G}",number,precision):format("{:.{}G}",number,precision);break;
                case 'e':out+=alternate?format("{:#.{}e}",number,precision):format("{:.{}e}",number,precision);break;
                case 'E':out+=alternate?format("{:#.{}E}",number,precision):format("{:.{}E}",number,precision);break;
                default:out+=alternate?format("{:#.{}f}",number,precision):format("{:.{}f}",number,precision);break;
                }
                break;
            }
            default:throw Unsupported("guest printf format "+fmt);
            }
            if(out.size()-begin<width)
                out.insert(begin+(pad && begin<out.size() && out[begin]=='-'),width-(out.size()-begin),pad?'0':' ');
        }
        require(out.size()<65536,"guest printf output limit");
        if(log) {
            std::cout<<"GUEST_LOG printf bytes="<<out.size()<<" content=omitted\n";
        } else if(capacityBytes) {
            auto n=std::min<u64>(capacityBytes-1,out.size());
            cpu.put(a,{reinterpret_cast<const u8*>(out.data()),n});
            cpu.store<u8>(a+n,0);
        }
        return out.size();
    }
    if(name=="sscanf") {
        const auto spec=cpu.text(b,128),input=cpu.text(a,8192);
        if(spec.find('[')!=string::npos) {
            // Bounded scansets and literal separators used by the in-memory URL parser.
            unsigned fields=0;
            size_t pos=0;
            for(size_t i=0;i<spec.size();) {
                if(pos==input.size()) return fields?fields:u32(-1);
                if(spec[i++]!='%') {
                    if(input[pos++]!=spec[i-1]) break;
                    continue;
                }
                bool discard=spec.at(i)=='*';
                if(discard) ++i;
                size_t width=0;
                while(i<spec.size() && spec[i]>='0' && spec[i]<='9') {
                    width=10*width+spec[i++]-'0';
                    require(width<65536,"scanset width");
                }
                size_t start=pos,limit=width?std::min(input.size(),pos+width):input.size();
                if(spec.at(i)=='[') {
                    bool invert=spec.at(++i)=='^';
                    if(invert) ++i;
                    auto endSet=spec.find(']',i+(spec.at(i)==']'));
                    require(endSet!=string::npos,"bad scanset");
                    const auto chars=spec.substr(i,endSet-i);
                    if(chars.find('-')!=string::npos) throw Unsupported("scanf range "+spec);
                    while(pos<limit && ((chars.find(input[pos])!=string::npos)!=invert)) ++pos;
                    i=endSet+1;
                    if(start==pos) break;
                    if(!discard) {
                        require(fields<16,"scanset fields");
                        auto dst=cpu.arg(2+fields++);
                        cpu.put(dst,{reinterpret_cast<const u8*>(input.data()+start),pos-start});
                        cpu.store<u8>(dst+pos-start,0);
                    }
                } else if(spec[i]=='d' || spec[i]=='u') {
                    ++i;
                    std::int32_t number=0;
                    auto parsed=std::from_chars(input.data()+pos,input.data()+limit,number);
                    if(parsed.ec!=std::errc{}) break;
                    pos=parsed.ptr-input.data();
                    if(!discard) cpu.store<u32>(cpu.arg(2+fields++),u32(number));
                } else throw Unsupported("mixed scanf "+spec);
            }
            return fields;
        }
        const char* p=input.data();
        const auto end=p+input.size();
        auto space=[](char ch){return ch==' ' || (ch>=9 && ch<=13);};
        if(spec=="%f %f" || spec=="%f %f %f" || spec=="%f %f %f %f") {
            const unsigned count=unsigned((spec.size()+1)/3);
            for(unsigned n=0;n<count;n++) {
                while(p!=end && space(*p)) ++p;
                if(p==end) return n?n:u32(-1);
                if(*p=='+') {
                    ++p;
                    if(p==end || *p=='-' || *p=='+') return n;
                }
                float value=0;
                const auto parsed=std::from_chars(p,end,value);
                if(parsed.ec!=std::errc{}) return n;
                cpu.store<float>(cpu.arg(2+n),value);
                p=parsed.ptr;
            }
            return count;
        }
        if(spec=="%*s %d") {
            while(p!=end && space(*p)) ++p;
            while(p!=end && !space(*p)) ++p;
        } else if(spec!="%d" && spec!="%lf" && spec!="%f" && spec!="%u" && spec!="%x")
            throw Unsupported("sscanf format "+spec);
        while(p!=end && space(*p)) ++p;
        if(p==end) return ~0ull;
        if(*p=='+') ++p;
        if(spec=="%lf" || spec=="%f") {
            double value=0;
            if(std::from_chars(p,end,value).ec!=std::errc{}) return 0;
            if(spec=="%lf") cpu.store<double>(c,value);
            else cpu.store<float>(c,float(value));
            return 1;
        }
        if(spec=="%x" || spec=="%u") {
            if(spec=="%x" && end-p>2 && *p=='0' && (p[1]=='x' || p[1]=='X')) p+=2;
            u32 value=0;
            if(std::from_chars(p,end,value,spec=="%x"?16:10).ec!=std::errc{}) return 0;
            cpu.store<u32>(c,value);
            return 1;
        }
        std::int32_t n=0;
        auto result=std::from_chars(p,end,n);
        if(result.ec!=std::errc{}) return 0;
        cpu.store<std::int32_t>(c,n);
        return 1;
    }
    if(name=="qsort") {
        if(b<2) return 0;
        require(b<=131072 && c && c<=(16<<20)/b && d,"qsort limits");
        // Compare guest pointers only. Use bounded merges, even for a non-total guest comparator.
        auto original=cpu.bytes(a,b*c);
        Buffer sorted(original.size());
        std::vector<u64> order(b),scratch(b);
        for(u64 i=0;i<b;++i) order[i]=i;
        for(u64 width=1;width<b;width*=2) {
            for(u64 pos=0;pos<b;pos+=2*width) {
                auto mid=std::min(pos+width,b),end=std::min(pos+width*2,b),left=pos,right=mid;
                for(auto i=pos;i<end;++i) {
                    if(right==end || (left<mid && std::int32_t(cpu.call(d,{a+c*order[left],a+c*order[right]}))<=0))
                        scratch[i]=order[left++];
                    else scratch[i]=order[right++];
                }
            }
            order.swap(scratch);
        }
        for(u64 i=0;i<b;++i) std::memcpy(sorted.data()+c*i,original.data()+c*order[i],c);
        cpu.put(a,sorted);
        return 0;
    }
    if(name=="strtok" || name=="strtok_r") {
        const auto save=name=="strtok"?tlsBase+0x130:c;
        const auto start=a?a:cpu.load<u64>(save);
        if(!start) return 0;
        const auto delimiters=cpu.text(b),input=cpu.text(start,1<<20);
        const auto head=input.find_first_not_of(delimiters);
        if(head==string::npos) {cpu.store<u64>(save,0);return 0;}
        const auto end=input.find_first_of(delimiters,head);
        if(end!=string::npos) cpu.store<u8>(start+end,0);
        cpu.store<u64>(save,end==string::npos?0:start+end+1);
        return start+head;
    }
    // Bionic starts in the C locale. No Windows locale or wchar_t conversions.
    if(name=="toupper" || name=="toupper_l" || name=="towupper_l") return u32(a)>='a' && u32(a)<='z'?u32(a)-32:u32(a);
    if(name=="tolower" || name=="tolower_l" || name=="towlower_l") return u32(a)>='A' && u32(a)<='Z'?u32(a)+32:u32(a);
    if(name.starts_with("is")) {
        u32 x=u32(a);
        bool digit=x>='0' && x<='9',upper=x>='A' && x<='Z',lower=x>='a' && x<='z';
        if(name=="iscntrl") return x<32 || x==127;
        if(name=="isupper") return upper;
        if(name=="islower") return lower;
        if(name=="isdigit") return digit;
        if(name=="isalpha") return upper || lower;
        if(name=="isalnum") return upper || lower || digit;
        if(name=="isxdigit") return digit || (upper && x<='F') || (lower && x<='f');
        if(name=="isprint") return x>=32 && x<127;
        if(name=="isgraph") return x>32 && x<127;
        if(name=="ispunct") return x>32 && x<127 && !upper && !lower && !digit;
        if(name=="isspace") return x==32 || (x>=9 && x<=13);
        if(name=="isblank") return x==32 || x==9;
    }
    if(name=="atoi" || name=="atol") {
        auto text=cpu.text(a,1<<20);
        auto start=text.find_first_not_of(" \t\r\n\v\f");
        if(start==text.npos) return 0;
        std::int64_t x=0;
        if(text[start]=='+') ++start;
        const auto parsed=std::from_chars(text.data()+start,text.data()+text.size(),x);
        require(parsed.ec!=std::errc::result_out_of_range,"integer parsing overflow");
        return name=="atoi"?u32(x):u64(x);
    }
    if(name=="strncasecmp") {
        auto lower=[](u8 x){return x>='A' && x<='Z'?x+32:int(x);};
        auto size=c;
        for(u64 i=0;i<size;++i) {
            require(i<(1ull<<20),"string comparison bound");
            auto x=lower(cpu.load<u8>(a+i)),y=lower(cpu.load<u8>(b+i));
            if(x!=y || !x) return u64(x-y);
        }
        return 0;
    }
    if(name=="strdup") return copyString(cpu.text(a,1<<20));
    if(name=="strchr" || name=="strrchr") {
        auto str=cpu.text(a,1<<20);
        if(!u8(b)) return a+str.size();
        auto pos=name=="strchr"?str.find(char(b)):str.rfind(char(b));
        return pos==str.npos?0:a+pos;
    }
    if(name=="strpbrk" || name=="strcspn") {
        auto source=cpu.text(a,1<<20);
        auto first=source.find_first_of(cpu.text(b,1<<20));
        if(name=="strcspn") return first==string::npos?source.size():first;
        return first==string::npos?0:a+first;
    }
    if(name=="strncat") {
        require(c<=1<<20,"strncat count");
        const auto length=cpu.text(a,1<<20).size();
        auto src=cpu.text(b,1<<20);
        src.resize(std::min(src.size(),size_t(c)));
        cpu.put(a+length,{reinterpret_cast<const u8*>(src.c_str()),src.size()+1});
        return a;
    }
    if(name=="strstr") {
        return cpu.findString(a,b);
    }
    if(name=="memchr") {
        auto bytes=cpu.bytes(a,c);
        auto it=std::find(bytes.begin(),bytes.end(),u8(b));
        return it==bytes.end()?0:a+std::distance(bytes.begin(),it);
    }
    if(name=="strcoll_l") return u64(cpu.text(a).compare(cpu.text(b)));
    if(name=="strnlen") {
        require(b<=64ull<<20,"string length bound");
        return cpu.length(a,b);
    }
    if(name=="strcpy") {
        auto text=cpu.text(b,1<<20);
        cpu.put(a,{reinterpret_cast<const u8*>(text.c_str()),text.size()+1});
        return a;
    }
    if(name=="strcat" || name=="strlcpy") {
        auto s=cpu.text(b,1<<20);
        const bool append=name=="strcat";
        if(append || c) {
            auto offset=append?cpu.text(a,1<<20).size():0;
            auto n=append?s.size():std::min(c-1,s.size());
            cpu.put(a+offset,{reinterpret_cast<const u8*>(s.data()),n});
            cpu.store<u8>(a+offset+n,0);
        }
        return append?a:s.size();
    }
    if(name=="uncompress") {
        const auto n=cpu.load<u64>(b);
        require(n<=64ull<<20 && d<=64ull<<20,"zlib size limit");
        Buffer output(n);
        const auto input=cpu.bytes(c,d);
        uLongf size=static_cast<uLongf>(n);
        const int status=uncompress(output.data(),&size,input.data(),static_cast<uLong>(d));
        std::cout<<format("ZLIB input={} output={} status={}\n",d,size,status);
        if(status==Z_OK) cpu.put(a,Bytes(output).first(size));
        cpu.store<u64>(b,size);
        return u64(status);
    }
    if(name=="VM[4]" || name=="VM[7]") {
        require(a==vm && b && envTable,"invalid AttachCurrentThread");
        if(!env) {
            env=allocate(8);
            cpu.store<u64>(env,envTable);
            std::cout<<format("JNI attach thread={:#x} env={:#x}\n",running,env);
        }
        cpu.store<u64>(b,env);
        return 0;
    }
    if(name=="VM[5]") {
        require(a==vm,"invalid DetachCurrentThread");
        if(!env) return u64(-2);
        detachEnv();
        return 0;
    }
    if(name=="VM[6]") {
        require(a==vm && b,"invalid GetEnv arguments");
        if(!env) {cpu.store<u64>(b,0);return u64(-2);}
        if(c!=0x10004 && c!=0x10006 && c!=0x10002) return u64(-3);
        cpu.store<u64>(b,env);
        return 0;
    }
    if(name.starts_with("JNI[")) return jni(std::stoul(name.substr(4)));
    if(name=="atof" || name=="strtod" || name=="strtof" || name=="strtold" || name=="strtold_l") {
        const auto text=cpu.text(a,1<<20);
        const auto first=text.find_first_not_of(" \t\r\n\v\f");
        u64 consumed=0;
        double output=0;
        if(first!=string::npos) {
            auto parsed=std::from_chars(text.data()+first+(text[first]=='+'),text.data()+text.size(),output);
            if(parsed.ec==std::errc{}) consumed=parsed.ptr-text.data();
            if(parsed.ec==std::errc::result_out_of_range) throw Unsupported("floating point range");
        }
        if(name!="atof" && b) cpu.store<u64>(b,a+consumed);
        if(name=="strtof") cpu.set(UC_ARM64_REG_S0,std::bit_cast<u32>(float(output)));
        else if(name=="strtold" || name=="strtold_l") cpu.setLongDouble(output);
        else cpu.set(UC_ARM64_REG_D0,std::bit_cast<u64>(output));
        return 0;
    }
    if(name=="strtol" || name=="strtoul" || name=="strtoll" || name=="strtoull" ||
       name=="strtoll_l" || name=="strtoull_l") {
        const auto text=cpu.text(a,1<<20);
        auto pos=text.find_first_not_of(" \t\r\n\v\f");
        u32 base=u32(c);
        require(!base || (base>=2 && base<=36),"strtol radix");
        u64 consumed=0,number=0;
        if(pos!=string::npos) {
            const bool neg=text[pos]=='-';
            if(neg || text[pos]=='+') ++pos;
            if((!base || base==16) && text[pos]=='0' && pos+2<text.size() &&
               (text[pos+1]=='x' || text[pos+1]=='X') && string_view("0123456789abcdefABCDEF").find(text[pos+2])!=string_view::npos) {
                pos+=2;base=16;
            }
            if(!base) base=text[pos]=='0'?8:10;
            auto result=std::from_chars(text.data()+pos,text.data()+text.size(),number,int(base));
            bool isUnsigned=name.starts_with("strtou");
            if(result.ec!=std::errc::invalid_argument) consumed=result.ptr-text.data();
            if(result.ec==std::errc::result_out_of_range || (!isUnsigned && number>u64(INT64_MAX)+u64(neg))) {
                cpu.store<u32>(tlsBase+0x100,34);
                number=isUnsigned?UINT64_MAX:(neg?u64(INT64_MIN):u64(INT64_MAX));
            } else if(neg) number=0-number;
        }
        if(b) cpu.store<u64>(b,a+consumed);
        return number;
    }
    if(name=="div") {
        const auto dividend=std::int32_t(a),divisor=std::int32_t(b);
        require(divisor && !(dividend==INT32_MIN && divisor==-1),"guest division domain");
        return u32(dividend/divisor)|(u64(u32(dividend%divisor))<<32);
    }
    if(name=="__isnanf" || name=="__isinff" || name=="__signbitf") {
        auto x=std::bit_cast<float>(u32(cpu.reg(UC_ARM64_REG_S0)));
        return name=="__isnanf"?std::isnan(x):name=="__isinff"?std::isinf(x):std::signbit(x);
    }
    if(name=="__signbit" || name=="isnan" || name=="isinf") {
        const auto x=std::bit_cast<double>(cpu.reg(UC_ARM64_REG_D0));
        return name=="isnan"?std::isnan(x):name=="isinf"?std::isinf(x):std::signbit(x);
    }
    {
        const bool single=name.ends_with('f') && name!="modf";
        const auto fn=string_view(name).substr(0,name.size()-(single?1:0));
        auto fp=[&](int n)->double {return single?double(std::bit_cast<float>(u32(cpu.reg(UC_ARM64_REG_S0+n)))):
                                                   std::bit_cast<double>(cpu.reg(UC_ARM64_REG_D0+n));};
        auto output=[&](double x)->u64 {
            if(single) cpu.set(UC_ARM64_REG_S0,std::bit_cast<u32>(float(x)));
            else cpu.set(UC_ARM64_REG_D0,std::bit_cast<u64>(x));
            return 0;
        };
        if(fn=="frexp") {
            int exponent=0;
            const auto part=std::frexp(fp(0),&exponent);
            cpu.store<int>(a,exponent);
            return output(part);
        }
        if(fn=="modf") {
            double integer=0;
            const auto part=std::modf(fp(0),&integer);
            if(single) cpu.store<float>(a,float(integer));
            else cpu.store<double>(a,integer);
            return output(part);
        }
        if(fn=="acos") return output(std::acos(fp(0)));
        if(fn=="asin") return output(std::asin(fp(0)));
        if(fn=="atan") return output(std::atan(fp(0)));
        if(fn=="sin") return output(std::sin(fp(0)));
        if(fn=="cos") return output(std::cos(fp(0)));
        if(fn=="tan") return output(std::tan(fp(0)));
        if(fn=="sinh") return output(std::sinh(fp(0)));
        if(fn=="cosh") return output(std::cosh(fp(0)));
        if(fn=="tanh") return output(std::tanh(fp(0)));
        if(fn=="exp") return output(std::exp(fp(0)));
        if(fn=="log") return output(std::log(fp(0)));
        if(fn=="log10") return output(std::log10(fp(0)));
        if(fn=="atan2") return output(std::atan2(fp(0),fp(1)));
        if(fn=="pow") return output(std::pow(fp(0),fp(1)));
        if(fn=="fmod") return output(std::fmod(fp(0),fp(1)));
        if(fn=="ldexp") return output(std::ldexp(fp(0),std::int32_t(a)));
    }
    throw Unsupported(format("{} LR={:#x} args={:#x},{:#x},{:#x},{:#x}",name,cpu.reg(UC_ARM64_REG_LR),a,b,c,d));
}
u64 Android::newRef(Object value,bool global) {
    return alias(std::make_shared<Object>(std::move(value)),global);
}
u64 Android::alias(Ref value,bool global) {
    auto h=allocate(8);
    refs.emplace(h,std::move(value));
    if(!global) locals.back().push_back(h);
    return h;
}
Android::Object& Android::object(u64 id) {
    if(!refs.contains(id)) throw Unsupported(format("invalid JNI reference {:#x}",id));
    return *refs.at(id);
}
u64 Android::jni(unsigned slot) {
    const auto a=cpu.arg(0),b=cpu.arg(1),c=cpu.arg(2),d=cpu.arg(3);
    require(env && a==env,"unexpected JNIEnv");
    switch(slot) {
    case 4: return 0x10006; // GetVersion
    case 6: {
        auto key=cpu.text(b);
        std::cout<<"FIND_CLASS "<<key<<'\n';
        static constexpr string_view supported[]={
            "java/security/KeyFactory","java/security/Signature","java/security/spec/X509EncodedKeySpec",
            "java/security/SecureRandom","java/security/NoSuchAlgorithmException","java/security/spec/InvalidKeySpecException",
            "java/lang/String","java/lang/Class","[B","java/lang/Long","java/util/HashSet",
            "javax/crypto/spec/SecretKeySpec","javax/crypto/spec/GCMParameterSpec","javax/crypto/Cipher",
            "android/app/ActivityThread","android/content/Context","java/nio/ByteBuffer","android/os/Build",
            "android/content/Intent","android/os/Bundle","android/media/AudioTrack","android/os/Build$VERSION",
            "java/lang/ClassLoader"};
        if(std::ranges::find(supported,key)==std::end(supported) &&
           !(classes1 && classes1->contains(key)) && !(classes2 && classes2->contains(key))) {
            if(key.starts_with("com/gameloft/") && classes1 && classes2) {
                pendingException=std::make_shared<Object>(Object{"java/lang/NoClassDefFoundError",key});
                std::cout<<"JNI_EXCEPTION "<<pendingException->kind<<" "<<key<<"\n";
                return 0;
            }
            throw Unsupported("FindClass("+key+")");
        }
        return newRef({"java/lang/Class",key});
    }
    case 15:return pendingException?alias(pendingException):0;
    case 16:
        if(pendingException) std::cout<<"EXCEPTION_DESCRIBE "<<pendingException->kind<<"\n";
        pendingException.reset();
        return 0;
    case 17:
        if(pendingException) std::cout<<"EXCEPTION_CLEAR "<<pendingException->kind<<"\n";
        pendingException.reset();
        return 0;
    case 228:return bool(pendingException);
    case 19: // PushLocalFrame
        require(b && b<=65536 && locals.size()<64,"bad local frame capacity");
        locals.emplace_back();
        locals.back().reserve(b);
        return 0;
    case 20: { // PopLocalFrame
        require(locals.size()>1,"JNI frame underflow");
        auto saved=b?refs.at(b):Ref{};
        for(auto id:locals.back()) refs.erase(id);
        locals.pop_back();
        return b?alias(std::move(saved)):0;
    }
    case 21: case 25: return b?alias(refs.at(b),slot==21):0;
    case 24: return (!b||!c)?b==c:refs.at(b)==refs.at(c);
    case 31: return newRef({"java/lang/Class",object(b).kind});
    case 33: case 113: {
        const auto& type=object(b);
        require(type.kind=="java/lang/Class","GetMethodID class");
        const auto key=type.value+"."+cpu.text(c)+cpu.text(d);
        std::cout<<"METHOD "<<key<<'\n';
        if(!methods.contains(key)) { auto id=allocate(8);methods[key]=id;methodNames[id]=key; }
        return methods.at(key);
    }
    case 80:case 81:case 92:case 93: // CallNonvirtual{Int,Void}MethodV/A
        require(object(c).kind=="java/lang/Class" && object(c).value==object(b).kind &&
                methodNames.at(d).starts_with(object(c).value+"."),"invalid nonvirtual class");
        return javaCall(slot,b,d,cpu.arg(4));
    case 28:case 29:case 30: // NewObject
    case 34:case 35:case 36: // CallObjectMethod
    case 37:case 38:case 39: // CallBooleanMethod
    case 49:case 50:case 51: // CallIntMethod
    case 52:case 53:case 54: // CallLongMethod
    case 61:case 62:case 63: // CallVoidMethod
    case 114:case 115:case 116: // CallStaticObjectMethod
    case 117:case 118:case 119: // CallStaticBooleanMethod
    case 129:case 130:case 131: // CallStaticIntMethod
    case 132:case 133:case 134: // CallStaticLongMethod
    case 141:case 142:case 143: // CallStaticVoidMethod
        return javaCall(slot,b,c,d);
    case 135:case 136:case 137: // CallStaticFloatMethod, result in S0 per AAPCS64
        require(methodNames.at(c).ends_with(")F"),"expected float result");
        cpu.set(UC_ARM64_REG_S0,u32(javaCall(slot,b,c,d)));
        return 0;
    case 22: case 23:
        require(b!=nativeDir && b!=apksource && b!=application && b!=appInfo,"attempted to delete VM-owned reference");
        require(!b || refs.erase(b),"stale JNI reference");
        return 0;
    case 144: {
        auto key=object(b).value+"."+cpu.text(c);
        auto descriptor=cpu.text(d);
        std::cout<<"STATIC_FIELD "<<key<<" "<<descriptor<<"\n";
        if(!dexStatics.contains(key)) throw Unsupported("unknown static field "+key);
        for(const auto& [ptr,label]:fieldNames) if(label.first==key && label.second==descriptor) return ptr;
        auto ptr=allocate(8);
        fieldNames[ptr]={key,descriptor};
        return ptr;
    }
    case 145: case 146: case 150: case 151: {
        const auto& [key,type]=fieldNames.at(c);
        require(key.starts_with(object(b).value+"."),"wrong class in static field read");
        auto value=dexStatics.at(key);
        if(slot==145 && type=="Ljava/lang/String;") return alias(refs.at(value));
        if((slot==146 && type=="Z") || (slot==150 && type=="I") || (slot==151 && type=="J")) return value;
        throw Unsupported("static field type "+type);
    }
    case 167: return newRef({"java/lang/String",cpu.text(b)});
    case 168: return object(b).value.size();
    case 169: {
        const auto s=object(b);
        require(s.kind=="java/lang/String","not a string");
        if(c) cpu.store<u8>(c,1);
        return copyString(s.value);
    }
    case 170: require(c!=0,"bad UTF copy");deallocate(c);return 0;
    case 187:case 195:case 203:case 211:{
        require(object(b).kind=="[I","expected int array");
        auto& values=arrays.at(b);
        const u64 size=values.size()*4;
        if(slot==187) {
            auto result=allocate(size);
            for(size_t i=0;i<values.size();++i) cpu.store<u32>(result+4*i,u32(values[i]));
            if(c) cpu.store<u8>(c,1);
            return result;
        }
        if(slot==195) {
            require(allocations.matches(c,size) && d<=2,"bad integer release");
            if(d!=2) for(size_t i=0;i<values.size();++i) values[i]=cpu.load<u32>(c+4*i);
            if(d!=1) deallocate(c);
            return 0;
        }
        require(c<=values.size() && d<=values.size()-c,"int region bounds");
        for(u64 i=0;i<d;++i) {
            if(slot==203) cpu.store<u32>(cpu.arg(4)+4*i,u32(values[c+i]));
            else values[c+i]=cpu.load<u32>(cpu.arg(4)+4*i);
        }
        return 0;
    }
    case 222:case 223: { // Get/ReleasePrimitiveArrayCritical for the streamer's PCM byte[]
        auto& obj=object(b);
        require(obj.kind=="[B","critical primitive array type");
        auto data=std::span<u8>(reinterpret_cast<u8*>(obj.value.data()),obj.value.size());
        if(slot==222) {
            require(obj.aad.empty(),"nested critical array");
            if(obj.aux.empty()) obj.aux=std::to_string(allocate(data.size()));
            const auto out=std::stoull(obj.aux);
            cpu.put(out,data);
            if(c) cpu.store<u8>(c,1);
            obj.aad=std::to_string(running);
            return out;
        }
        require(obj.aad==std::to_string(running) && obj.aux==std::to_string(c) && u32(d)<=2,"critical release");
        if(u32(d)!=2) cpu.get(c,data);
        if(u32(d)!=1) obj.aad.clear();
        return 0;
    }
    case 171:if(arrays.contains(b)) return arrays.at(b).size();
        [[fallthrough]];
    case 184: case 192: case 200: case 208: {
        require(object(b).kind=="[B","expected byte array");
        auto& array=object(b).value;
        auto ptr=reinterpret_cast<u8*>(array.data());
        if(slot==171) return array.size();
        if(slot==184) {
            const auto result=allocate(array.size());
            cpu.put(result,{ptr,array.size()});
            if(c) cpu.store<u8>(c,1);
            return result;
        }
        if(slot==192) {
            require(allocations.matches(c,array.size()) && d<=2,"bad release mode");
            if(d!=2) cpu.get(c,{ptr,array.size()});
            if(d!=1) deallocate(c);
            return 0;
        }
        require(c<=array.size() && d<=array.size()-c,"byte array bounds");
        if(slot==208) cpu.get(cpu.arg(4),{ptr+c,d});
        else cpu.put(cpu.arg(4),{ptr+c,d});
        return 0;
    }
    case 176:
        require(b<=32ull<<20,"byte array length");
        return newRef({"[B",string(b,'\0')});
    case 215: {
        const auto type=object(b);
        require(type.kind=="java/lang/Class" && d>0 && d<=4096,"RegisterNatives arguments");
        for(u64 i=0;i<d;++i) {
            const auto ptr=c+i*24;
            const auto key=type.value+"."+cpu.text(cpu.load<u64>(ptr))+cpu.text(cpu.load<u64>(ptr+8));
            const u64 target=cpu.load<u64>(ptr+16);
            const auto* source=dexFor(type.value);
            require(source && std::ranges::any_of(source->declared(type.value),[&](const DexMethod& m){
                return m.key==key && (m.flags&0x100) && !m.code;
            }),"RegisterNatives mismatch with DEX");
            require(target && !(target&3) && std::ranges::any_of(modules,[&](const Module& m){
                return target>=m.base && target-m.base<m.extent;
            }),"RegisterNatives target outside modules");
            std::cout<<format("REGISTER {} {:#x}\n",key,target);
            registered[key]=target;
        }
        return 0;
    }
    case 219: cpu.store<u64>(b,vm);return 0;
    default: throw Unsupported(format("JNI[{}] LR={:#x} arg1={:#x}",slot,cpu.reg(UC_ARM64_REG_LR),b));
    }
}
Bytes Android::nativeBytes(const string& name) const {
    const auto& code=directLibs.at(name);
    return {reinterpret_cast<const u8*>(code.data()),code.size()};
}
void Android::startDirect(const Zip& apk,const ExpansionSet& files) {
    require(!assets && !apk.contains("classes3.dex"),"incorrect direct APK profile");
    assets=&apk;
    achievementIds=apk.achievementStrings();
    classes1.emplace(apk.deflated("classes.dex"));
    classes2.emplace(apk.deflated("classes2.dex"));
    for(string lib:{"libAndroid.so","libgenerator.so"})
        directLibs[lib]=apk.deflated("lib/arm64-v8a/"+lib);
    const auto image=nativeBytes("libAndroid.so");
    require(sha256(image)=="502fd831bcd6fe24d7e79f4ef41c3a36c7b6f02515df507c56618b4fd421d08e","direct native hash");
    std::cout<<"DIRECT package="<<pkg<<" dex=2 entry=Game bootstrap=none\n";
    // The guest sees only the two pinned byte ranges, never the host directory.
    auto mount=[&](string_view name,Bytes bytes) {
        auto path=obbDir+"/"+string(name);
        expansions.emplace(path,bytes);
        std::cout<<"DIRECT OBB "<<path<<" bytes="<<bytes.size()<<" read-only sha256="<<sha256(bytes)<<"\n";
    };
    mount(ExpansionSet::mainName,files.main);
    mount(ExpansionSet::patchName,files.patch);
    auto& core=open("libAndroid.so",0x30000000,image);
    setupJNI();
    constructors(core);
    const auto version=cpu.call(core.symbol("JNI_OnLoad"),{vm,0});
    std::cout<<format("DIRECT JNI_OnLoad {:#x} modules={}\n",version,modules.size());
    require(!pendingException && (version==0x10004 || version==0x10006) && modules.size()==1,"direct JNI_OnLoad");
}
}

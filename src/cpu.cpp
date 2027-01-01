#include "cpu.hpp"
#include "performance.hpp"
#include <thread>
#include <utility>
#include <bit>
#include <cstdlib>
#include <chrono>
#include <windows.h>

namespace sg {
thread_local bool sampleUi=false;
thread_local std::vector<u32> uiBlocks;
#include "cpu_static.inl"

// The pinned game has one permanent RX image and a RELRO jump table.
// Validate each entry after relocation, before executing any constructors.
// Other images and unrecognised stubs keep their normal indirect branches.
void Cpu::bindGameImage(u64 pcmGate,std::span<const Direct> direct) {
    require(immutableCalls.empty(),"image already bound");
    constexpr u64 first=0x30000000,end=first+0x18db000,plt=first+0x88bf90;
    constexpr u64 slots=first+0x194d560,count=0x934a;
    for(auto p=first;p<end;p+=4096)
        if(!pages.contains(p) || pages.at(p).flags!=(UC_PROT_READ|UC_PROT_EXEC)) return;
    immutableCalls.resize(count);
    u32 bound=0;
    for(u64 i=0;i<count;++i) {
        const u64 stub=plt+i*16,slot=slots+i*8;
        if(!pages.contains(down(slot)) || pages.at(down(slot)).flags!=UC_PROT_READ) continue;
        auto dest=load<u64>(slot);
        if((dest&3) || !((dest>=first && dest<end) || (dest>=gates && dest<gates+gateSize+4096))) continue;
        const auto delta=u32((down(slot)-down(stub))>>12);
        const u32 offset=u32(slot&4095);
        const std::array<u32,4> expected{
            0x90000010u | ((delta&3)<<29) | ((delta>>2)<<5),
            0xf9400211u | ((offset/8)<<10), 0x91000210u | (offset<<10), 0xd61f0220u
        };
        if(load<std::array<u32,4>>(stub)!=expected) continue;
        immutableCalls[i]=dest;
        ++bound;
    }
    // The decoder calls this conversion directly instead of through PLT.
    // Accept only its four known BL instructions in the immutable image.
    // Calling the original entry itself always remains possible for checks.
    immutableCalls.push_back(0);
    if(pcmGate>=gates && pcmGate<gates+gateSize && !(pcmGate&7)) {
        constexpr u64 target=0x3131236c;
        for(u64 site:{0x31312200ull,0x31312224ull,0x313122ccull,0x313122e8ull}) {
            if(load<u32>(site)!=(0x94000000u|u32((target-site)/4))) continue;
            immutableCalls.insert(immutableCalls.end(),{site,target,pcmGate});
            ++immutableCalls[count];
        }
        std::cout<<"CPU pcm_direct_calls="<<immutableCalls[count]<<'\n';
    }
    for(auto [site,target,gate,link]:direct) {
        if(site<first || site>=end || target<first || target>=end || gate<gates ||
           gate>=gates+gateSize || (gate&7) || (site&3) || (target&3)) continue;
        const u32 branch=(link?0x94000000u:0x14000000u)|(u32((target-site)>>2)&0x03ffffffu);
        if(load<u32>(site)!=branch) continue;
        immutableCalls.insert(immutableCalls.end(),{site,target,gate});
        ++immutableCalls[count];
    }
    for(size_t i=count+1;i<immutableCalls.size();i+=3) {
        const auto* row=&immutableCalls[i];
        directSites.emplace(u32(row[0]-first),std::pair{row[1],row[2]});
    }
    std::cout<<"STATIC hooks="<<directSites.size()<<" plt="<<bound<<'\n';
    std::cout<<"CPU immutable_links="<<bound<<'\n';
}
void Cpu::release(u64 base,u64 length) {
    require(!(base%4096) && !(length%4096) && length && base<=~0ull-length,"invalid unmap");
    require(immutableCalls.empty() || base+length<=0x30000000 || base>=0x319a3000,"immutable image release");
    auto owner=regions.find(base);
    require(owner!=regions.end() && owner->second.size==length,"partial guest region release");
    require(!paired,"release during shared execution");
    if(base>=firstFile && base<endFiles && !filePages.empty()) {
        // Retiring a view always revokes access, including direct loads from
        // compiled code. Only the low, frequently reused prefix stays committed.
        const u64 retained=base<fileWatermark?std::min(fileWatermark-base,length):0;
        if(retained) setProtection(base,retained,UC_PROT_NONE);
        if(length>retained) require(VirtualFree(arena.get()+base+retained,length-retained,MEM_DECOMMIT)!=0,
                                    "file decommit failed");
        for(u64 p=base;p<base+length;p+=4096) {
            auto& cached=lookup(p);
            if(cached.tag==p) cached={};
            filePages[(p-firstFile)>>12]={};
        }
        regions.erase(owner);
        return;
    }
    require(VirtualFree(arena.get()+base,length,MEM_DECOMMIT)!=0,"guest decommit failed");
    regions.erase(owner);
    for(u64 p=base;p<base+length;p+=4096) {
        auto& cached=lookup(p);
        if(cached.tag==p) cached={};
        if(p<indexedEnd) pageIndex[p>>12]=nullptr;
        pages.erase(p);
    }
}
void Cpu::yield(bool retry) {
    if(!depth || !onSlice) throw Unsupported("cannot park without active guest call");
    reschedule=true;
    retryImport=retry;
}
void Cpu::exitWorker() {
    require(depth>=1 && scheduling && onSlice,"invalid worker exit");
    finishing=true;
}
void Cpu::switchTo(Registers& from,Registers& to,u64 pc,u64 arg0,u64 sp,u64 tlsBase) {
    require(depth>=1 && active && &from!=&to,"invalid guest context switch");
    state.width=0;
    from.snapshot=state;
    active->swap(from.jumps);
    active->swap(to.jumps);
    if(to.snapshot) state=*to.snapshot;
    else {
        state={};
        state.memory=arena.get();
        state.owner=this;
        state.cpu.image_base=SG_BASE;
    }
    if(!to.snapshot) {
        access(pc,4,UC_PROT_EXEC);
        set(UC_ARM64_REG_PC,pc);
        set(UC_ARM64_REG_SP,sp);
        set(UC_ARM64_REG_TPIDR_EL0,tlsBase+0x8000);
        set(UC_ARM64_REG_LR,stop);
        set(UC_ARM64_REG_X0,arg0);
    }
}
void Cpu::map(u64 base,u64 len,u32 perms) {
    mapRegion(base,len,perms,false);
}
void Cpu::mapRegion(u64 base,u64 len,u32 perms,bool temporary) {
    require(len && len<=256ull*1024*1024 && !(base%4096) && !(len%4096) && base<=~0ull-len,"invalid guest mapping");
    require((perms&(UC_PROT_WRITE|UC_PROT_EXEC))!=(UC_PROT_WRITE|UC_PROT_EXEC),"W+X mapping");
    require(!paired,"map during shared execution");
    require(base+len<=SG_SPACE && base>=4096 && perms<=7,"address outside static guest window");
    require(temporary?(base>=firstFile && base+len<=endFiles && perms==UC_PROT_READ):
                      (base+len<=firstFile || base>=endFiles),"reserved file address range");
    if(temporary && poolFiles) {
        if(filePages.empty()) filePages.resize((endFiles-firstFile)>>12);
        auto* ptr=arena.get()+base;
        const auto first=(base-firstFile)>>12;
        for(u64 i=0;i<(len>>12);++i) require(!filePages[first+i].ptr,"file view overlap");
        const u64 retained=base<fileWatermark?std::min(fileWatermark-base,len):0;
        if(len>retained && VirtualAlloc(ptr+retained,len-retained,MEM_COMMIT,PAGE_READWRITE)!=ptr+retained)
            throw std::bad_alloc();
        if(retained) setProtection(base,retained,UC_PROT_READ|UC_PROT_WRITE);
        recycledBytes+=retained;
        constexpr u64 limit=firstFile+(32ull<<20);
        if(base<=fileWatermark) fileWatermark=std::max(fileWatermark,std::min(limit,base+len));
        regions.emplace(base,Region{len});
        for(u64 i=0;i<(len>>12);++i) filePages[first+i]={ptr+(i<<12),base+len,perms};
        return;
    }
    for(u64 p=base;p<base+len;p+=4096) require(!pages.contains(p),"overlapping guest pages");
    auto* start=arena.get()+base;
    if(VirtualAlloc(start,len,MEM_COMMIT,PAGE_READWRITE)!=start) throw std::bad_alloc();
    regions.emplace(base,Region{len});
    if(!temporary) setProtection(base,len,perms);
    for(u64 p=base;p<base+len;p+=4096) {
        auto& page=pages[p];
        page={start+(p-base),base+len,perms};
        if(p<indexedEnd) pageIndex[p>>12]=&page;
    }
}
void Cpu::protect(u64 base,u64 len,u32 flags) {
    require(len && !(base%4096) && !(len%4096) && base<=~0ull-len,"invalid guest protection range");
    require((flags&6)!=6,"W+X protection");
    require(immutableCalls.empty() || base+len<=0x30000000 || base>=0x319a3000,"immutable image protection");
    require(!paired,"protect during shared execution");
    require(base+len<=firstFile || base>=endFiles,"file views are read-only");
    require(base+len<=SG_SPACE && flags<=7,"bad guest permissions");
    for(u64 p=base;p<base+len;p+=4096) require(pages.contains(p),"protecting missing guest page");
    setProtection(base,len,flags);
    for(u64 p=base;p<base+len;p+=4096) pages.at(p).flags=flags;
}
// Copy only the requested interval into guest pages. The last partial page
// is explicitly cleared even on reuse. No writable host address is exposed.
u64 Cpu::mapFile(Bytes bytes) {
    constexpr u64 limit=endFiles-firstFile;
    u64 length=up(bytes.size()),base=firstFile;
    require(length && length<=limit && readOnlyFiles.size()<1024,"guest mapping size");
    for(auto [start,size]:readOnlyFiles) {
        if(base+length<=start) break;
        base=start+size;
    }
    if(base+length>endFiles) throw Unsupported("file mapping arena exhausted");
    mapRegion(base,length,UC_PROT_READ,true);
    auto* dst=arena.get()+base;
    std::memcpy(dst,bytes.data(),bytes.size());
    if(length>bytes.size()) std::memset(dst+bytes.size(),0,length-bytes.size());
    setProtection(base,length,UC_PROT_READ);
    ++fileMaps;fileBytes+=bytes.size();
    readOnlyFiles.emplace(base,length);
    return base;
}
void Cpu::unmapFile(u64 base,u64 length) {
    auto it=readOnlyFiles.find(base);
    if(it==readOnlyFiles.end() || !length || length>it->second || up(length)!=it->second)
        throw Unsupported("partial or unknown guest munmap");
    release(base,it->second);
    readOnlyFiles.erase(it);
}
// Validate every page before
// any write, including when a span starts in one mapping and ends in another.
u8* Cpu::access(u64 at,u64 n,u32 flag) const {
    if(!n) return nullptr;
    require(n<=~0ull-at,"guest access overflow");
    const auto first=down(at),last=down(at+n-1);
    u8* result=nullptr;
    for(auto p=first;;p+=4096) {
        auto& record=lookup(p);
        if(record.tag!=p) {
            const auto page=findPage(p);
            if(!page)
                throw Unsupported(format("guest {} at {:#x}",flag==UC_PROT_WRITE?"write":"read",std::max(at,p)));
            record={p,page};
        }
        const auto& page=*record.page;
        if(!(page.flags&flag))
            throw Unsupported(format("guest {} at {:#x}",flag==UC_PROT_WRITE?"write":"read",std::max(at,p)));
        if(p==first && at+n<=page.end) result=page.ptr+(at-p);
        if(p==last) return result;
    }
}
void Cpu::put(u64 at,Bytes data) {
    if(auto* ptr=access(at,data.size(),UC_PROT_WRITE)) std::memcpy(ptr,data.data(),data.size());
    else while(!data.empty()) {
        const auto n=std::min<size_t>(4096-(at&4095),data.size());
        std::memcpy(access(at,n,UC_PROT_WRITE),data.data(),n);
        at+=n;data=data.subspan(n);
    }
}
void Cpu::get(u64 at,std::span<u8> data) const {
    if(auto* ptr=access(at,data.size(),UC_PROT_READ)) std::memcpy(data.data(),ptr,data.size());
    else while(!data.empty()) {
        // The whole span has passed access(). Adjacent file views may have
        // different backing buffers, including ones never read by this VM.
        const auto n=std::min<size_t>(4096-(at&4095),data.size());
        std::memcpy(data.data(),access(at,n,UC_PROT_READ),n);
        at+=n;data=data.subspan(n);
    }
}
void Cpu::move(u64 dst,u64 src,u64 len) {
    require(len<=64ull<<20,"guest copy limit");
    if(!len) return;
    auto* from=access(src,len,UC_PROT_READ);
    auto* to=access(dst,len,UC_PROT_WRITE);
    if(from && to) std::memmove(to,from,len);
    else put(dst,bytes(src,len));
}
void Cpu::fill(u64 dst,u8 value,u64 len) {
    require(len<=64ull<<20,"guest fill limit");
    if(auto* to=access(dst,len,UC_PROT_WRITE)) std::memset(to,value,len);
    else if(len) put(dst,Buffer(len,value));
}
u64 Cpu::length(u64 at,u64 limit) const {
    require(limit<=~0ull-at,"guest string overflow");
    for(u64 i=0;i<limit;) {
        auto n=std::min<u64>(limit-i,4096-((at+i)&4095));
        auto* ptr=access(at+i,n,UC_PROT_READ);
        if(auto* end=static_cast<const u8*>(std::memchr(ptr,0,n))) return i+(end-ptr);
        i+=n;
    }
    return limit;
}
bool Cpu::equalsBytes(u64 at,Bytes expected) const {
    if(expected.empty()) return true;
    if(auto* p=access(at,expected.size(),UC_PROT_READ))
        return std::memcmp(p,expected.data(),expected.size())==0;
    return std::ranges::equal(bytes(at,expected.size()),expected);
}
string_view Cpu::textView(u64 at,string& storage,u64 limit) const {
    const auto n=std::min<u64>(limit,4096-(at&4095));
    if(n) {
        const auto* p=reinterpret_cast<const char*>(access(at,n,UC_PROT_READ));
        if(auto* end=static_cast<const char*>(std::memchr(p,0,n))) return {p,size_t(end-p)};
    }
    storage=text(at,limit);
    return storage;
}
u64 Cpu::findString(u64 a,u64 b) const {
    string first,second;
    auto s=textView(a,first,1<<20),sub=textView(b,second,1<<20);
    auto pos=s.find(sub);
    return pos==string_view::npos?0:a+pos;
}
u32 Cpu::compareAscii(u64 a,u64 b) const {
    auto fold=[](u32 x) {return x>='A' && x<='Z'?x+32:x;};
    constexpr u64 limit=1<<20;
    require(a<=~0ull-limit && b<=~0ull-limit,"ASCII comparison overflow");
    for(u64 i=0;i<limit;) {
        auto n=std::min<u64>({limit-i,4096-((a+i)&4095),4096-((b+i)&4095)});
        auto* left=access(a+i,n,UC_PROT_READ);
        auto* right=access(b+i,n,UC_PROT_READ);
        for(u64 j=0;j<n;++j) {
            const auto x=left[j],y=right[j];
            if(x!=y) if(auto d=fold(x)-fold(y)) return d;
            if(!x) return 0;
        }
        i+=n;
    }
    throw Unsupported("unterminated ASCII comparison");
}
int Cpu::compare(u64 a,u64 b,u64 n,bool strings) const {
    require(n<=64ull<<20 && n<=~0ull-a && n<=~0ull-b,"comparison bounds");
    for(u64 i=0;i<n;) {
        auto size=std::min<u64>({n-i,4096-((a+i)&4095),4096-((b+i)&4095)});
        auto* x=access(a+i,size,UC_PROT_READ);
        auto* y=access(b+i,size,UC_PROT_READ);
        if(strings) {
            for(size_t j=0;j<size;++j) {
                if(x[j]!=y[j]) return int(x[j])-int(y[j]);
                if(!x[j]) return 0;
            }
        } else if(auto result=std::memcmp(x,y,size)) return result;
        i+=size;
    }
    return 0;
}
void Cpu::copyStringN(u64 dst,u64 src,u64 n) {
    require(n<=1ull<<20,"strncpy bound");
    const auto count=length(src,n);
    access(dst,n,UC_PROT_WRITE);
    move(dst,src,count);
    if(count<n) fill(dst+count,0,n-count);
}
Buffer Cpu::bytes(u64 at,u64 n) const {
    require(n<=64ull*1024*1024,"guest buffer limit");
    Buffer buf(n);
    get(at,buf);
    return buf;
}
string Cpu::text(u64 at,u64 limit) const {
    if(limit) {
        const auto n=std::min<u64>(limit,4096-(at&4095));
        const auto* start=reinterpret_cast<const char*>(access(at,n,UC_PROT_READ));
        if(auto* end=static_cast<const char*>(std::memchr(start,0,n))) return string(start,end);
    }
    string result;
    std::array<u8,128> chunk;
    for (u64 i=0;i<limit;) {
        u64 n=std::min<u64>({limit-i,4096-((at+i)&4095),chunk.size()});
        get(at+i,{chunk.data(),n});
        auto stopByte=static_cast<const u8*>(std::memchr(chunk.data(),0,n));
        result.append(reinterpret_cast<const char*>(chunk.data()),stopByte?stopByte-chunk.data():n);
        if(stopByte) return result;
        i+=n;
    }
    throw std::runtime_error("unterminated guest string");
}
void Cpu::setLongDouble(double value) {
    // Windows long double is binary64. Android AArch64 returns binary128
    // in all 16 bytes of Q0. Widen a parsed double without losing any bits.
    const u64 raw=std::bit_cast<u64>(value);
    constexpr u64 fraction=(1ull<<52)-1;
    u64 mantissa=raw&fraction,exp=(raw>>52)&0x7ff;
    if(exp==0x7ff) exp=0x7fff;
    else if(exp) exp+=16383-1023;
    else if(mantissa) {
        const auto shift=53-std::bit_width(mantissa);
        exp=16383-1022-shift;
        mantissa=(mantissa<<shift)&fraction;
    }
    std::array<u64,2> bits{mantissa<<60,(raw&(1ull<<63))|(exp<<48)|(mantissa>>4)};
    std::memcpy(&state.cpu.q[0],bits.data(),sizeof(bits));
}
// Each guest thread owns its jump contexts. Save only guest CPU
// state; memory updates after setjmp must survive the matching longjmp.
u64 Cpu::jump(bool restore) {
    require(active && depth,"jump without active guest call");
    const u64 id=arg(0);
    if(restore) {
        auto it=active->find(id);
        if(it==active->end() || it->second.token!=load<u64>(id))
            throw Unsupported("stale or cross-call guest jump");
        auto result=u32(arg(1));
        state=*it->second.context;
        return result?result:1;
    }
    require(active->contains(id) || active->size()<128,"guest checkpoint limit");
    Context context=state;
    store<u64>(id,++generation);
    active->insert_or_assign(id,Checkpoint{generation,std::move(context)});
    return 0;
}
}

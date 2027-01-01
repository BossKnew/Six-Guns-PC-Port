#pragma once
#include "base.hpp"
#include "static_abi.h"
#include <unordered_map>
#include <bitset>
#include <atomic>
#include <type_traits>

namespace sg {
// Names retained for the Android service ABI. No Unicorn headers, register
// numbers, context allocations or library calls are needed in this build.
enum Register : int {
    UC_ARM64_REG_X0,UC_ARM64_REG_X1,UC_ARM64_REG_X2,UC_ARM64_REG_X3,UC_ARM64_REG_X4,
    UC_ARM64_REG_X8=8,UC_ARM64_REG_X19=19,UC_ARM64_REG_X20,UC_ARM64_REG_X21,
    UC_ARM64_REG_X22,UC_ARM64_REG_X23,UC_ARM64_REG_X24,UC_ARM64_REG_X25,
    UC_ARM64_REG_X28=28,UC_ARM64_REG_FP,UC_ARM64_REG_LR,UC_ARM64_REG_SP,UC_ARM64_REG_PC,
    UC_ARM64_REG_TPIDR_EL0,UC_ARM64_REG_S0=64,UC_ARM64_REG_S1,UC_ARM64_REG_S2,
    UC_ARM64_REG_S3,UC_ARM64_REG_S12=76,UC_ARM64_REG_D0=96
};
enum Permission : u32 {UC_PROT_NONE=0,UC_PROT_READ=1,UC_PROT_WRITE=2,UC_PROT_EXEC=4};
// Only guest virtual addresses cross the ABI. No guest pointer is a Windows pointer.
class Cpu {
    struct FreeArena {void operator()(u8*) const;};
    std::unique_ptr<u8,FreeArena> arena;
    struct Region {u64 size;};
    SgState state{};
    std::unordered_map<u32,std::pair<u64,u64>> directSites;
    void setProtection(u64,u64,u32);
    u64 step();
    static constexpr bool paired=false;
    struct Page {u8* ptr;u64 end;u32 flags;};
    std::map<u64,Region> regions;
    std::unordered_map<u64,Page> pages;
    // Game heap, image and stacks live below 2 GiB. Stable map nodes are
    // published only at map time and retired before erase. Parked-owner
    // workers can consult the index without filling the owner's TLB.
    static constexpr u64 indexedEnd=0x80000000ull;
    std::vector<const Page*> pageIndex=std::vector<const Page*>(indexedEnd>>12);
    const Page* findPage(u64 p) const noexcept {
        if(p<indexedEnd) return pageIndex[p>>12];
        if(p>=firstFile && p<endFiles && !filePages.empty()) {
            const auto& entry=filePages[(p-firstFile)>>12];
            return entry.ptr?&entry:nullptr;
        }
        const auto it=pages.find(p&~4095ull);
        return it==pages.end()?nullptr:&it->second;
    }
    u64* gpr{};
    // The owner services guest imports. A cached pointer refers to the Page
    // node itself so permission changes immediately affect cached lookups.
    struct Translation {u64 tag=~0ull;const Page* page=nullptr;};
    mutable std::vector<Translation> fastPages=std::vector<Translation>(4096);
    Translation& lookup(u64 p) const {return fastPages[((p>>12)^(p>>24))&4095];}
    static constexpr u64 firstFile=0x100000000ull,endFiles=firstFile+(256ull<<20);
    std::vector<Page> filePages;
    bool poolFiles=true;
    u64 fileWatermark=firstFile,recycledBytes=0;
    std::map<u64,u64> readOnlyFiles;
    u64 fileMaps{},fileBytes{};
    void mapRegion(u64,u64,u32,bool);
    std::vector<u64> immutableCalls;
    using Context=std::optional<SgState>;
    struct Checkpoint {u64 token;Context context;};
    using Checkpoints=std::map<u64,Checkpoint>;
    bool reschedule=false,retryImport=false,finishing=false;
    Checkpoints* active=nullptr;
    u64 generation=0,forwardPc=0;
    u8* access(u64,u64,u32) const;
    unsigned depth{};
    std::array<u64,12> callOwners{};
    static constexpr u64 stack=0x78000000, stop=0x7ffe0000;
public:
    static constexpr u64 tls=0x71000000, gates=0x72000000, gateSize=0x40000;
    static constexpr u64 arcBase=gates+gateSize-0x2000;
    std::bitset<gateSize/8> leafGates;
    u64 leafMethodGate=0,leafMethodId=0; // Only one proven JNI method, never the whole slot.
    std::function<u64(u64)> onImport;
    struct Registers {
        Context snapshot;
        Checkpoints jumps;
    };
    std::function<bool(bool)> onSlice;
    std::function<bool()> cancelled;
    bool scheduling=false;
    const u64* currentTask=nullptr;
    bool canPark() const {return scheduling && depth>=1 && onSlice;}
    unsigned callDepth() const {return depth;}
    u64 activeOwner() const {return depth?callOwners[depth-1]:0;}
    bool isPinnedBelow(u64 tid) const {
        if(depth<=1 || tid==callOwners[depth-1]) return false;
        for(unsigned i=0;i+1<depth;++i) if(callOwners[i]==tid) return true;
        return false;
    }
    bool ownsCall(u64 tid) const {
        for(unsigned i=0;i<depth;++i) if(callOwners[i]==tid) return true;
        return false;
    }
    // Optional concurrency probe, shared by two independent engines.
    std::atomic<int> executingOn{-1};
    const std::atomic<int>* peer=nullptr;
    u64 concurrentSamples=0,workerSamples=0;
    bool instrumentCore=false;
    void yield(bool retry=false);
    // Non-leaf service can continue at its original function with the
    // caller's LR and argument registers, without nested emulation.
    u64 forward(u64 entry) {
        require(entry && !(entry&3) && !forwardPc,"bad forwarding target");
        forwardPc=entry;
        return 0;
    }
    void exitWorker();
    void switchTo(Registers& from,Registers& to,u64 pc,u64 arg,u64 sp,u64 tlsBase);
    u64 directTarget(u32 site,u64 target) const;
    u32 onlineCpus() const {return 1;}
    void release(u64 base,u64 length);
    struct Direct {u64 site,target,gate;bool link;};
    void bindGameImage(u64 pcmGate,std::span<const Direct> direct);
    Cpu();
    ~Cpu();
    Cpu(const Cpu&)=delete;
    Cpu& operator=(const Cpu&)=delete;
    void map(u64 base, u64 len, u32 perms=UC_PROT_READ|UC_PROT_WRITE);
    void protect(u64 base, u64 len, u32 perms);
    u64 mapFile(Bytes bytes);
    void unmapFile(u64 base,u64 length);
    void put(u64 at, Bytes data);
    void get(u64 at, std::span<u8> output) const;
    void move(u64 dst,u64 src,u64 len);
    void fill(u64 dst,u8 value,u64 len);
    u64 length(u64 at,u64 limit) const;
    bool equalsBytes(u64 at,Bytes expected) const;
    u64 findString(u64 a,u64 b) const;
    u32 compareAscii(u64,u64) const;
    // Synchronous data-parallel kernels only. Both guest engines are parked
    // at the import. Never touch the owner's mutable TLB or fault in pages.
    bool kernelRead(u64 p,std::span<u8> bytes) const noexcept {
        if(paired || p>~0ull-bytes.size()) return false;
        while(!bytes.empty()) {
            const auto page=findPage(p);
            if(!page || !(page->flags&UC_PROT_READ)) return false;
            size_t n=std::min<size_t>(4096-(p&4095),bytes.size());
            std::memcpy(bytes.data(),page->ptr+(p&4095),n);
            bytes=bytes.subspan(n);p+=n;
        }
        return true;
    }
    int compare(u64 a,u64 b,u64 n,bool strings=false) const;
    void copyStringN(u64 dst,u64 src,u64 n);
    Buffer bytes(u64 at, u64 len) const;
    string text(u64 at, u64 limit=4096) const;
    // A single-page string can be borrowed until the next guest write,
    // mapping change or callback. Split strings use the caller's storage.
    string_view textView(u64 at,string& storage,u64 limit=4096) const;
    template<class T> T load(u64 addr) const {
        T v{};
        if constexpr(sizeof(T)<=64) {
            const auto offset=addr&4095;
            const auto& cached=lookup(addr-offset);
            if(cached.tag==addr-offset && offset<=4096-sizeof(T) && (cached.page->flags&UC_PROT_READ)) {
                std::memcpy(&v,cached.page->ptr+offset,sizeof(T));
                return v;
            }
        }
        get(addr,{reinterpret_cast<u8*>(&v),sizeof(v)});
        return v;
    }
    template<class T> void store(u64 addr, T v) {
        if constexpr(sizeof(T)<=64) {
            const auto offset=addr&4095;
            const auto& cached=lookup(addr-offset);
            if(cached.tag==addr-offset && offset<=4096-sizeof(T) && (cached.page->flags&UC_PROT_WRITE)) {
                std::memcpy(cached.page->ptr+offset,&v,sizeof(T));
                return;
            }
        }
        put(addr,{reinterpret_cast<const u8*>(&v),sizeof(v)});
    }
    bool linkedImage() const {return !immutableCalls.empty();}
    // Only a validated entry in this image's read-only PLT can name a
    // fast service. Indirect virtual dispatch can already hold a gate.
    u64 serviceTarget(u64 pc) const {
        if(pc>=gates && pc<arcBase && !(pc&7)) return pc;
        constexpr u64 plt=0x3088bf90;
        if(pc<plt || ((pc-plt)&15) || immutableCalls.empty()) return 0;
        const auto i=(pc-plt)/16;
        return i<0x934a && i<immutableCalls.size()?immutableCalls[i]:0;
    }
    bool callVerifiedLeaf(u64 gate,u64& result) {
        if(paired || forwardPc || gate<gates || gate>=arcBase || (gate&7) ||
           !leafGates[(gate-gates)/8]) return false;
        result=onImport(gate);
        // A declined specialization has no effects. The caller transfers
        // to the original guest site with the proper continuation instead.
        return std::exchange(forwardPc,0)==0;
    }
    u64 reg(int id) const;
    void set(int id, u64 value);
    // SP is a separate register in the static backend. X31 is always zero.
    bool readIntegerState(u64 (&x)[32],u64& sp) const {
        if(!gpr) return false;
        std::memcpy(x,gpr,31*sizeof(u64));sp=reg(UC_ARM64_REG_SP);
        return true;
    }
    void writeIntegerState(const u64 (&x)[32],u64 sp) {
        std::memcpy(gpr,x,31*sizeof(u64));set(UC_ARM64_REG_SP,sp);
    }
    std::array<u64,2> quadResult() const;
    u32 lastScalar{}; // S0 before restoring a nested diagnostic call
    void setLongDouble(double value);
    u64 arg(unsigned i) const {
        return i<8 ? (gpr?gpr[i]:reg(UC_ARM64_REG_X0+int(i))) : load<u64>(reg(UC_ARM64_REG_SP)+(i-8)*8);
    }
    u64 jump(bool restore);
    u64 call(u64 pc, std::initializer_list<u64> args={});
};

// Compare one name against a mutable list during a single guest service.
// Only reject on a prefix mismatch. The ASCII case bit can also collapse
// punctuation, so every potential match still uses the exact comparator.
class AsciiQuery {
    const Cpu& cpu;
    u64 name;
    u32 prefix{};
    bool filter{};
    static constexpr u32 mask=0xdfdfdfdfu;
    static bool fits(u64 p) {return (p&4095)<=4096-sizeof(u32);}
public:
    AsciiQuery(const Cpu& owner,u64 address):cpu(owner),name(address) {
        if(!fits(name)) return;
        const auto word=cpu.load<u32>(name);
        // Never compare padding past a short string's terminator.
        filter=(word&255) && (word&0xff00) && (word&0xff0000);
        prefix=word&mask;
    }
    bool matches(u64 key) const {
        if(!key) return !cpu.load<u8>(name);
        if(filter && fits(key) && (cpu.load<u32>(key)&mask)!=prefix) return false;
        return !cpu.compareAscii(key,name);
    }
};

// Only contiguous arrays of plain data may cross the guest memory boundary.
// Size these transfers in bytes even when the host container holds samples
// or structs, and keep permission checks inside Cpu::get and Cpu::put.
template<class T> Bytes raw(const T& array) {
    static_assert(std::is_trivially_copyable_v<typename T::value_type>);
    return {reinterpret_cast<const u8*>(array.data()),array.size()*sizeof(array[0])};
}
template<class T> void fetchArray(const Cpu& cpu,u64 address,T& array) {
    static_assert(std::is_trivially_copyable_v<typename T::value_type>);
    cpu.get(address,{reinterpret_cast<u8*>(array.data()),array.size()*sizeof(array[0])});
}
}

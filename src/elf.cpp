#include "elf.hpp"

namespace sg {
namespace {
struct Ehdr {
    u8 ident[16]; u16 type,machine; u32 version;
    u64 entry,phoff,shoff; u32 flags;
    u16 ehsize,phsize,phnum,shsize,shnum,shstr;
};
struct Phdr { u32 type,flags; u64 off,va,pa,filesz,memsz,align; };
struct Shdr { u32 name,type; u64 flags,va,off,size; u32 link,info; u64 align,entsize; };
struct Sym { u32 name; u8 info,other; u16 shndx; u64 value,size; };
struct Rela { u64 off,info; std::int64_t addend; };
static_assert(sizeof(Ehdr)==64 && sizeof(Phdr)==56 && sizeof(Shdr)==64);
static_assert(sizeof(Sym)==24 && sizeof(Rela)==24);
constexpr u64 limit=128ull<<20;
constexpr u32 flags(u32 elf) {return ((elf&4)>>2)|(elf&2)|((elf&1)<<2);}
}

u64 Module::symbol(string_view key) const {
    auto it=symbols.find(key);
    if(it==symbols.end()) throw Unsupported("missing export "+name+"!"+string(key));
    return it->second;
}

Module link(Cpu& cpu,string name,u64 base,Bytes file,const Resolver& resolve,const Override& substitute) {
    const auto h=read<Ehdr>(file,0);
    require(std::memcmp(h.ident,"\x7f" "ELF\x02\x01\x01",7)==0 && h.machine==183 && h.type==3,
            "expected ELF64 little-endian AArch64 ET_DYN");
    require(h.phnum>0 && h.phnum<=128 && h.phsize==sizeof(Phdr) && h.ehsize==64,"bad ELF headers");
    require(!(base%65536) && base<0x60000000,"bad load bias");
    slice(file,h.phoff,h.phnum*sizeof(Phdr));
    Module m;
    m.name=std::move(name);
    m.base=base;
    m.phnum=h.phnum;
    std::vector<Phdr> loads;
    std::map<u64,u32> pages;
    std::map<u64,u64> dyn;
    std::vector<u64> dependencies;
    u64 relro=0,relroEnd=0;
    for(u32 i=0;i<h.phnum;++i) {
        auto ph=read<Phdr>(file,h.phoff+i*sizeof(Phdr));
        require(ph.va<=limit && ph.memsz<=limit-ph.va,"ELF segment limit");
        if (ph.type==1 && ph.memsz) {
            require(ph.filesz<=ph.memsz && (ph.va&4095)==(ph.off&4095),"bad PT_LOAD");
            slice(file,ph.off,ph.filesz);
            loads.push_back(ph);
            m.extent=std::max(m.extent,up(ph.va+ph.memsz));
            for(u64 p=down(ph.va);p<ph.va+ph.memsz;p+=4096) pages[p]|=flags(ph.flags);
            if(!ph.off) m.phdr=base+ph.va+h.phoff;
        } else if(ph.type==2) {
            auto entries=slice(file,ph.off,ph.filesz);
            for(u64 j=0;j+16<=entries.size();j+=16) {
                u64 tag=read<u64>(entries,j), value=read<u64>(entries,j+8);
                if(!tag) break;
                if(tag==1) dependencies.push_back(value);
                else dyn[tag]=value;
            }
        } else if(ph.type==0x6474e552) {
            relro=down(ph.va); relroEnd=down(ph.va+ph.memsz);
        } else if(ph.type==7 && ph.memsz) {
            throw Unsupported("PT_TLS module requires TLS allocator");
        }
    }
    require(!loads.empty() && dyn[5] && dyn[6] && dyn[11]==24,"missing dynamic symbol table");
    if(dyn[17] || dyn[36] || dyn[0x60000011] || dyn[0x6000000f])
        throw Unsupported("unsupported non-RELA or packed relocations");
    auto fileAt=[&](u64 va,u64 size)->Bytes{
        for(const auto& seg:loads) {
            if(va>=seg.va && va-seg.va<=seg.filesz && size<=seg.filesz-(va-seg.va))
                return slice(file,seg.off+(va-seg.va),size);
        }
        throw std::runtime_error("unbacked ELF table");
    };
    auto strings=fileAt(dyn[5],dyn[10]);
    for(auto off:dependencies) m.needed.emplace_back(str(strings,off));
    u64 count=0;
    if(dyn[4]) count=read<u32>(fileAt(dyn[4],8),4); // DT_HASH nchain
    else if(h.shnum && h.shsize==sizeof(Shdr)) {
        slice(file,h.shoff,h.shnum*sizeof(Shdr));
        for(u32 i=0;i<h.shnum;++i) {
            const auto section=read<Shdr>(file,h.shoff+i*sizeof(Shdr));
            if(section.type==11 && section.va==dyn[6]) count=section.size/sizeof(Sym);
        }
    }
    require(count && count<=250000,"missing or invalid ELF symbol count");
    auto symtab=fileAt(dyn[6],count*sizeof(Sym));
    std::vector<u64> values(count);
    for(u64 i=1;i<count;++i) {
        auto s=read<Sym>(symtab,i*sizeof(Sym));
        string key(str(strings,s.name));
        if (!s.shndx) {
            if(key.empty()) continue;
            m.imports.push_back(key);
            values[i]=resolve(key,(s.info>>4)==2,s.info&15);
            require(values[i] || (s.info>>4)==2,"missing required ELF symbol");
        } else {
            require(s.shndx==0xfff1 || s.value<=m.extent,"symbol outside module");
            values[i]=s.shndx==0xfff1?s.value:base+s.value;
            if((s.info>>4) && (s.other&3)!=2 && !key.empty()) {
                // Keep original guest addresses for differential execution.
                m.symbols.emplace(key,values[i]);
                if((s.info&15)==2 && substitute) values[i]=substitute(key,values[i]);
            }
        }
    }
    // Combine adjacent pages to avoid thousands of small translator mappings.
    auto ranges=[&](auto fn){
        auto it=pages.begin();
        while(it!=pages.end()) {
            auto [start,permission]=*it++;
            u64 end=start+4096;
            while(it!=pages.end() && it->first==end && it->second==permission) { ++it;end+=4096; }
            fn(base+start,end-start,permission);
        }
    };
    ranges([&](u64 addr,u64 n,u32){cpu.map(addr,n);});
    for(const auto& seg:loads) cpu.put(base+seg.va,slice(file,seg.off,seg.filesz));
    auto relocate=[&](u64 va,u64 length){
        if(!length) return;
        require(length%sizeof(Rela)==0,"misaligned RELA table");
        const auto table=fileAt(va,length);
        for(u64 i=0;i<length;i+=sizeof(Rela)) {
            auto rel=read<Rela>(table,i);
            auto type=static_cast<u32>(rel.info);
            const auto sym=rel.info>>32;
            if(!type) continue;
            require(sym<count && rel.off<=m.extent-8 && (rel.off&7)==0 &&
                    pages.contains(down(rel.off)) && (pages.at(down(rel.off))&UC_PROT_WRITE),
                    "invalid ELF relocation target");
            u64 value=0;
            switch(type) {
            case 1027: require(sym==0,"bad relative symbol"); value=base;break; // RELATIVE
            case 257: case 1025: case 1026: value=values[sym];break; // ABS64, GLOB_DAT, JUMP_SLOT
            default: throw Unsupported(format("AArch64 relocation {}",type));
            }
            cpu.store<u64>(base+rel.off,value+static_cast<u64>(rel.addend));
            ++m.relocations[type];
        }
    };
    require((!dyn[8] || dyn[9]==24) && (!dyn[2] || dyn[20]==7),"expected DT_RELA");
    relocate(dyn[7],dyn[8]);
    relocate(dyn[23],dyn[2]);
    for(auto& [va,perm]:pages) if(va>=relro && va<relroEnd) perm&=~u32(UC_PROT_WRITE);
    ranges([&](u64 addr,u64 n,u32 perm){cpu.protect(addr,n,perm);});
    if(dyn[12]) m.init.push_back(base+dyn[12]);
    require(dyn[27]<=65536 && dyn[27]%8==0 && dyn[25]<=m.extent && dyn[27]<=m.extent-dyn[25],"bad init array");
    for(u64 i=0;i<dyn[27];i+=8) {
        u64 f=cpu.load<u64>(base+dyn[25]+i);
        if(f && f!=~0ull) m.init.push_back(f);
    }
    std::cout<<format("LINK {} base={:#x} memory={} segments={} imports={} exports={} ctor={}",
                      m.name,m.base,m.extent,loads.size(),m.imports.size(),m.symbols.size(),m.init.size());
    for(auto [type,n]:m.relocations) std::cout<<format(" R{}={}",type,n);
    std::cout<<"\nNEEDED";
    for(const auto& dep:m.needed) std::cout<<" "<<dep;
    std::cout<<"\n";
    return m;
}
}

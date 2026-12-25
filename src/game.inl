// Read existing StringDB entries under the scheduler's single-writer rule.
// Do not retain guest pointers across calls. Rehash, insertion, spelling
// aliases not already interned, and locking slow paths stay in ARM64.
struct Interned {
    u64 canonical=0,spelling=0,ref=0;
    u32 length=0,next=0;
    bool lookup(Cpu& cpu,u64 db,u64 name) {
        if(!name) return false;
        const auto map=cpu.load<u64>(db+8);
        if(!map || !cpu.load<u64>(map+16)) return false;
        const auto count=cpu.load<u64>(map+8),buckets=cpu.load<u64>(map+40);
        if(!std::has_single_bit(count) || count>(1u<<24) || !buckets) return false;
        string storage;
        const auto text=cpu.textView(name,storage);
        length=u32(text.size());
        // The table stores the mixed hash and links to the previous bucket.
        u64 h=0;
        for(u8 ch:text) h=h*37+upper(ch);
        h=(~h)+(h<<21);
        h=(h^(h>>24))*265;
        h=(h^(h>>14))*21;
        h^=h>>28;
        h+=h<<31;
        const auto bucket=h&(count-1);
        const auto predecessor=cpu.load<u64>(buckets+8*bucket);
        if(!predecessor) return false;
        auto link=cpu.load<u64>(predecessor);
        for(unsigned i=0;link && i<64;++i) {
            const auto node=link-48;
            auto tag=cpu.load<u64>(node+56);
            if((tag&(count-1))!=bucket) break;
            if(tag==h) {
                canonical=cpu.load<u64>(node);
                // Exact spellings need one comparison. Only look up aliases
                // when the canonical spelling differs in ASCII case.
                const bool exact=canonical && !cpu.compare(name,canonical,4096,true);
                if(exact || (canonical && !cpu.compareAscii(name,canonical))) {
                    if(exact) spelling=canonical;
                    else {
                        auto aliases=arrayInfo(cpu,node+16,8);
                        if(aliases.bytes>4096) return false;
                        for(u64 j=0;j<aliases.bytes;j+=8) {
                            const auto other=cpu.load<u64>(aliases.data+j);
                            if(other && !cpu.compare(name,other,4096,true)) {spelling=other;break;}
                        }
                    }
                    if(!spelling) return false;
                    ref=node+8;
                    next=cpu.load<u32>(ref)+1;
                    return next!=0;
                }
            }
            link=cpu.load<u64>(link);
        }
        return false;
    }
};

// Preserve first-match order in the mutable Clara template vector. IDs
// belong to the current node, not to the vector storage.
u64 templateById(Cpu& cpu,u64 file,u32 id) {
    const auto [first,last]=cpu.load<std::array<u64,2>>(file+0x20);
    require(last>=first && !(first&7) && !(last&7) && (last-first)/8<=65535,"template vector");
    for(auto p=first;p<last;p+=8) {
        const auto node=cpu.load<u64>(p);
        if(cpu.load<u32>(node+0x10)==id) return node;
    }
    return 0;
}

// The original compares every pair twice. Group by the fields used by
// ActorStateSet and retain ascending state order, excluding self. The
// allocation and its lifetime still belong to the game's operator new[].
struct StateGroups {
    std::vector<std::vector<u16>> links;
    bool collect(Cpu& cpu,u64 object) {
        const auto count=cpu.load<u32>(object+0x18);
        if(!count || count>2048 || cpu.load<u64>(cpu.load<u64>(object)+0x20)!=0x30a17cf4) return false;
        const auto table=cpu.load<u64>(object+0x20);
        std::map<u64,std::vector<u16>> groups;
        for(u16 i=0;i<count;++i) {
            const auto p=cpu.load<u64>(table+8ull*i);
            u64 key=cpu.load<u16>(p+0xd0);
            if(key==1) key|=u64(cpu.load<u16>(p+0xe0))<<32;
            key|=u64(cpu.load<u16>(p+0xd4))<<16;
            groups[key].push_back(i);
        }
        links.resize(count);
        for(const auto& [key,list]:groups) for(auto i:list)
            for(auto j:list) if(i!=j) links[i].push_back(j);
        return true;
    }
    bool compare(Cpu& cpu,u64 object) const {
        const auto [counts,tables]=cpu.load<std::array<u64,2>>(object+0x1b0);
        for(size_t i=0;i<links.size();++i) {
            const auto p=cpu.load<u64>(tables+8*i);
            if(cpu.load<u16>(counts+2*i)!=links[i].size() || bool(p)!=!links[i].empty() ||
               !cpu.equalsBytes(p,raw(links[i]))) return false;
        }
        return true;
    }
    void apply(Cpu& cpu,u64 object) const {
        auto alloc=[&](u64 n) {
            const auto ptr=cpu.call(0x309a7208,{n});
            require(ptr!=0,"state array allocation");
            return ptr;
        };
        const auto counts=alloc(2*links.size());
        cpu.store(object+0x1b0,counts);
        const auto tables=alloc(8*links.size());
        cpu.store(object+0x1b8,tables);
        for(size_t i=0;i<links.size();++i) {
            const auto& row=links[i];
            const u64 p=row.empty()?0:alloc(2*row.size());
            cpu.store(tables+8*i,p);
            if(p) cpu.put(p,raw(row));
            cpu.store(counts+2*i,u16(row.size()));
        }
    }
};

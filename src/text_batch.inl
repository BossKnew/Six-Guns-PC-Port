// Fuse stream extraction, lookup and assignment when the string already
// exists. The original implementation owns refcount-to-zero, DB insertion,
// empty streams, refills, concurrent lookups and unmapped resources.
if(name=="native.assignText" || name=="native.readKey") {
    const bool stream=name=="native.readKey";
    if(!a || !b || !(cpu.load<u8>(cpu.load<u64>(0x319a1768))&1)) return cpu.forward(k.original);
    const auto db=cpu.load<u64>(0x31998420),lock=cpu.load<u64>(0x31999c88);
    if(auto it=mutexes.find(lock);it!=mutexes.end() && it->second.depth) return cpu.forward(k.original);
    const auto out=stream?b:a;
    const auto drop=cpu.load<u64>(out+16);
    const u32 old=drop?cpu.load<u32>(drop):0;
    if(drop && old<=1) return cpu.forward(k.original);
    u64 text=b,position{};
    u32 end{};
    if(stream) {
        const auto table=cpu.load<u64>(a);
        const auto readBytes=cpu.load<u64>(table+16),readLength=cpu.load<u64>(table+32),sizeFn=cpu.load<u64>(table+88);
        u64 base{},size{};
        if(readBytes==0x3125a548 && readLength==0x3125a61c && sizeFn==0x3125a790) {
            position=a+0x78;base=cpu.load<u64>(a+0x60);size=cpu.load<u64>(a+0x68);
        } else if(readBytes==0x3125aeb4 && readLength==0x3125af98 && sizeFn==0x3125b124) {
            position=a+0x9c;base=cpu.load<u64>(a+0x90);size=cpu.load<u32>(a+0x98);
        } else if(readBytes==0x3125b618 && readLength==0x3125b704 && sizeFn==0x3125b850) {
            position=a+0x7c;base=cpu.load<u64>(a+0x70);size=cpu.load<u32>(a+0x78);
            if(base) base+=cpu.load<u32>(a+0x6c);
        } else return cpu.forward(k.original);
        const auto pos=cpu.load<u32>(position);
        if(!base || size>0x7fffffff || u64(pos)+2>size) return cpu.forward(k.original);
        const auto len=cpu.load<u16>(base+pos);
        end=pos+2+len;
        if(!len || len>=4096 || end>size) return cpu.forward(k.original);
        text=cpu.load<u64>(0x3199b258);
        cpu.move(text,base+pos+2,len);
        cpu.store<u8>(text+len,0);
    }
    Interned hit;
    try {if(!hit.lookup(cpu,db,text)) return cpu.forward(k.original);}
    catch(const std::runtime_error&) {return cpu.forward(k.original);}
    const u32 count=hit.next-u32(drop==hit.ref);
    const std::array<u64,3> fields{hit.canonical,hit.spelling,hit.ref};
    ++k.units;
    if(checking) {
        const auto actual=original();
        return checked(actual==a && cpu.load<std::array<u64,3>>(out)==fields &&
            cpu.load<u32>(out+24)==hit.length && cpu.load<u32>(hit.ref)==count &&
            (!drop || drop==hit.ref || cpu.load<u32>(drop)==old-1) &&
            (!stream || cpu.load<u32>(position)==end),actual);
    }
    if(stream) cpu.store(position,end);
    if(drop && drop!=hit.ref) cpu.store(drop,old-1);
    cpu.store(hit.ref,count);
    cpu.store(out,fields);cpu.store(out+24,hit.length);
    return a;
}

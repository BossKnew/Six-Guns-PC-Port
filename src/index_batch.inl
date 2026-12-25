// Specializations of the two pinned unordered maps. Never replace a reserve,
// rehash, final string release, or a map with an unexpected layout.
if(name=="native.pointerKey" || name=="native.setArray") {
    const bool array=name=="native.setArray";
    const u64 table=array?a+0x1f8:a,delta=array?104:40;
    u64 control{};
    bool scalar{};
    std::array<u8,72> row{};
    if(array) {
        if(traceRecords && c) traceRecord(cpu,c,false);
        // Only a new key and a temporary record from a known serializer or
        // RecordDB::Load. Even for integers require both empty shared_ptrs
        // and the canonical empty string. Updates always use guest assignment.
        const auto site=arc::originalReturn(cpu.reg(UC_ARM64_REG_LR));
        if(!c || (site!=0x30cd8a9c && !arc::dispatchEnabled())) return cpu.forward(k.original);
        fetch(cpu,c,row);
        control=read<u64>(row,24);
        if(read<u64>(row,40) || read<u64>(row,32) || read<u64>(row,48) ||
           read<u64>(row,56) || read<u64>(row,64)) return cpu.forward(k.original);
        if(site==0x30cd8a9c) {
            if(read<u32>(row,4)!=4 || !allocations.matches(control,24) ||
               cpu.load<u64>(control+8)!=0x100000001ull ||
               cpu.load<u64>(control+16)!=read<u64>(row,16)) return cpu.forward(k.original);
        } else {
            if(read<u32>(row,4)!=1 || control || read<u64>(row,16)) return cpu.forward(k.original);
            switch(site) {
            case 0x30ce65d4: case 0x30af1fc8: case 0x30af2030: case 0x30af2098:
            case 0x30a54a50: case 0x30a54ac4: case 0x30a54b34: case 0x30a54ba4:
            case 0x30a54c18: case 0x30a54c8c: case 0x30a54d00:
                scalar=true; break;
            default:return cpu.forward(k.original);
            }
        }
    }
    const auto fields=cpu.load<std::array<u64,5>>(table+8);
    const auto count=fields[0],used=fields[1],buckets=fields[4];
    if(!buckets || !std::has_single_bit(count) || count>(1u<<20) ||
       used>=fields[3] || !allocations.matches(buckets,8*(count+1))) return cpu.forward(k.original);
    const auto image=cpu.load<std::array<u8,28>>(b);
    const auto key=read<u64>(image,0),ref=read<u64>(image,16);
    if(!key || !ref) return cpu.forward(k.original);
    const auto refCount=cpu.load<u32>(ref);
    if(!refCount || refCount>=0x7ffffffdu) return cpu.forward(k.original);
    u64 hash=(~key)+(key<<21);
    hash^=hash>>24;hash*=265;hash^=hash>>14;hash*=21;
    hash^=hash>>28;hash+=hash<<31;
    const auto index=hash&(count-1),slot=buckets+index*8;
    const auto prev=cpu.load<u64>(slot);
    const auto insert=prev?prev:buckets+count*8;
    const auto head=cpu.load<u64>(insert);
    if(prev) {
        u64 link=head;
        for(unsigned n=0;link;++n) {
            if(n>128 || (link&7) || link<delta) return cpu.forward(k.original);
            const auto stored=cpu.load<u64>(link+8);
            if((stored&(count-1))!=index) break;
            if(hash==stored && cpu.load<u64>(link-delta)==key) {
                // The validation quota belongs to new insertions only.
                if(array || checking) return cpu.forward(k.original);
                return link-delta;
            }
            link=cpu.load<u64>(link);
        }
    }
    u64 displaced{};
    if(!prev && head) displaced=buckets+(cpu.load<u64>(head+8)&(count-1))*8;
    ++k.units;
    if(checking && (!scalar || verifyAll || scalarSet.checks<ScalarProbe::quota)) {
        const auto result=original();
        const auto node=result-(array?32:0);
        const bool good=node && allocations.matches(node,delta+16) && cpu.equalsBytes(node,image) &&
            (array?(cpu.equalsBytes(node+32,raw(row).first(12)) && cpu.equalsBytes(node+48,raw(row).subspan(16)) &&
                    (scalar || cpu.load<u64>(control+8)==0x100000002ull) && !cpu.load<u8>(a+0x230)):
                   cpu.load<u64>(node+32)==0) &&
            cpu.load<u64>(node+delta)==head && cpu.load<u64>(node+delta+8)==hash &&
            cpu.load<u64>(slot)==insert && cpu.load<u64>(insert)==node+delta &&
            (!displaced || cpu.load<u64>(displaced)==node+delta) &&
            cpu.load<u32>(ref)==refCount+1 && cpu.load<u64>(table+16)==used+1;
        if(array) return scalarSet.compare(scalar,good,result,checked,k.checks,threshold);
        return checked(good,result);
    }
    const auto node=allocate(delta+16);
    cpu.put(node,image);
    if(array) {
        cpu.store<u8>(a+0x230,0);
        cpu.put(node+32,raw(row).first(12));
        cpu.put(node+48,raw(row).subspan(16));
        if(scalar) ++scalarSet.hits;
        else cpu.store<u32>(control+8,2);
    }
    cpu.store(ref,refCount+1);
    cpu.store<std::array<u64,2>>(node+delta,{head,hash});
    if(displaced) cpu.store(displaced,node+delta);
    if(!prev) cpu.store(slot,insert);
    cpu.store(insert,node+delta);
    cpu.store(table+16,used+1);
    return node+(array?32:0);
}
if(name=="native.pointerErase") {
    const auto current=cpu.load<u64>(b);
    if(current<40 || !allocations.matches(current-40,56)) return cpu.forward(k.original);
    const auto next=cpu.load<u64>(current),used=cpu.load<u64>(a+16);
    const auto ref=cpu.load<u64>(current-24);
    const auto refCount=ref?cpu.load<u32>(ref):0u;
    if(!used || refCount<=1) return cpu.forward(k.original);
    ++k.units;
    if(checking) {
        const auto result=original();
        return checked(!result && cpu.load<u64>(a+16)==used-1 && !allocations.find(current-40) &&
                       cpu.load<u64>(b)==next && cpu.load<u32>(ref)==refCount-1,result);
    }
    cpu.store(b,next);
    cpu.store(ref,refCount-1);
    deallocate(current-40);
    cpu.store(a+16,used-1);
    return 0;
}
if(name=="native.placePointer" || name=="native.placeRecord") {
    const auto count=cpu.load<u64>(a+8),buckets=cpu.load<u64>(a+40);
    const auto current=cpu.load<u64>(b);
    if(!current || !buckets || !std::has_single_bit(count) || count>(1u<<20) ||
       !allocations.matches(buckets,(count+1)*8)) return cpu.forward(k.original);
    const auto index=cpu.load<u64>(current+8)&(count-1);
    const auto bucket=buckets+index*8,prev=cpu.load<u64>(bucket);
    const auto next=cpu.load<u64>(current),old=prev?cpu.load<u64>(prev):0;
    if(prev==b || prev==current || bucket==b) return cpu.forward(k.original);
    ++k.units;
    if(checking) {
        const auto result=original();
        const bool ok=prev ? result==b && cpu.load<u64>(b)==next && cpu.load<u64>(current)==old &&
                             cpu.load<u64>(prev)==current :
                             result==current && cpu.load<u64>(bucket)==b;
        return checked(ok,result);
    }
    if(!prev) {cpu.store(bucket,b);return current;}
    cpu.store(b,next);
    cpu.store(current,old);
    cpu.store(prev,current);
    return b;
}

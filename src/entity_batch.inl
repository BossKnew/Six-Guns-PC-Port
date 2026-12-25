// Short-lived MemoryStream objects used inside ClaraFile::Serialize. All
// other callers, nonempty buffers and final releases keep their guest path.
if(name=="native.saveStreamOpen") {
    if(arc::originalReturn(cpu.reg(UC_ARM64_REG_LR))!=0x30cd8a38 || !b ||
       b!=cpu.load<u64>(0x319a1340)) return cpu.forward(k.original);
    const auto counter=cpu.load<u64>(0x3199b770);
    const auto serial=cpu.load<u32>(counter);
    const auto ref=cpu.load<u64>(b+16);
    const auto n=ref?cpu.load<u32>(ref):0u;
    if(ref && (!n || n>=0x7ffffffdu)) return cpu.forward(k.original);
    auto data=cpu.load<std::array<u8,136>>(a);
    auto set=[&](size_t i,auto v){std::memcpy(data.data()+i,&v,sizeof(v));};
    set(0,cpu.load<u64>(0x3199db30)+16);
    cpu.get(b,std::span<u8>(data).subspan(8,28));
    std::memset(data.data()+40,0,28);
    set(72,u32(0));set(76,u8(1));set(80,u32(0));set(84,serial);
    set(88,cpu.load<u64>(0x319a0f00)+16);
    std::memset(data.data()+96,0,28);
    set(124,u8(0));set(128,u32(0));
    ++k.units;
    if(checking) {
        const auto actual=original();
        return checked(cpu.equalsBytes(a,data) && cpu.load<u32>(counter)==serial+1 &&
                       (!ref || cpu.load<u32>(ref)==n+1) && actual==a+8,actual);
    }
    if(ref) cpu.store(ref,n+1);
    cpu.store(counter,serial+1);
    cpu.put(a,data);
    return a+8;
}
if(name=="native.saveStreamClose") {
    if(arc::originalReturn(cpu.reg(UC_ARM64_REG_LR))!=0x30cd8aa4 ||
       cpu.load<u64>(a+56) || cpu.load<u64>(a)!=cpu.load<u64>(0x3199db30)+16 ||
       cpu.load<u64>(a+88)!=cpu.load<u64>(0x319a0f00)+16 ||
       cpu.load<std::array<u64,3>>(a+96)!=std::array<u64,3>{}) return cpu.forward(k.original);
    const auto ref=cpu.load<u64>(a+24);
    const auto n=ref?cpu.load<u32>(ref):0u;
    if(ref && n<=1) return cpu.forward(k.original);
    auto vt=cpu.load<u64>(0x319976b0)+16;
    ++k.units;
    if(checking) {
        const auto actual=original();
        return checked(cpu.load<u64>(a)==vt && (!ref || cpu.load<u32>(ref)==n-1) &&
                       actual==a+8,actual);
    }
    if(ref) cpu.store(ref,n-1);
    cpu.store(a,vt);
    return a+8;
}

// Common serialization of a plain entity. No game-side callbacks, derived
// positions or pre-existing stream contents are replaced here.
if(name=="native.entitySave" || name=="native.decoSave") {
    const bool deco=name=="native.decoSave";
    if(!a || !b || cpu.load<u64>(a+0x30) || cpu.load<u64>(b)!=cpu.load<u64>(0x3199db30)+16 ||
       cpu.load<u64>(b+0x60) || cpu.load<u64>(b+0x68) || cpu.load<u64>(b+0x70) ||
       cpu.load<u32>(b+0x78)) return cpu.forward(k.original);
    const auto vt=cpu.load<u64>(a);
    // GetSerializePosition and GetSerializeRotation are the two verified
    // tail branches to the base getters. Never elide a derived override.
    if(cpu.load<u64>(vt+40)!=0x309fca20 || cpu.load<u64>(vt+48)!=0x309fca24)
        return cpu.forward(k.original);
    using V=std::array<float,3>;
    using Q=std::array<float,4>;
    auto equal=[](const V& v,float value) {
        for(auto f:v) if(!(f+0.00005f>=value && f-0.00005f<=value)) return false;
        return true;
    };
    const auto xform=cpu.load<u64>(a+0x48);
    const auto pos=cpu.load<V>(xform?xform:cpu.load<u64>(0x31998960));
    const auto rot=cpu.load<Q>(xform?xform+12:cpu.load<u64>(0x3199e158));
    const auto scale=cpu.load<V>(xform?xform+28:cpu.load<u64>(0x3199eac8));
    std::array<u8,46> packet{};
    if(deco) {
        if(cpu.load<u64>(vt+0x158)!=0x309fcb18) return cpu.forward(k.original);
        const auto model=cpu.load<u64>(a+0x130);
        packet[0]=u8(cpu.load<u64>(a+0x138)!=0);
        if(model) {
            if(cpu.load<u64>(model+0x100)) return cpu.forward(k.original);
            const auto ctrl=cpu.load<u64>(model+0xe0);
            const u8 loop=ctrl?cpu.load<u8>(ctrl+0x24):1;
            const u8 done=ctrl?cpu.load<u8>(ctrl+0x25):0;
            packet[0]|=u8(((loop&1)<<1)|((done&1)<<2));
        }
    }
    const auto flags=cpu.load<u32>(a+32);
    std::memcpy(packet.data()+deco,&flags,4);
    u32 len=5+u32(deco),capacityBytes=deco?10:8;
    auto append=[&](u8 flag,const auto& x){
        packet[4+deco]|=flag;
        std::memcpy(packet.data()+len,x.data(),sizeof(x));
        len+=sizeof(x);
        if(len>=capacityBytes) capacityBytes=2*len;
    };
    if(!equal(pos,0)) append(4,pos);
    if(rot!=Q{0,0,0,1}) append(8,rot);
    if(!equal(scale,1)) append(16,scale);
    ++k.units;
    const auto expected=raw(packet).first(len);
    if(checking) {
        const auto actual=original();
        const auto after=cpu.load<std::array<u64,3>>(b+0x60);
        return checked(actual==1 && after[1]==len && after[2]==capacityBytes &&
                       cpu.load<u32>(b+0x78)==len && cpu.equalsBytes(after[0],expected),actual);
    }
    const auto p=allocate(capacityBytes);
    cpu.put(p,expected);
    cpu.store<std::array<u64,3>>(b+0x60,{p,len,capacityBytes});
    cpu.store(b+0x78,len);
    return 1;
}
if(name=="native.arrayForSave") {
    if(arc::originalReturn(cpu.reg(UC_ARM64_REG_LR))!=0x30cd8a64 || cpu.load<u32>(a+4)!=4 ||
       cpu.load<u64>(a+16) || cpu.load<u64>(a+24)) return cpu.forward(k.original);
    const auto vectorTable=cpu.load<u64>(0x319a0f00)+16;
    const auto controlTable=cpu.load<u64>(0x3199a578)+16;
    using Block=std::array<u64,4>;
    using Owner=std::array<u64,3>;
    const Block empty{vectorTable,0,0,0};
    ++k.units;
    if(checking) {
        const auto actual=original(),owner=cpu.load<u64>(a+24);
        const bool ok=actual && allocations.matches(actual,32) && allocations.matches(owner,24) &&
            cpu.load<u64>(a+16)==actual && cpu.load<Block>(actual)==empty &&
            cpu.load<Owner>(owner)==Owner{controlTable,0x100000001ull,actual};
        return checked(ok,actual);
    }
    const auto v=allocate(32),owner=allocate(24);
    cpu.store(v,empty);
    cpu.store(owner,Owner{controlTable,0x100000001ull,v});
    cpu.store<std::array<u64,2>>(a+16,{v,owner});
    return v;
}
if(name=="native.eraseArray") {
    const auto current=cpu.load<u64>(b);
    if(current<104 || !allocations.matches(current-104,120)) return cpu.forward(k.original);
    const auto node=current-104;
    if(traceRecords) traceRecord(cpu,node+32,true);
    const auto r=cpu.load<std::array<u64,14>>(node);
    const auto ref=r[2],vec=r[6],owner=r[7],next=r[13],used=cpu.load<u64>(a+16);
    if(!used || !ref || r[8] || r[9] || r[10] || r[11] || r[12]) return cpu.forward(k.original);
    const auto refCount=cpu.load<u32>(ref);
    if((r[4]>>32)==1 && arc::dispatchEnabled() && !vec && !owner && refCount && refCount<0x80000000u) {
        // On this build StringDB::FreeString (0x1245f9c) only increments
        // the pending count. Never run the singleton initializer here or
        // reclaim the key's bytes; the game collects them under its lock.
        u64 pending{};
        u32 old{};
        if(refCount==1) {
            const auto guard=cpu.load<u64>(0x319a1768);
            if(!guard || !(cpu.load<u8>(guard)&1)) return cpu.forward(k.original);
            pending=cpu.load<u64>(0x31998420);
            if(!pending || pending==ref) return cpu.forward(k.original);
            old=cpu.load<u32>(pending);
        }
        ++k.units;
        if(checking && (verifyAll || scalarErase.checks<ScalarProbe::quota)) {
            const auto actual=original();
            const bool good=!actual && !allocations.find(node) && cpu.load<u64>(a+16)==used-1 &&
                cpu.load<u64>(b)==next && cpu.load<u32>(ref)==refCount-1 &&
                (!pending || cpu.load<u32>(pending)==old+1);
            return scalarErase.compare(true,good,actual,checked,k.checks,threshold);
        }
        cpu.store(b,next);
        cpu.store(ref,refCount-1);
        if(pending) cpu.store(pending,old+1);
        deallocate(node);
        cpu.store(a+16,used-1);
        ++scalarErase.hits;
        return 0;
    }
    if((r[4]>>32)!=4 || !allocations.matches(vec,32) || !allocations.matches(owner,24)) return cpu.forward(k.original);
    const auto root=cpu.load<std::array<u64,3>>(owner);
    const auto v=cpu.load<std::array<u64,4>>(vec);
    if(refCount<=1 || root[0]!=cpu.load<u64>(0x3199a578)+16 || root[1]!=0x100000001ull ||
       root[2]!=vec || v[0]!=cpu.load<u64>(0x319a0f00)+16 || !v[1] || v[2]>v[3] ||
       !allocations.matches(v[1],v[3])) return cpu.forward(k.original);
    ++k.units;
    if(checking) {
        const auto actual=original();
        const bool good=!actual && !allocations.find(v[1]) && !allocations.find(vec) &&
            !allocations.find(owner) && !allocations.find(node) && cpu.load<u64>(a+16)==used-1 &&
            cpu.load<u64>(b)==next && cpu.load<u32>(ref)==refCount-1;
        return scalarErase.compare(false,good,actual,checked,k.checks,threshold);
    }
    // The other engine is parked and the array is uniquely owned. No
    // abstract destructors or shared/weak references can be outstanding.
    cpu.store(b,next);
    deallocate(v[1]);deallocate(vec);deallocate(owner);
    cpu.store(ref,refCount-1);
    deallocate(node);
    cpu.store(a+16,used-1);
    return 0;
}

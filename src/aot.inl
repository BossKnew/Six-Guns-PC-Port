// AOT boundaries for the pinned library. Pointers into the emulated address
// space never pass to the object file. Check all writes against a guest run
// before promoting a routine to the non-reentrant leaf path.
if(name.starts_with("native.aot")) {
    const bool array=name=="native.aotArray";
    const bool transpose=name=="native.aotTranspose";
    const bool inplace=name=="native.aotInPlace";
    const bool rotate=name=="native.aotRotate3" || name=="native.aotRotate4";
    const bool wide=name=="native.aotTransform4";
    const u64 to=array?c:b,from=inplace?b:(transpose?a:(array?d:c));
    const auto n=array?u32(b):1u;
    if(!a || !to || !from || !n || n>4096) return cpu.forward(k.original);
    const u64 size=transpose?64:wide?16:12ull*n;
    if(!StereoMix::disjoint(a,64,to,size) ||
       (!inplace && !transpose && !StereoMix::disjoint(from,12ull*n,to,size)))
        return cpu.forward(k.original);
    std::array<float,16> m{};
    const auto count=transpose?16u:rotate?11u:15u;
    cpu.get(a,{reinterpret_cast<u8*>(m.data()),4*count});
    std::array<float,16> local{};
    static thread_local std::vector<float> large,vectors;
    if(array) {
        large.resize(n*3);vectors.resize(n*3);
        fetchArray(cpu,from,vectors);
        for(u32 i=0;i<n;++i) aot::transform3(m.data(),&large[i*3],&vectors[i*3]);
    } else if(transpose) aot::transpose(m.data(),local.data());
    else {
        auto v=cpu.load<std::array<float,3>>(from);
        if(inplace) {
            std::copy(v.begin(),v.end(),local.begin());
            aot::transformInPlace(m.data(),local.data());
        } else if(wide) aot::transform4(m.data(),local.data(),v.data());
        else if(name=="native.aotRotate4") aot::rotate4(m.data(),local.data(),v.data());
        else if(rotate) aot::rotate3(m.data(),local.data(),v.data());
        else aot::transform3(m.data(),local.data(),v.data());
    }
    const auto expected=array?raw(large):raw(local).first(size);
    k.units+=n;
    if(checking) {
        const auto actual=original();
        return checked(actual==a && cpu.equalsBytes(to,expected),actual);
    }
    cpu.put(to,expected);
    return a;
}

// Record and scene fast paths only cover the side effects verified for this
// image. Anything with heap-owned strings or a final shared owner stays on ARM.
if(name=="native.makeBuckets") {
    if(!a || !b || !c || c>65536 || cpu.load<u64>(b)!=0) return cpu.forward(k.original);
    k.units+=c;
    if(checking) {
        const auto actual=original();
        const auto start=cpu.load<u64>(a+8);
        const auto extent=allocations.find(start);
        const bool bounds=start && extent && *extent==8*c+1 &&
            cpu.load<u64>(a+16)==start+c*8 && cpu.load<u64>(a+24)==c;
        return checked(bounds && actual==start+8*c && cpu.equalsBytes(start,Buffer(c*8)),actual);
    }
    // MemoryManager::Malloc_Z_S is the same zeroing allocator used by calloc.
    const auto start=allocate(c*8);
    cpu.store<std::array<u64,3>>(a+8,{start,start+c*8,c});
    return start+c*8;
}
if(name=="native.dropRecords" || name=="native.dropPointers") {
    // ptr_bucket has a trivial destructor. Leave node destruction to the game.
    const u64 n=cpu.load<u64>(a+8),start=cpu.load<u64>(a+40);
    const auto extent=allocations.find(start);
    if(!start || !extent || n>=65536 || *extent!=(n+1)*8+1) return cpu.forward(k.original);
    k.units+=n+1;
    if(checking) {
        const auto actual=original();
        return checked(!allocations.find(start) && !actual,actual);
    }
    deallocate(start);
    return 0;
}
if(name=="native.destroyRecord") {
    // After successful RecordDB insertion, only this temporary and the
    // destination own the new byte vector. Leave last-owner release, custom
    // deleters and all unrelated records to the original guest destructor.
    if(!checking && arc::callbacks() && arc::originalReturn(cpu.reg(UC_ARM64_REG_LR))==0x30cd8aac &&
       cpu.load<u32>(a+4)==4 && !cpu.load<u64>(a+40) && !(cpu.load<u8>(a+48)&1)) {
        auto owner=cpu.load<u64>(a+24);
        std::array<u64,3> block{};
        if(owner && allocations.matches(owner,24) &&
           cpu.kernelRead(owner,{reinterpret_cast<u8*>(block.data()),sizeof(block)}) &&
           block[0]==cpu.load<u64>(0x3199a578)+16 && block[1]==0x100000002ull &&
           block[2]==cpu.load<u64>(a+16)) {
            cpu.store<u32>(owner+8,1);++k.units;
            return 2;
        }
    }
    if(cpu.load<u64>(a+24) || cpu.load<u64>(a+40) || (cpu.load<u8>(a+48)&1))
        return cpu.forward(k.original);
    ++k.units;
    if(checking) {
        auto bytes=cpu.load<std::array<u8,72>>(a);
        const auto actual=original();
        return checked(!actual && cpu.equalsBytes(a,bytes),actual);
    }
    return 0;
}
if(name=="native.moveRecord" || name=="native.copyRecord") {
    if(!a || !b || !StereoMix::disjoint(a,72,b,72)) return cpu.forward(k.original);
    const bool move=name=="native.moveRecord";
    auto image=cpu.load<std::array<u8,72>>(b);
    // A short libc++ string can be copied inline. For a move, transfer
    // ownership and clear the source shared pointers and string together.
    if(!move && (read<u64>(image,24) || read<u64>(image,40) || (image[48]&1)))
        return cpu.forward(k.original);
    const u64 result=a+(move?40:48);
    ++k.units;
    if(checking) {
        auto expected=image;
        const auto pad=cpu.load<u32>(a+12);
        std::memcpy(expected.data()+12,&pad,4);
        if(move) std::fill(image.begin()+16,image.end(),0);
        const auto actual=original();
        return checked(actual==result && cpu.equalsBytes(a,expected) && cpu.equalsBytes(b,image),actual);
    }
    cpu.put(a,raw(image).first(12));
    cpu.put(a+16,raw(image).subspan(16));
    if(move) cpu.fill(b+16,0,56);
    return result;
}
if(name=="native.copyKey") {
    if(a==b) return cpu.forward(k.original);
    const auto src=cpu.load<std::array<u8,28>>(b);
    const auto add=read<u64>(src,16);
    const u32 inc=add?cpu.load<u32>(add)+1:0;
    if(add && !inc) return cpu.forward(k.original);
    ++k.units;
    if(checking) {
        const auto actual=original();
        return checked(actual==a && cpu.equalsBytes(a,src) && (!add || cpu.load<u32>(add)==inc),actual);
    }
    if(add) cpu.store<u32>(add,inc);
    cpu.put(a,src);
    return a;
}
if(name=="native.isShown") {
    const u32 flags=cpu.load<u32>(a+0x20);
    if(!(flags&0x40) && ((flags&0x80) || cpu.load<u64>(cpu.load<u64>(a)+0x88)!=0x309fca98))
        return cpu.forward(k.original);
    const u64 expected=(flags&0x40)==0;
    ++k.units;
    if(checking) {
        const auto actual=original();
        return checked(actual==expected,actual);
    }
    return expected;
}
if(name=="native.updateNode") {
    // No scale allocation/deallocation, no callbacks. Keep all owner dirty
    // counters, including their original unsigned byte wraparound.
    using V=std::array<float,3>;
    using Q=std::array<float,4>;
    using Count=std::array<u8,3>;
    const u64 identity=cpu.load<u64>(0x319987d8);
    if(!identity || cpu.load<u64>(a+24)!=identity ||
       cpu.load<V>(d)!=V{1,1,1}) return cpu.forward(k.original);
    const auto position=cpu.load<V>(b);
    const auto rotation=cpu.load<Q>(c);
    const u8 rotated=rotation!=Q{0,0,0,1};
    auto count=cpu.load<Count>(a+32);
    for(auto& x:count) ++x;
    const u64 parent=cpu.load<u64>(a);
    Count parentCount{};
    if(parent) {
        parentCount=cpu.load<Count>(parent+0xa4);
        for(auto& x:parentCount) ++x;
    }
    ++k.units;
    if(checking) {
        auto expected=cpu.load<std::array<u8,233>>(a);
        std::memcpy(expected.data()+0x5c,position.data(),sizeof(position));
        std::memcpy(expected.data()+8,rotation.data(),sizeof(rotation));
        std::memcpy(expected.data()+32,count.data(),sizeof(count));
        expected[0xe8]=rotated;
        const auto actual=original();
        return checked(actual==identity && cpu.equalsBytes(a,expected) &&
                       (!parent || cpu.equalsBytes(parent+0xa4,parentCount)),actual);
    }
    cpu.store(a+0x5c,position);
    cpu.store(a+8,rotation);
    cpu.store(a+32,count);
    cpu.store(a+0xe8,rotated);
    if(parent) cpu.store(parent+0xa4,parentCount);
    return identity;
}

if(name=="native.recordBatch") {
    auto& db=recordBatch;
    auto decline=[&]() {++db.falls;return cpu.forward(k.original);};
    if(!a || !b || db.tracing) return decline();
    const auto write=cpu.load<u64>(cpu.load<u64>(b)+0x70);
    const bool memory=write==kernels.at("native.memoryWrite").gate;
    if(!memory && write!=kernels.at("native.fileWrite").gate) {
        if(db.falls<5) std::cout<<format("RECORD_STREAM unsupported={:#x}\n",write);
        return decline();
    }
    auto begin=Perf::Clock::now();
    if(!db.build(cpu,a)) return decline();
    const auto size=db.packet.size();
    auto& ok=db.verified[memory];
    if(verifyAll || ok<2 || checking || (!db.large[memory] && size>=4096)) {
        db.stream=b;db.offset=0;db.same=true;
        db.tracing=true;
        const auto before=Perf::Clock::now();
        const auto result=original();
        const u64 originalCost=Perf::elapsed(before);
        db.tracing=false;
        const bool exact=db.same && !result && db.offset==size;
        if(exact) {++ok;db.originalNs+=originalCost;db.originalBytes+=size;db.large[memory]|=size>=4096;}
        if(ok<5 || !exact) std::cout<<format("RECORD_CHECK memory={} entries={} packet={} matched={} result={:#x} ms={:.3f} exact={}\n",
            memory,db.roots.size(),size,db.offset,result,originalCost*1e-6,exact)<<std::flush;
        return checked(exact,result);
    }
    if(memory) {
        if(cpu.load<u64>(cpu.load<u64>(b)+0x58)!=0x3125a790 ||
           cpu.load<u64>(cpu.load<u64>(b+0x58)+24)!=0x312432d4) return decline();
        auto v=cpu.load<std::array<u64,3>>(b+0x60);
        const auto pos=cpu.load<u32>(b+0x78);
        if(pos!=v[1] || v[1]>v[2] || v[2]>RecordBatch::limit ||
           (v[2]?!allocations.matches(v[0],v[2]):v[0]!=0)) return decline();
        // Model each guest reserve boundary. Keep the same final size and
        // capacity while avoiding intermediate per-field resizes.
        u64 cap=v[2];
        for(auto n:db.boundaries) if(pos+n>=cap) cap=2ull*(pos+n);
        if(cap>RecordBatch::limit) return decline();
        if(cap!=v[2]) v[0]=resizeAllocation(v[0],cap);
        v[1]=pos+size;v[2]=cap;
        cpu.put(v[0]+pos,db.packet);
        cpu.store(b+0x60,v);cpu.store(b+0x78,u32(v[1]));
        ++db.memory;
    } else {
        // Keep the title's real stream writer, flush, error handling and close.
        if(!cpu.load<u8>(b+0x1d8)) return decline();
        auto tmp=allocate(size);
        cpu.put(tmp,db.packet);
        const auto result=cpu.call(kernels.at("native.fileWrite").original,{b,tmp,size});
        deallocate(tmp);
        require(result==1,"guest stream rejected record packet");
        ++db.files;
    }
    const auto ns=Perf::elapsed(begin);
    db.costNs+=ns;db.maxNs=std::max<u64>(db.maxNs,ns);
    ++db.runs;db.bytes+=size;k.units+=size;
    return 0;
}
if(name=="native.aotPlane" || name=="native.aotInside") {
    // Fuse the arithmetic leaves so a triangle costs just one dispatch.
    using V=std::array<float,3>;
    const bool plane=name=="native.aotPlane";
    if(!a || !b || (plane && (!c || !d))) return cpu.forward(k.original);
    const auto vertices=cpu.load<std::array<u64,3>>(a+16);
    if(!vertices[0] || !vertices[1] || !vertices[2]) return cpu.forward(k.original);
    const auto p=cpu.load<V>(vertices[0]),q=cpu.load<V>(vertices[1]),r=cpu.load<V>(vertices[2]);
    const auto from=cpu.load<V>(b);
    auto sub=[](const V& x,const V& y){V v;aot::sub3(x.data(),y.data(),v.data());return v;};
    auto dot=[](const V& x,const V& y){float f;aot::dot3(x.data(),y.data(),&f);return f;};
    const auto u=sub(q,p),v=sub(r,p);
    u64 result=0;
    V hit{};
    if(plane) {
        const auto dir=cpu.load<V>(c);
        V normal;
        aot::cross3(u.data(),v.data(),normal.data());
        float n;
        aot::lengthSq(normal.data(),&n);
        if(n==0 || !std::isfinite(n)) return cpu.forward(k.original);
        const float approx=std::bit_cast<float>((0xbe800000u-std::bit_cast<u32>(n))>>1);
        const float factor=std::fma(approx*approx,n*(-0.47f),1.47f)*approx;
        V unit;
        aot::scale3(normal.data(),factor,unit.data());
        const auto denom=dot(unit,dir);
        if(!std::isfinite(denom) || denom==0) return cpu.forward(k.original);
        if(denom<0 || !(e&1)) {
            const float t=(dot(p,unit)-dot(unit,from))/denom;
            if(!std::isfinite(t)) return cpu.forward(k.original);
            V delta;
            aot::scale3(dir.data(),t,delta.data());
            aot::add3(from.data(),delta.data(),hit.data());
            result=1;
        }
    } else {
        const auto w=sub(from,p);
        const float uu=dot(u,u),uv=dot(u,v),vv=dot(v,v),wu=dot(w,u),wv=dot(w,v);
        const float x=std::fma(wu,vv,-(wv*uv)),y=std::fma(wv,uu,-(wu*uv));
        const float z=(x+y)+std::fma(uv,uv,-(vv*uu));
        if(!std::isfinite(z)) return cpu.forward(k.original);
        result=(std::bit_cast<u32>(z)&~(std::bit_cast<u32>(x)|std::bit_cast<u32>(y)))>>31;
    }
    ++k.units;
    if(checking) {
        if(plane && !result) hit=cpu.load<V>(d);
        const auto actual=original();
        return checked(actual==result && (!plane || cpu.equalsBytes(d,raw(hit))),actual);
    }
    if(plane && result) cpu.store(d,hit);
    return result;
}

// Common, side-effect-free portions of the HUD and store sprite path.
// Complex material transitions, mirrored sprites and callbacks stay in game code.
if(name=="native.moduleAt") {
    const auto expected=cpu.load<u64>(a+8)+40*b;
    ++k.units;
    if(checking) {const auto actual=original();return checked(actual==expected,actual);}
    return expected;
}
if(name=="native.spriteBegin") {
    const auto active=cpu.load<u64>(0x319a1ae0);
    if(!active || cpu.load<u64>(active)!=a || cpu.load<u32>(a+0x2a0)!=cpu.load<u32>(a+0x2a4))
        return cpu.forward(k.original);
    const auto system=cpu.load<u64>(cpu.load<u64>(0x3199b600));
    if(!system) return cpu.forward(k.original);
    const auto driver=cpu.load<u64>(system+8);
    const auto frame=cpu.load<u32>(driver+0x4c);
    if(frame!=cpu.load<u32>(cpu.load<u64>(0x3199af20))) return cpu.forward(k.original);
    const auto flag=cpu.load<u64>(0x31999650);
    ++k.units;
    if(checking) {
        const auto actual=original();
        return checked(actual==a && cpu.load<u8>(flag)==1 && cpu.load<u64>(active)==a,actual);
    }
    cpu.store<u8>(flag,1);
    return a;  // X0 holds the active sprite after the frame comparison.
}
if(name=="native.spriteClip") {
    const auto sp=cpu.reg(UC_ARM64_REG_SP);
    const auto first=cpu.load<u32>(sp);
    if(first&48) return cpu.forward(k.original);
    const std::array<u64,8> addr{a,b,c,d,e,cpu.arg(5),cpu.arg(6),cpu.arg(7)};
    std::array<float,8> xy;
    for(int i=0;i<8;++i) xy[i]=cpu.load<float>(addr[i]);
    u64 result=1;
    if(cpu.load<u8>(cpu.load<u64>(0x3199bd80))) {
        using Rect=std::array<float,4>;
        const auto uv=cpu.load<std::array<float,2>>(cpu.load<u64>(sp+16));
        const bool scale=cpu.load<u8>(sp+8)&1;
        const float sx=scale?uv[0]:1.f,sy=scale?uv[1]:1.f;
        const float w=std::bit_cast<float>(u32(cpu.reg(UC_ARM64_REG_S0)));
        const float h=std::bit_cast<float>(u32(cpu.reg(UC_ARM64_REG_S1)));
        if(!(sx>0 && sy>0 && w>0 && h>0)) return cpu.forward(k.original);
        auto rect=cpu.load<Rect>(cpu.load<u64>(0x3199dcf0));
        const auto clips=cpu.load<u64>(0x3199cb20);
        if(const auto depth=cpu.load<u64>(clips+40)) {
            const auto at=cpu.load<u64>(clips+32)+depth-1;
            const auto page=cpu.load<u64>(cpu.load<u64>(clips+8)+(at>>8)*8);
            rect=cpu.load<Rect>(page+(at&255)*16);
        }
        const float left=std::max(xy[0],rect[0]),top=std::max(xy[1],rect[1]);
        const float dx=(std::min(std::fma(xy[2],sx,xy[0]),rect[2])-left)/sx;
        const float dy=(std::min(std::fma(xy[3],sy,xy[1]),rect[3])-top)/sy;
        if(!(dx>0 && dy>0)) result=0;
        else {
            xy[4]=(left-xy[0])/(sx*w)+xy[4];
            xy[5]=(top-xy[1])/(sy*h)+xy[5];
            xy[6]=xy[4]+dx/w;xy[7]=xy[5]+dy/h;
            xy[0]=left;xy[1]=top;xy[2]=(dx+left)-left;xy[3]=(dy+top)-top;
        }
    }
    ++k.units;
    if(checking) {
        const auto actual=cpu.call(k.original,{a,b,c,d,e,addr[5],addr[6],addr[7]});
        bool same=actual==result;
        for(int i=0;i<8;++i) same&=cpu.load<u32>(addr[i])==std::bit_cast<u32>(xy[i]);
        return checked(same,actual);
    }
    if(result) for(int i=0;i<8;++i) cpu.store(addr[i],xy[i]);
    return result;
}

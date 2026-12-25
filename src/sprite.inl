// Pinned 2.9.9a layout. Inspect the current libc++ string, never cache
// stack addresses. Only the fixed UI categories have resolution overrides.
struct SpriteLayout {
    std::array<float,3> value{};
    bool compute(Cpu& cpu,bool scale,u64 str,u32 frame) {
        const auto head=cpu.load<u8>(str);
        const u64 len=(head&1)?cpu.load<u64>(str+8):head/2;
        const u64 start=(head&1)?cpu.load<u64>(str+16):str+1;
        if(!start || len>255 || (!(head&1) && len>22)) return false;
        std::array<char,256> chars{};
        cpu.get(start,{reinterpret_cast<u8*>(chars.data()),size_t(len)+1});
        if(chars[len]) return false;
        const string_view key(chars.data());
        auto jump=[&](u64 base,u32 first,u32 last) {
            return frame>=first && frame<=last &&
                base+std::int64_t(cpu.load<std::int32_t>(base+4ull*(frame-first)))==0x30d07720;
        };
        if(!scale) {
            // Only these frames may have a nonzero offset. Original code
            // also consults the two platform flags for special displays.
            if((key=="ui_menus_4" && frame>=65 && frame<=74) ||
               (key=="ui_menus_bg" && (frame|4)==13) ||
               (cpu.load<u8>(0x319be9e4) && (key=="ui_menus" || key=="ui_menus_2" || key=="ui_menus_3")))
                return false;
            return true;
        }
        bool adjust=key=="loading" || key=="ui_tutorial" || key=="ui_tutorial2" ||
            key=="ui_tutorial3" || key=="ui_tutorial4" || key=="ui_tutorial5";
        if(key=="ui_controls") adjust=frame<48 || frame>368 || jump(0x314039e4,48,368);
        if(key=="ui_menus") adjust=jump(0x31403ee8,26,121);
        if(key=="ui_menus_2") adjust=(frame-26<2 || frame-116<2 || frame==185);
        if(key=="ui_menus_3") adjust=frame<=50 && ((0x000504281e020040ull>>frame)&1);
        if(key=="ui_menus_4") adjust=jump(0x31404068,19,83);
        if(key=="ui_menus_bg") adjust=(frame|4)==13;
        if(key=="ui_controls_2") adjust=frame<=25 && ((0x03cfc800u>>frame)&1);
        if(key=="ui_menus_30") adjust=frame-1<4;
        value={1,1,1};
        if(!adjust) return true;
        if((frame|4)==13) return false;
        const auto sizes=cpu.load<std::array<std::int32_t,4>>(0x319a304c);
        for(auto n:sizes) if(n<1 || n>32768) return false;
        value[0]=(float(sizes[1])/float(sizes[3]))/(float(sizes[0])/float(sizes[2]));
        return true;
    }
};

struct FrameRect {
    std::array<u32,4> out{};
    bool get(Cpu& cpu,u64 obj,u32 frame,u32 item) {
        auto counts=arrayInfo(cpu,obj+0x150,1);
        if(frame>=counts.bytes || item>=cpu.load<u8>(counts.data+frame)) return false;
        auto offsets=arrayInfo(cpu,obj+0x130,2);
        if(frame>=offsets.bytes/2) return false;
        auto index=item+cpu.load<u16>(offsets.data+2ull*frame);
        auto rects=arrayInfo(cpu,obj+0x110,8);
        if(index>=rects.bytes/8) return false;
        auto r=cpu.load<std::array<u16,4>>(rects.data+8ull*index);
        out={u32(std::int16_t(r[0])),u32(std::int16_t(r[1])),r[2],r[3]};
        return true;
    }
};

// LayerGrid calls BasicPage::Render for every cell. This is the pure
// render pass, after Update and hit-testing. Reject only complete cells
// outside the grid's own active clip, with a guard for borders and shadows.
static bool outsideGrid(Cpu& cpu,u64 page,int dx,int dy) {
    if(cpu.reg(UC_ARM64_REG_LR)!=0x30b4aeb0 || cpu.load<u64>(page)!=0x31906d30) return false;
    const auto grid=cpu.reg(UC_ARM64_REG_X19);
    if(cpu.load<u64>(grid)!=0x318fd488 || !cpu.load<u8>(grid+0xd8)) return false;
    auto [x,y,width,height]=cpu.load<std::array<float,4>>(page+0x3c);
    auto [left,top]=cpu.load<std::array<float,2>>(grid+0xd0);
    auto [w,h]=cpu.load<std::array<float,2>>(grid+0xdc);
    auto [ex,ey]=cpu.load<std::array<std::int32_t,2>>(grid+0x15c);
    const float scale=cpu.load<float>(cpu.load<u64>(0x3199c530));
    x+=float(dx);
    y+=float(dy);
    if(!(scale>0 && scale<=10 && w>0 && h>0 && width>0 && height>0 &&
         ex>=0 && ey>=0 && ex<=512 && ey<=512)) return false;
    const auto margin=12.f*scale+2;
    return x>left+w+float(ex)*scale+margin || x+width<left-float(ex)*scale-margin ||
           y>top+h+float(ey)*scale+margin || y+height<top-float(ey)*scale-margin;
}

// Immutable character tables in this specific RX image. No guest data or
// addresses are retained by the cache. Revalidate the mode on every glyph.
struct CharCache {
    std::array<std::pair<u64,u32>,2048> slots{};
    template<class Lookup> u32 lookup(u64 key,Lookup compute) {
        auto& slot=slots[((key*11400714819323198485ull)>>53)&2047];
        if(slot.first!=key) slot={key,compute()};
        return slot.second;
    }
};
u32 bidiType(Cpu& cpu,u32 ch) {
    static thread_local CharCache cache;
    return cache.lookup(u64(ch)+1,[&] {
        int lo=-1,hi=617;
        while(lo+1<hi) {
            const int mid=(lo+hi)/2;
            auto [first,last,kind]=cpu.load<std::array<int,3>>(0x313f7a20+12ull*mid);
            if(int(ch)<first) hi=mid;
            else if(int(ch)>last) lo=mid;
            else return u32(kind);
        }
        return 18u;
    });
}
u32 mapGlyph(Cpu& cpu,u32 mode,u32 ch) {
    static thread_local CharCache cache;
    static constexpr u32 tables[]{0x313ff7f8,0x313ff926,0x31400e2a,0x31400560,0x31401fc0,
                                  0x31402100,0x314021ec,0x3140251e,0x31402662};
    static constexpr u32 sizes[]{0x12e,0xc3a,0x1196,0x8ca,0x140,0xec,0x332,0x144,0x11a2};
    return cache.lookup(((u64(mode)+1)<<32)|ch,[&] {
        const auto start=tables[mode];
        auto floor=[&](u32 code) {
            u32 lo=0,hi=sizes[mode]/2;
            while(lo+1<hi) {
                const auto mid=(lo+hi)/2;
                if(code<cpu.load<u16>(start+2*mid)) hi=mid;
                else lo=mid;
            }
            return lo;
        };
        const auto code=ch==128?0x20acu:ch;
        const auto index=floor(code);
        return code==cpu.load<u16>(start+2*index)?index:floor(46);
    });
}

// Resolve UI labels in the current language table. The game keys this
// boost::unordered_map with MurmurHash3, then stores its mixed hash in
// each node. Do not cache indices across language or scene changes.
static std::optional<u32> lookupLabel(Cpu& cpu,u64 mgr,u64 name) {
    const auto text=cpu.load<u64>(name+8);
    const auto count=cpu.load<u32>(name+24);
    if(!text || !count || count>4096) return {};
    const auto bytes=cpu.bytes(text,count);
    u32 id=0xb0f57ee3u;
    auto chunk=[](u32 x){return std::rotl(x*0xcc9e2d51u,15)*0x1b873593u;};
    for(u32 i=0;i<count/4;++i) {
        id=std::rotl(id^chunk(read<u32>(bytes,4*i)),13)*5+0xe6546b64u;
    }
    if(count%4) {
        u32 rem=0;
        std::memcpy(&rem,bytes.data()+(count&~3u),count%4);
        id^=chunk(rem);
    }
    id^=count;
    id=(id^(id>>16))*0x85ebca6bu;
    id=(id^(id>>13))*0xc2b2ae35u;
    id^=id>>16;
    u64 h=id;
    h=(~h)+(h<<21);
    h=(h^(h>>24))*265;
    h=(h^(h>>14))*21;
    h^=h>>28;
    h+=h<<31;
    const u64 map=mgr+0x98;
    const auto n=cpu.load<u64>(map+8),table=cpu.load<u64>(map+40);
    if(!table || !std::has_single_bit(n) || n>1u<<22 || !cpu.load<u64>(map+16)) return {};
    const u64 bucket=h&(n-1);
    auto pred=cpu.load<u64>(table+bucket*8);
    if(!pred) return {};
    u64 next=cpu.load<u64>(pred);
    for(unsigned i=0;next && i<64;++i) {
        auto node=next-8;
        const auto tag=cpu.load<u64>(node+16);
        if((tag&(n-1))!=bucket) break;
        if(tag==h && cpu.load<u32>(node)==id) return cpu.load<u16>(node+4);
        next=cpu.load<u64>(next);
    }
    return {};
}

static std::optional<float> glyphAdvance(Cpu& cpu,u64 font,u32 code) {
    if(code>65535 || (code>=0xe31 && code<0xe50)) return {};
    if(bidiType(cpu,code)==13) return 0.f;
    const float scale=cpu.load<u8>(font+0x3d)?cpu.load<float>(cpu.load<u64>(0x3199c530)):1.f;
    if(code==32) return scale*cpu.load<float>(font+0x44);
    const auto mode=cpu.load<u32>(font+0x38);
    if(mode>8 || (!mode && cpu.load<u8>(font+0x3c))) return {};
    const auto index=mapGlyph(cpu,mode,code);
    const auto sheet=cpu.load<u64>(font+0x10);
    if(!sheet) return {};
    const auto map=arrayInfo(cpu,sheet+0x90,14);
    if(index>=map.bytes/14) return {};
    const auto item=cpu.load<u16>(map.data+14ull*index);
    auto modules=arrayInfo(cpu,sheet+0x10,40);
    if(item>=32768 || item>=modules.bytes/40) return {};
    const auto width=cpu.load<float>(modules.data+40ull*item+0x1c);
    if(cpu.load<u8>(sheet+0x200))
        return width*cpu.load<float>(cpu.load<u64>(sheet+0x208));
    return width*scale;
}

// For ordinary, unshifted AFrames the two wrappers compute an identity
// transform before reaching the real painter. Keep the painter, clipping,
// colour, batching and shaders intact. Decline every exceptional case.
static bool directTile(Cpu& cpu,u64 sprite,u32 animation,u32 index,u32 flags) {
    const auto vt=cpu.load<u64>(sprite);
    if(cpu.load<u64>(vt+0x20)!=0x30d03c40 || cpu.load<u64>(vt+0x60)!=0x30d03738) return false;
    const auto base=arrayInfo(cpu,sprite+0xd0,2),frames=arrayInfo(cpu,sprite+0xf0,8);
    if(animation>=base.bytes/2) return false;
    const auto i=index+u64(cpu.load<u16>(base.data+2ull*animation));
    if(i>=frames.bytes/8) return false;
    const auto q=cpu.load<std::array<u8,8>>(frames.data+8*i);
    if(q[2] || q[3] || q[4] || q[5]) return false;
    const u32 frame=q[0]|((q[6]&0xc0u)<<2);
    SpriteLayout scale,offset;
    if(!scale.compute(cpu,true,sprite+0x2d0,frame) || scale.value[0]!=1 ||
       !offset.compute(cpu,false,sprite+0x2d0,frame)) return false;
    const u64 p=cpu.load<u64>(sprite+0x208);
    if(!p || !cpu.load<u8>(sprite+0x200)) return false;
    const auto v=cpu.load<std::array<float,3>>(p);
    if(v==std::array<float,3>{1,1,1} || !std::ranges::all_of(v,[](float f){return std::isfinite(f);})) return false;
    cpu.set(UC_ARM64_REG_X1,frame);
    cpu.set(UC_ARM64_REG_X2,flags^(q[6]&15));
    cpu.set(UC_ARM64_REG_X3,0);
    cpu.set(UC_ARM64_REG_X4,0);
    return true;
}

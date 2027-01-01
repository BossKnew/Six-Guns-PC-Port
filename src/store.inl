// Supply only the missing catalogue to the game's original 2.9.9a shop.
// The desktop profile has no billing service, orders or receipts.
namespace {
u32 vipPoints(Cpu& cpu,u64 vip) {
    return u32(cpu.call(0x30aafdc8,{cpu.call(0x30aff3b4,{vip})})); // VipManager::GetVipPoints
}
// Base products in ProductData order. Promotional variants require a
// live catalogue. Keep the order even where the encoded counts differ.
constexpr u32 products[][6]={
    {75,78,83,88,93,98}, {103,106,111,116,121,126},
    {131,133,138,143,148}, {153,155,160,165,170}
};
constexpr string_view prefixes[]={"coins","cash","xp","health"};
// Fallbacks for the fields that are zero before the online feed arrives.
constexpr u32 points[]={1000,5000,15000,18000,21000,25000};
constexpr u32 vipDays=30;
u32 packAmount(Cpu& cpu,u64 row,int category) {
    // The base keys end in e.g. coins0007k, cash0035, xp0025k, health025.
    const auto data=(cpu.load<u8>(row+8)&1)?cpu.load<u64>(row+24):row+9;
    const auto key=cpu.text(data,96);
    string_view name=key;
    const auto last=name.rfind('.');
    require(last!=name.npos,"missing store item key");
    name.remove_prefix(last+1);
    require(name.starts_with(prefixes[category]),"unexpected store item");
    name.remove_prefix(prefixes[category].size());
    const bool thousands=name.ends_with('k');
    if(thousands) name.remove_suffix(1);
    u32 count{};
    const auto end=name.data()+name.size();
    auto result=std::from_chars(name.data(),end,count);
    require(result.ec==std::errc{} && result.ptr==end && count && count<=10000,"invalid store quantity");
    return count*(thousands?1000:1);
}
}
void Android::populateStore(int category) {
    if(!store.menu || unsigned(category)>=std::size(products)) return;
    const auto types=cpu.load<u64>(0x3199ef18);
    const auto type=cpu.load<u64>(types+8*category);
    const auto table=cpu.load<u64>(0x31999f10);
    constexpr u32 stride=0x8d8,rowSize=56;
    if(!storeOffers) {
        storeOffers=allocate(stride*store.offers.size());
        cpu.fill(storeOffers,0,stride*store.offers.size());
        for(size_t i=0;i<store.offers.size();++i)
            cpu.call(0x30ca0cc8,{storeOffers+i*stride}); // OnlineStoreItemInfoCRM
    }
    const auto strings=cpu.call(0x309a73e0,{0});
    auto localized=[&](u32 id){return cpu.call(0x30d0956c,{strings,id});};
    buyLabel=localized(0x74);
    // ResetStoreData reads these rows synchronously. Attach local quantities
    // just for that call, preserving the client's text IDs, icons and keys.
    struct Rows {
        Cpu& cpu;
        struct Saved {u64 row,bonus;};
        std::array<Saved,6> saved{};
        size_t count{};
        ~Rows() {
            for(size_t i=0;i<count;++i) {
                auto [row,bonus]=saved[i];
                cpu.store<u64>(row,0);
                cpu.store(row+0x2c,bonus);
            }
        }
    } rows{cpu};
    store.offers={};
    store.refresh=store.released=false;
    for(size_t i=0;i<store.offers.size();++i) {
        const auto product=products[category][i];
        if(!product) break;
        const u64 row=table+product*rowSize,info=storeOffers+i*stride;
        require(!cpu.load<u64>(row) && cpu.load<u8>(row+0x20)==1,"unexpected store data");
        const u32 amount=packAmount(cpu,row,category);
        const u32 bonus=cpu.load<u32>(row+0x2c),days=cpu.load<u32>(row+0x30);
        const LocalStore::Offer pack{product,amount,bonus?bonus:points[i],days?days:vipDays};
        store.offers[i]=pack;
        cpu.call(0x30a41670,{info+0x880,pack.amount});
        cpu.store<double>(info+0x660,pack.amount); // constant per-unit ratio, no sales
        cpu.copyStringN(info+0x500,type,64);
        cpu.copyStringN(info+0x200,localized(cpu.load<u32>(row+0x24)),128);
        rows.saved[rows.count++]={row,cpu.load<u64>(row+0x2c)};
        cpu.store(row,info);
        cpu.store(row+0x2c,pack.points);
        cpu.store(row+0x30,pack.days);
    }
    store.page=category;
    cpu.store<u32>(store.menu+0x44,category);
    cpu.call(0x30b93ddc,{store.menu}); // Menu_InAppStore::ResetStoreData
    const auto grid=cpu.call(0x30b9506c,{store.menu});
    const auto cards=cpu.call(0x30b64b78,{grid});
    std::cout<<format("STORE page={} cards={} vipLayout={}\n",category,cards,cpu.load<u8>(store.menu+0x71));
}
void Android::closeStore() {
    if(!store.owner) return;
    const bool current=cpu.load<u64>(0x319c86f0)==store.owner;
    if(current && cpu.load<u8>(store.owner+0xe)) {
        cpu.call(0x30b951a8,{store.menu}); // OnBtnClose also resumes sounds
        cpu.call(0x30b10a58,{store.owner});
    }
    const bool promote=current && store.promotion;
    store={};
    if(promote) cpu.call(0x30c89c94,{cpu.call(0x309f8714,{0})}); // ShowVipPromotionPopup
}
bool Android::storeAward(u32 product) {
    if(!store.released || !product || !store.owner || store.owner!=cpu.load<u64>(0x319c86f0) ||
       !cpu.load<u8>(store.owner+0xe) || profile.empty()) return false;
    store.released=false;
    const auto pack=std::find_if(store.offers.begin(),store.offers.end(),[&](auto& p){return p.product==product;});
    if(pack==store.offers.end()) return false;
    const auto game=cpu.load<u64>(0x319bef10);
    const auto vip=cpu.call(0x309f8714,{0});
    if(!game || !vip) return false;
    auto manager=cpu.call(0x30c21ed8);
    auto info=manager?cpu.call(0x30c21eec,{manager}):0;
    const auto item=cpu.call(0x309c8d58,{0});
    if(!info || !cpu.call(0x30c21ef4,{info}) || !item) return false;
    const auto page=u32(store.page);
    const auto balance=u32(cpu.call(0x309dc3c4,{item,page}));
    if(balance>INT_MAX-pack->amount || vipPoints(cpu,vip)>INT_MAX-pack->points) return false;
    const auto profileManager=cpu.call(0x309be688,{0});
    if(!profileManager) return false;
    const bool activate=cpu.load<u8>(store.menu+0x71) && !(cpu.call(0x30c89140,{vip})&1);
    // The game's item, promotion and renewal logic also updates the calendar.
    if(!(cpu.call(0x30af1070,{item,pack->amount,page})&1)) return false;
    cpu.call(0x30c89eb8,{vip,pack->points}); // VipManager::AddVipPoints
    cpu.call(0x30c61d40,{profileManager,pack->days}); // ProfileManager::SetVipActivated
    cpu.call(0x309c8d74,{game}); // SaveCommon
    store.refresh=activate;
    return true;
}
u64 Android::storeService(const string& name,Native& k) {
    ++k.calls;
    const auto object=cpu.arg(0);
    if(running!=mainId || profile.empty() || !cpu.linkedImage()) return cpu.forward(k.original);
    if(name=="native.store.clock") return 1;
    if(name=="native.store.promotion") {
        // The underlying menu stops handling HUD taps as soon as a popup
        // is queued. Show the earned tier when the shop relinquishes input.
        if(!store.owner) return cpu.forward(k.original);
        store.promotion=true;
        return 0;
    }
    if(name=="native.store.label") return store.owner?buyLabel:cpu.forward(k.original);
    if(name=="native.store.buy") {
        const auto product=u32(cpu.arg(1));
        const auto granted=storeAward(product);
        std::cout<<format("STORE product={} granted={}\n",product,granted);
        return 0;
    }
    const u32 category=u32(cpu.arg(1));
    if(name=="native.store.select" || name=="native.store.refresh") {
        if(!store.owner || object!=store.menu) return cpu.forward(k.original);
        populateStore(name=="native.store.select"?int(category):store.page);
        return 0;
    }
    const auto minimum=u32(cpu.arg(2));
    const auto mgr=cpu.load<u64>(0x319bef20);
    if(!mgr || !object || object!=cpu.load<u64>(0x319c86f0)) return 0;
    if(store.owner) {
        if(store.owner==object && category<4 && category!=u32(store.page)) populateStore(int(category));
        return 0;
    }
    const auto menu=cpu.call(0x30affb00,{mgr});
    if(!menu || cpu.load<u64>(menu)!=0x318ff640) return 0;
    store.owner=object;
    store.menu=menu;
    if(name=="native.store.shortfall") cpu.call(0x30b960d4,{menu,minimum,category});
    else cpu.call(0x30b96100,{menu});
    populateStore(category<4?int(category):0);
    cpu.call(0x30b10a98,{object,1});
    return 0;
}

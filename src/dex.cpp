#include "dex.hpp"
#include <zlib.h>

namespace sg {
Dex::Dex(string payload):storage(std::move(payload)) {
    auto b=raw();
    require(b.size()>=112 && (storage.starts_with("dex\n035") || storage.starts_with("dex\n038")
            || storage.starts_with("dex\n037") || storage.starts_with("dex\n039")) &&
            b[7]==0 && number(32)==b.size() && number(36)==112 && number(40)==0x12345678,
            "invalid DEX header");
    require(adler32_z(1,b.data()+12,b.size()-12)==number(8),"bad DEX checksum");
    auto table=[&](unsigned offset,unsigned stride){
        u32 start=number(offset+4);
        slice(b,start,u64(number(offset))*stride);
        return start;
    };
    strings=table(56,4);
    types=table(64,4);
    protos=table(72,12);
    methods=table(88,8);
    classes=table(96,32);
    for(u32 i=0;i<number(96);++i) {
        const u64 pos=classes+32ull*i;
        const auto name=type(number(pos));
        require(name.size()>2 && name.front()=='L' && name.back()==';',"invalid DEX class");
        require(definitions.emplace(string(name.substr(1,name.size()-2)),pos).second,"duplicate DEX class");
    }
    std::cout<<format("DEX version={} bytes={} class_defs={} method_ids={} adler=ok\n",
                      storage.substr(4,3),b.size(),definitions.size(),number(88));
}
u32 Dex::leb(u64& pos) const {
    u32 value=0;
    for(unsigned i=0;i<35;i+=7) {
        auto v=read<u8>(raw(),pos++);
        value|=u32(v&127)<<i;
        if(!(v&128)) return value;
    }
    throw std::runtime_error("bad DEX integer");
}
string_view Dex::text(u32 index) const {
    require(index<number(56),"string ID");
    u64 pos=number(strings+4ull*index);
    leb(pos);
    return str(raw(),pos);
}
string_view Dex::type(u32 index) const {
    require(index<number(64),"type ID");
    return text(number(types+4ull*index));
}
string Dex::field(u32 index) const {
    require(index<number(80),"field ID");
    const auto pos=number(84)+8ull*index;
    auto owner=type(read<u16>(raw(),pos));
    return string(owner.substr(1,owner.size()-2))+"."+string(text(number(pos+4)));
}
string Dex::signature(u32 index) const {
    require(index<number(88),"method ID");
    const auto at=methods+8ull*index;
    auto owner=type(read<u16>(raw(),at));
    const u32 proto=read<u16>(raw(),at+2);
    require(proto<number(72),"proto ID");
    const u64 p=protos+12ull*proto;
    const auto args=number(p+8);
    string name=string(owner.substr(1,owner.size()-2))+"."+string(text(number(at+4)))+"(";
    if(args) {
        const auto count=number(args);
        require(count<1024,"too many DEX parameters");
        for(u32 i=0;i<count;++i) name+=type(read<u16>(raw(),args+4ull+2*i));
    }
    name+=")";
    name+=type(number(p+4));
    return name;
}
const std::vector<DexMethod>& Dex::declared(string_view key) const {
    // DEX input is immutable. Decode class_data once, outside the JNI hot
    // loop. std::map keeps existing method references valid during recursion.
    static const std::vector<DexMethod> empty;
    if(auto cached=declarations.find(key);cached!=declarations.end()) return cached->second;
    auto it=definitions.find(key);
    if(it==definitions.end()) return empty;
    std::vector<DexMethod> result;
    u64 cursor=number(it->second+24);
    if(!cursor) return empty;
    const auto stat=leb(cursor), fields=leb(cursor), direct=leb(cursor), virt=leb(cursor);
    require(u64(stat)+fields+direct+virt<100000,"invalid DEX member count");
    for(u32 i=0;i<2*(stat+fields);++i) leb(cursor);
    result.reserve(direct+virt);
    for(u32 count:{direct,virt}) {
        u32 id=0;
        for(u32 i=0;i<count;++i) {
            id+=leb(cursor);
            auto flags=leb(cursor),code=leb(cursor);
            result.push_back({id,flags,code,signature(id)});
        }
    }
    return declarations.emplace(it->first,std::move(result)).first->second;
}

}

#pragma once
#include "base.hpp"

namespace sg {
struct DexMethod {
    u32 id, flags, code;
    string key;
};
class Dex {
    string storage;
    u32 strings,types,protos,methods,classes;
    u32 number(u64 at) const {return read<u32>(raw(),at);}
    u32 leb(u64&) const;
    std::map<string,u64,std::less<>> definitions;
    mutable std::map<string,std::vector<DexMethod>,std::less<>> declarations;
public:
    explicit Dex(string payload);
    Bytes raw() const {return {reinterpret_cast<const u8*>(storage.data()),storage.size()};}
    string_view text(u32 index) const;
    string_view type(u32 index) const;
    string signature(u32 index) const;
    string field(u32 index) const;
    bool contains(string_view key) const {return definitions.contains(key);}
    const std::vector<DexMethod>& declared(string_view className) const;
};
}

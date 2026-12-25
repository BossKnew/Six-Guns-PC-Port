#pragma once
#include "cpu.hpp"

namespace sg {
struct Module {
    string name;
    u64 base{}, extent{}, phdr{}, phnum{};
    std::map<string,u64,std::less<>> symbols;
    std::vector<string> needed, imports;
    std::vector<u64> init;
    std::map<u32,unsigned> relocations;
    u64 symbol(string_view key) const;
};
using Resolver=std::function<u64(string_view,bool,unsigned)>;
using Override=std::function<u64(string_view,u64)>;
Module link(Cpu&,string name,u64 base,Bytes file,const Resolver&,const Override&);
}

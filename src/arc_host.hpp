#pragma once
#include "cpu.hpp"

namespace sg::arc {
bool active();
bool callbacks();
bool dispatchEnabled();
u64 originalReturn(u64 lr);
void allowLeaf(u64 address);
void initialize(Cpu& cpu);
u64 bind(u64 pc,string_view symbol);
u64 resume(Cpu& cpu,u64 address);
u64 leaf(unsigned index,void* a,void* b,bool checking);
void report();
u32 utf8(const u8* text,u32& used);
}

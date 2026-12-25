#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace sg {
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using Bytes = std::span<const u8>;
using Buffer = std::vector<u8>;
using std::string;
using std::string_view;
using std::format;
using namespace std::literals::string_view_literals;

// SG_* switches are short, case-sensitive tokens. Own the result so reading
// another switch cannot invalidate it. Ignore missing or oversized values.
inline string hostOption(const char* name) {
    char value[32]{};
    size_t length{};
    if(getenv_s(&length,value,sizeof(value),name)!=0 || !length) return {};
    return string(value,length-1); // The CRT counts the terminating NUL.
}

inline void require(bool ok, string_view what) {
    if (!ok) throw std::runtime_error(string(what));
}
inline Bytes slice(Bytes b, u64 at, u64 n) {
    require(at <= b.size() && n <= b.size()-at, "out of range binary field");
    return b.subspan(at,n);
}
template<class T> T read(Bytes b, u64 at) {
    T val{};
    std::memcpy(&val, slice(b,at,sizeof(T)).data(), sizeof(T));
    return val;
}
inline string_view str(Bytes b, u64 pos) {
    require(pos < b.size(),"bad string offset");
    auto ptr = reinterpret_cast<const char*>(b.data()+pos);
    auto end = static_cast<const char*>(std::memchr(ptr,0,b.size()-pos));
    require(end!=nullptr,"unterminated string");
    return {ptr,static_cast<size_t>(end-ptr)};
}
constexpr u64 up(u64 val, u64 align=4096) { return (val+align-1)&~(align-1); }
constexpr u64 down(u64 val) { return val & ~4095ull; }
struct Unsupported : std::runtime_error { using std::runtime_error::runtime_error; };
}

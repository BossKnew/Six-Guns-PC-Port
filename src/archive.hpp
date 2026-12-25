#pragma once
#include "base.hpp"

namespace sg {
class Package {
    void *file=nullptr,*mapping=nullptr;
    const u8* view=nullptr;
    size_t size=0;
public:
    enum class Profile {Direct,MainObb,PatchObb,ChineseFont};
    explicit Package(const std::filesystem::path& path, Profile profile=Profile::Direct);
    Package(const Package&)=delete;
    Package& operator=(const Package&)=delete;
    ~Package();
    Bytes bytes() const { return {view,size}; }
};
class Zip {
    Bytes data;
    struct Member { u32 offset, size, crc, packed; u16 method; };
    std::map<string,Member,std::less<>> members;
    std::vector<string> ordered;
public:
    explicit Zip(Bytes raw);
    size_t size() const { return members.size(); }
    Bytes raw() const { return data; }
    bool contains(string_view name) const { return members.contains(name); }
    const auto& paths() const { return ordered; }
    bool compressed(const string& name) const { return members.at(name).method==8; }
    Bytes stored(string_view name) const;
    string deflated(string_view name) const;
    std::map<string,string,std::less<>> achievementStrings() const;
};
struct ExpansionSet {
    static constexpr string_view mainName="main.29431.com.gameloft.android.ANMP.GloftSXHM.obb";
    static constexpr string_view patchName="patch.29523.com.gameloft.android.ANMP.GloftSXHM.obb";
    Bytes main,patch;
    void check() const;
};
struct GameFiles {
    std::unique_ptr<Package> apk,main,patch;
    static GameFiles open(const std::filesystem::path& root);
    ExpansionSet expansions() const { return {main->bytes(),patch->bytes()}; }
};
string sha256(Bytes data);
}

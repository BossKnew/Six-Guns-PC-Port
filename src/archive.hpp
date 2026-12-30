#pragma once
#include "base.hpp"

namespace sg {
class Package {
    void *file=nullptr,*mapping=nullptr;
    const u8* view=nullptr;
    size_t size=0;
public:
    enum class Profile {Apk,MainObb,PatchObb};
    explicit Package(const std::filesystem::path& path, Profile profile=Profile::Apk);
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
    bool compressed(string_view name) const;
    size_t memberSize(string_view name) const;
    Bytes stored(string_view name) const;
    void readInto(string_view name,std::span<u8> output) const;
    string readFile(string_view name) const;
    std::optional<string> signerCertificate() const;
    std::map<string,string,std::less<>> achievementStrings() const;
};
struct ExpansionSet {
    static constexpr string_view mainName="main.29431.com.gameloft.android.ANMP.GloftSXHM.obb";
    static constexpr string_view patchName="patch.29523.com.gameloft.android.ANMP.GloftSXHM.obb";
    Bytes main,patch;
    void check() const;
};
struct GameFiles {
    struct Entry {
        std::shared_ptr<Package> owner;
        std::shared_ptr<u8[]> owned;
        size_t offset=0,size=0;
        explicit operator bool() const { return size!=0; }
        Bytes bytes() const;
    };
    Entry apk,main,patch;
    bool bundledApk=false,bundledObb=false;
    static GameFiles open(const std::filesystem::path& root);
    Bytes apkBytes() const { return apk.bytes(); }
    bool hasBundledApk() const { return bundledApk; }
    bool hasBundledObb() const { return bundledObb; }
    ExpansionSet expansions() const { return {main.bytes(),patch.bytes()}; }
};
string sha256(Bytes data);
inline constexpr string_view androidImageHash="502fd831bcd6fe24d7e79f4ef41c3a36c7b6f02515df507c56618b4fd421d08e";
void verifyCompatibleApk(const Zip& apk);
}

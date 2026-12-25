#include "archive.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <zlib.h>

namespace sg {
string sha256(Bytes data) {
    BCRYPT_ALG_HANDLE alg{};
    require(BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)==0,"SHA256 provider");
    std::array<u8,32> hash{};
    auto rc=BCryptHash(alg,nullptr,0,const_cast<u8*>(data.data()),static_cast<ULONG>(data.size()),hash.data(),32);
    BCryptCloseAlgorithmProvider(alg,0);
    require(rc==0,"SHA256 failed");
    string out;
    for (auto v:hash) out+=format("{:02x}",v);
    return out;
}
namespace {
    struct Pin { size_t length; string_view label,digest; };
    static constexpr Pin pins[]={
        {27866311,"APK","224f2f7d9e4e3f49ffbc40094747cb85cae798ce2dc95c14e7026c23d8840f37"},
        {757030504,"OBB main","07ea412d5fed53c1050031e7f5b491d36539cf509a0eb29012b05403da502212"},
        {16911303,"OBB patch","9480370d7c9caad7500fbc3c3bb5a308e05d6cc89f25fb6929b3fe3aa3cfc7a8"},
        {117351964,"SourceHanSans.ttc","1382ea173f57af2ef9de32b41ce24d9c33fe69b8f4f2eae7cf05e64a4efd8aef"}
    };
}

GameFiles GameFiles::open(const std::filesystem::path& root) {
    namespace fs=std::filesystem;
    using Profile=Package::Profile;
    GameFiles result;
    // Enumerate native UTF-16 paths without MAX_PATH truncation, even on
    // systems where the global long-path option has not been enabled.
    auto path=fs::absolute(root).native();
    if(!path.starts_with(LR"(\\?\)"))
        path=path.starts_with(LR"(\\)") ? LR"(\\?\UNC\)"+path.substr(2) : LR"(\\?\)"+path;

    std::vector<fs::path> directories{path};
    while(!directories.empty() && !(result.apk && result.main && result.patch)) {
        auto dir=std::move(directories.back());
        directories.pop_back();
        const auto attr=GetFileAttributesW(dir.c_str());
        if(attr==INVALID_FILE_ATTRIBUTES || (attr&FILE_ATTRIBUTE_REPARSE_POINT)) continue;

        std::error_code ec;
        fs::directory_iterator it(dir,ec),end;
        for(; !ec && it!=end; it.increment(ec)) {
            const auto& entry=*it;
            std::error_code error;
            if(entry.is_directory(error)) {
                directories.push_back(entry.path());
                continue;
            }
            auto ext=entry.path().extension().wstring();
            bool apk=_wcsicmp(ext.c_str(),L".apk")==0;
            if(!apk && _wcsicmp(ext.c_str(),L".obb")!=0) continue;
            if(!entry.is_regular_file(error) ||
               (GetFileAttributesW(entry.path().c_str())&FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            const auto length=entry.file_size(error);
            if(error) continue;
            auto match=[&](std::unique_ptr<Package>& slot,Profile profile) {
                if(slot || length!=pins[static_cast<size_t>(profile)].length) return;
                try {
                    slot=std::make_unique<Package>(entry.path(),profile);
                } catch(const std::runtime_error&) {
                    // An unreadable or corrupt duplicate may precede the correct file.
                }
            };
            if(apk) match(result.apk,Profile::Direct);
            else {
                match(result.main,Profile::MainObb);
                match(result.patch,Profile::PatchObb);
            }
        }
    }
    if(!result.apk || !result.main || !result.patch)
        throw std::runtime_error(format(
            "Six-Guns 2.9.9a - missing or invalid:{}{}{}\n\n"
            "Place the original APK and both .obb files anywhere inside GameFiles next to the EXE. "
            "Extract the outer archive only. Keep the .obb files intact.",
            result.apk?"":"\n  APK",result.main?"":"\n  main.29431 OBB",result.patch?"":"\n  patch.29523 OBB"));
    result.expansions().check();
    Zip apk(result.apk->bytes());
    return result;
}

Package::Package(const std::filesystem::path& path,Profile profile) {
    const auto& pin=pins[static_cast<size_t>(profile)];
    size=pin.length;
    file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    require(file!=INVALID_HANDLE_VALUE,format("cannot open pinned {}",pin.label));
    try {
        LARGE_INTEGER length{};
        require(GetFileSizeEx(file,&length) && length.QuadPart==LONGLONG(size),format("unexpected {} length",pin.label));
        mapping=CreateFileMappingW(file,nullptr,PAGE_READONLY,0,0,nullptr);
        require(mapping!=nullptr,"read-only mapping failed");
        view=static_cast<const u8*>(MapViewOfFile(mapping,FILE_MAP_READ,0,0,0));
        require(view!=nullptr,format("{} view failed",pin.label));
        const auto hash=sha256(bytes());
        require(hash==pin.digest,format("{} SHA256 mismatch",pin.label));
        std::cout<<pin.label<<" sha256="<<hash<<" read-only\n";
    } catch (...) {
        if(view) UnmapViewOfFile(view);
        if(mapping) CloseHandle(mapping);
        CloseHandle(file);
        throw;
    }
}
Package::~Package() { UnmapViewOfFile(view); CloseHandle(mapping); CloseHandle(file); }

// Narrow ZIP32 reader for the pinned APK and external expansions. No filesystem extraction.
Zip::Zip(Bytes raw):data(raw) {
    require(raw.size()>=22,"short ZIP");
    u64 end=raw.size()-22;
    require(read<u32>(raw,end)==0x06054b50 && read<u16>(raw,end+20)==0,"unsupported ZIP trailer");
    const u16 count=read<u16>(raw,end+10);
    u64 at=read<u32>(raw,end+16);
    require(at+read<u32>(raw,end+12)==end,"bad directory size");
    for(u16 i=0;i<count;++i) {
        require(read<u32>(raw,at)==0x02014b50,"bad directory entry");
        const u16 len=read<u16>(raw,at+28);
        const auto path=slice(raw,at+46,len);
        const auto method=read<u16>(raw,at+10);
        if ((method==0 || method==8) && !(read<u16>(raw,at+8)&1)) {
            const u64 local=read<u32>(raw,at+42);
            require(read<u32>(raw,local)==0x04034b50,"bad local header");
            const u64 start=local+30+read<u16>(raw,local+26)+read<u16>(raw,local+28);
            const auto n=read<u32>(raw,at+24);
            const auto packed=read<u32>(raw,at+20);
            require((method!=0 || n==packed) && start+packed<=end,"bad stored range");
            const string name(reinterpret_cast<const char*>(path.data()),len);
            require(members.emplace(name,Member{static_cast<u32>(start),n,read<u32>(raw,at+16),packed,method}).second,"duplicate ZIP path");
            ordered.push_back(name);
        } else throw Unsupported("encrypted or unsupported ZIP member");
        at+=46ull+len+read<u16>(raw,at+30)+read<u16>(raw,at+32);
    }
    require(at==end,"inconsistent directory end");
}
Bytes Zip::stored(string_view name) const {
    auto it=members.find(name);
    if(it==members.end()) throw std::runtime_error("stored file absent: "+string(name));
    auto [offset,size,crc,packed,method]=it->second;
    require(!method && packed==size,"member is not stored");
    auto raw=slice(data,offset,size);
    require(crc32_z(0,raw.data(),raw.size())==crc,"bad CRC");
    return raw;
}
// resources.arsc in the pinned APK uses dense entry offsets and UTF-8 pools.
// Read only the unqualified string table. No Android services are needed.
std::map<string,string,std::less<>> Zip::achievementStrings() const {
    auto table=stored("resources.arsc");
    auto chunk=[](Bytes bytes,u64 pos) {
        const auto size=read<u32>(bytes,pos+4);
        const auto header=read<u16>(bytes,pos+2);
        require(header>=8 && size>=header,"invalid resource chunk");
        return slice(bytes,pos,size);
    };
    auto text=[](Bytes pool,u32 index) {
        require(read<u16>(pool,0)==1 && (read<u32>(pool,16)&256) &&
                index<read<u32>(pool,8),"resource string pool");
        u64 pos=u64(read<u32>(pool,20))+read<u32>(pool,read<u16>(pool,2)+4ull*index);
        auto length=[&] {
            unsigned n=read<u8>(pool,pos++);
            return n<128?n:((n&127)<<8)+read<u8>(pool,pos++);
        };
        length(); // UTF-16 code units
        auto n=length();
        auto result=str(pool,pos);
        require(n==result.size(),"resource UTF-8 size");
        return result;
    };
    require(read<u16>(table,0)==2 && read<u32>(table,8)==1,"APK resource table");
    auto start=read<u16>(table,2);
    auto values=chunk(table,start);
    auto package=chunk(table,start+values.size());
    require(read<u16>(package,0)==512,"APK resource package");
    auto types=chunk(package,read<u32>(package,268));
    auto keys=chunk(package,read<u32>(package,276));
    std::map<string,string,std::less<>> ids;
    for(size_t pos=read<u16>(package,2);pos<package.size();) {
        auto block=chunk(package,pos);
        pos+=block.size();
        if(read<u16>(block,0)!=513 || text(types,read<u8>(block,8)-1)!="string") continue;
        const auto header=read<u16>(block,2);
        auto config=slice(block,24,read<u32>(block,20)-4u);
        if(std::any_of(config.begin(),config.end(),[](u8 v){return v!=0;})) continue;
        require(!read<u8>(block,9),"sparse APK entries");
        for(u32 i=0;i<read<u32>(block,12);++i) {
            auto off=read<u32>(block,header+4ull*i);
            if(off==UINT32_MAX) continue;
            u64 entry=u64(read<u32>(block,16))+off;
            if(read<u16>(block,entry+2)&1) continue;
            auto name=text(keys,read<u32>(block,entry+4));
            if(!name.starts_with("sg_") && !name.starts_with("game_api_achievement_")) continue;
            auto value=entry+read<u16>(block,entry);
            require(read<u8>(block,value+3)==3,"expected achievement string");
            ids.emplace(name,text(values,read<u32>(block,value+4)));
        }
    }
    require(ids.contains("sg_ammo") && ids.contains("sg_angel"),"missing APK achievement names");
    return ids;
}
string Zip::deflated(string_view name) const {
    const auto [off,size,crc,packed,method]=members.at(string(name));
    require(method==8 && size<=32ull<<20,"expected DEFLATE member");
    auto input=slice(data,off,packed);
    string result(size,'\0');
    z_stream z{};
    z.next_in=const_cast<u8*>(input.data());z.avail_in=packed;
    z.next_out=reinterpret_cast<u8*>(result.data());z.avail_out=size;
    require(inflateInit2(&z,-MAX_WBITS)==Z_OK,"DEFLATE init");
    const auto status=inflate(&z,Z_FINISH);
    inflateEnd(&z);
    require(status==Z_STREAM_END && z.total_in==packed && z.total_out==size &&
            crc32_z(0,reinterpret_cast<const u8*>(result.data()),size)==crc,"invalid DEFLATE member");
    return result;
}
void ExpansionSet::check() const {
    Zip base(main),overlay(patch);
    require(base.size()==8422 && overlay.size()==20,"expansion directory mismatch");
    require(sha256(base.stored("texts"))!=sha256(overlay.stored("texts")),"overlay sample not distinct");
    require(!base.stored("levels.pak").empty() && !overlay.stored("sprites/ui_shop.bsprite").empty(),"missing OBB sample");
    std::cout<<"OBB read main=8422 patch=20 CRC=ok texts=different priority=unobserved\n";
}
}

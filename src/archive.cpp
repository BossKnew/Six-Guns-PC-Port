#include "archive.hpp"
#include <windows.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <zlib.h>

namespace sg {
namespace {
    Bytes bytesOf(string_view s) { return {reinterpret_cast<const u8*>(s.data()),s.size()}; }
    std::array<u8,32> sha256Digest(Bytes data) {
        BCRYPT_ALG_HANDLE alg{};
        require(BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)==0,"SHA256 provider");
        std::array<u8,32> hash{};
        auto rc=BCryptHash(alg,nullptr,0,const_cast<u8*>(data.data()),static_cast<ULONG>(data.size()),hash.data(),32);
        BCryptCloseAlgorithmProvider(alg,0);
        require(rc==0,"SHA256 failed");
        return hash;
    }
}
string sha256(Bytes data) {
    string out;
    for (auto v:sha256Digest(data)) out+=format("{:02x}",v);
    return out;
}
void verifyCompatibleApk(const Zip& apk) {
    const auto image=apk.readFile("lib/arm64-v8a/libAndroid.so");
    if(sha256(bytesOf(image))!=androidImageHash)
        throw std::runtime_error("incompatible lib/arm64-v8a/libAndroid.so");
    apk.readFile("lib/arm64-v8a/libgenerator.so");
    const auto dex=apk.readFile("classes.dex");
    require(dex.size()>=112 && dex.starts_with("dex\n"),"invalid classes.dex");
    apk.achievementStrings();
}
namespace {
    struct Pin { size_t length; string_view label,digest; };
    constexpr Pin mainObb{757030504,"OBB main","07ea412d5fed53c1050031e7f5b491d36539cf509a0eb29012b05403da502212"};
    constexpr Pin patchObb{16911303,"OBB patch","9480370d7c9caad7500fbc3c3bb5a308e05d6cc89f25fb6929b3fe3aa3cfc7a8"};
    // The ZIP reader is ZIP32 only.
    constexpr size_t maxApkSize=2ull<<30;
    constexpr size_t maxEmbeddedApkSize=256ull<<20;

    // Check whether an APK may supply embedded OBB files or a bundled game APK.
    bool hasEmbeddedData(const Zip& archive) {
        if(archive.contains("assets/obb/parts/1") || archive.contains("assets/app.png"))
            return true;
        for(const auto& name:archive.paths()) {
            const auto n=archive.memberSize(name);
            if(n==mainObb.length || n==patchObb.length) return true;
        }
        return false;
    }

    GameFiles::Entry readEmbeddedObb(const std::shared_ptr<Package>& package,const Zip& archive,const Pin& pin) {
        for(const auto& name:archive.paths()) {
            if(archive.memberSize(name)!=pin.length) continue;
            try {
                if(!archive.compressed(name)) {
                    const auto raw=archive.stored(name);
                    if(sha256(raw)==pin.digest) {
                        std::cout<<pin.label<<" (embedded) sha256="<<pin.digest<<" read-only\n";
                        return {package,{},static_cast<size_t>(raw.data()-package->bytes().data()),pin.length};
                    }
                } else {
                    std::shared_ptr<u8[]> buf(new u8[pin.length]);
                    archive.readInto(name,{buf.get(),pin.length});
                    if(sha256({buf.get(),pin.length})==pin.digest) {
                        std::cout<<pin.label<<" (embedded) sha256="<<pin.digest<<" read-only\n";
                        return {{},std::move(buf),0,pin.length};
                    }
                }
            } catch(const std::runtime_error&) {
            }
        }
        return {};
    }

    // This installer is a data source only. The last part spans both OBBs.
    // Never expose the installer or its paths to Android.
    std::shared_ptr<u8[]> readExpansions(const Zip& archive) {
        constexpr size_t total=mainObb.length+patchObb.length;
        std::vector<std::pair<string,size_t>> parts;
        size_t sum=0;
        for(size_t i=1;;++i) {
            auto name=format("assets/obb/parts/{}",i);
            if(!archive.contains(name)) break;
            const auto n=archive.memberSize(name);
            require(n>0 && n<=total-sum,"unexpected bundled OBB part size");
            sum+=n;
            parts.emplace_back(std::move(name),n);
        }
        require(!parts.empty() && sum==total,"unexpected bundled OBB size");
        std::shared_ptr<u8[]> buffer(new u8[total]);
        size_t offset=0;
        for(const auto& [name,n]:parts) {
            archive.readInto(name,{buffer.get()+offset,n});
            offset+=n;
        }
        require(sha256({buffer.get(),mainObb.length})==mainObb.digest,"bundled main OBB SHA256 mismatch");
        require(sha256({buffer.get()+mainObb.length,patchObb.length})==patchObb.digest,"bundled patch OBB SHA256 mismatch");
        return buffer;
    }
}

Bytes GameFiles::Entry::bytes() const {
    if(owned) return {owned.get()+offset,size};
    if(owner && size) return slice(owner->bytes(),offset,size);
    throw std::runtime_error("missing game file");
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

    std::vector<fs::path> directories{path},bundles;
    string apkError;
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
            if(apk) {
                if(length<22 || length>maxApkSize) continue;
                try {
                    auto candidate=std::make_shared<Package>(entry.path(),Profile::Apk);
                    Zip archive(candidate->bytes());
                    const bool embeddedSource=hasEmbeddedData(archive);
                    if(embeddedSource) bundles.push_back(entry.path());
                    if(!result.apk) {
                        if(archive.contains("lib/arm64-v8a/libAndroid.so")) {
                            verifyCompatibleApk(archive);
                            const auto total=archive.raw().size();
                            result.apk={std::move(candidate),{},0,total};
                            std::cout<<"APK 2.9.9a compatible, native image verified, read-only\n";
                        } else if(!embeddedSource && apkError.empty()) {
                            apkError=" (missing lib/arm64-v8a/libAndroid.so)";
                        }
                    }
                } catch(const std::runtime_error& e) {
                    // An unreadable or corrupt duplicate may precede the correct file.
                    if(!result.apk && apkError.empty()) apkError=format(" ({})",e.what());
                }
            } else {
                auto matchObb=[&](Entry& slot,Profile profile,const Pin& pin) {
                    if(slot || length!=pin.length) return;
                    try {
                        slot={std::make_shared<Package>(entry.path(),profile),{},0,pin.length};
                    } catch(const std::runtime_error&) {
                        // An unreadable or corrupt duplicate may precede the correct file.
                    }
                };
                matchObb(result.main,Profile::MainObb,mainObb);
                matchObb(result.patch,Profile::PatchObb,patchObb);
            }
        }
    }
    if(!result.apk || !result.main || !result.patch) {
        for(const auto& candidate:bundles) {
            if(result.apk && result.main && result.patch) break;
            try {
                auto package=std::make_shared<Package>(candidate,Profile::Apk);
                Zip archive(package->bytes());
                if(!result.main) {
                    if(auto entry=readEmbeddedObb(package,archive,mainObb)) {
                        result.main=std::move(entry);
                        result.bundledObb=true;
                    }
                }
                if(!result.patch) {
                    if(auto entry=readEmbeddedObb(package,archive,patchObb)) {
                        result.patch=std::move(entry);
                        result.bundledObb=true;
                    }
                }
                if((!result.main || !result.patch) && archive.contains("assets/obb/parts/1")) {
                    try {
                        auto buf=readExpansions(archive);
                        if(!result.main) {
                            result.main={{},buf,0,mainObb.length};
                            result.bundledObb=true;
                        }
                        if(!result.patch) {
                            result.patch={{},buf,mainObb.length,patchObb.length};
                            result.bundledObb=true;
                        }
                    } catch(const std::runtime_error&) {
                    }
                }
                if(!result.apk && archive.contains("assets/app.png")) {
                    try {
                        const auto len=archive.memberSize("assets/app.png");
                        require(len>=22 && len<=maxEmbeddedApkSize,"unexpected embedded APK size");
                        if(!archive.compressed("assets/app.png")) {
                            const auto raw=archive.stored("assets/app.png");
                            Zip inner(raw);
                            verifyCompatibleApk(inner);
                            result.apk={package,{},static_cast<size_t>(raw.data()-package->bytes().data()),raw.size()};
                        } else {
                            std::shared_ptr<u8[]> buf(new u8[len]);
                            archive.readInto("assets/app.png",{buf.get(),len});
                            Zip inner({buf.get(),len});
                            verifyCompatibleApk(inner);
                            result.apk={{},std::move(buf),0,len};
                        }
                        result.bundledApk=true;
                        std::cout<<"APK 2.9.9a compatible (embedded), native image verified, read-only\n";
                    } catch(const std::runtime_error& e) {
                        if(apkError.empty()) apkError=format(" ({})",e.what());
                    }
                }
            } catch(const std::runtime_error&) {
                continue;
            }
        }
    }
    if(!result.apk || !result.main || !result.patch)
        throw std::runtime_error(format(
            "Six-Guns 2.9.9a - missing or invalid:{}{}{}\n\n"
            "Place a compatible 2.9.9a APK and both .obb files (or an APK containing embedded OBBs) "
            "anywhere inside GameFiles next to the EXE. Keep the .obb files intact.",
            result.apk?"":"\n  APK"+apkError,
            result.main?"":"\n  main.29431 OBB",
            result.patch?"":"\n  patch.29523 OBB"));
    result.expansions().check();
    return result;
}

Package::Package(const std::filesystem::path& path,Profile profile) {
    const Pin* pin=profile==Profile::MainObb?&mainObb:profile==Profile::PatchObb?&patchObb:nullptr;
    const string_view label=pin?pin->label:"APK";
    file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    require(file!=INVALID_HANDLE_VALUE,format("cannot open {}",label));
    try {
        LARGE_INTEGER length{};
        require(GetFileSizeEx(file,&length) && length.QuadPart>0,"cannot read package length");
        size=static_cast<size_t>(length.QuadPart);
        require(pin?size==pin->length:size>=22 && size<=maxApkSize,format("unexpected {} length",label));
        mapping=CreateFileMappingW(file,nullptr,PAGE_READONLY,0,0,nullptr);
        require(mapping!=nullptr,"read-only mapping failed");
        view=static_cast<const u8*>(MapViewOfFile(mapping,FILE_MAP_READ,0,0,0));
        require(view!=nullptr,format("{} view failed",label));
        if(pin) {
            require(sha256(bytes())==pin->digest,format("{} SHA256 mismatch",label));
            std::cout<<label<<" sha256="<<pin->digest<<" read-only\n";
        }
    } catch (...) {
        if(view) UnmapViewOfFile(view);
        if(mapping) CloseHandle(mapping);
        CloseHandle(file);
        throw;
    }
}
Package::~Package() { UnmapViewOfFile(view); CloseHandle(mapping); CloseHandle(file); }

// Narrow ZIP32 reader for compatible APKs and external expansions. No filesystem extraction.
Zip::Zip(Bytes raw):data(raw) {
    require(raw.size()>=22,"short ZIP");
    const auto validEocd=[&](u64 pos) {
        return pos+22<=raw.size() &&
               read<u32>(raw,pos)==0x06054b50 &&
               read<u16>(raw,pos+4)==0 &&
               read<u16>(raw,pos+6)==0 &&
               read<u16>(raw,pos+8)==read<u16>(raw,pos+10) &&
               pos+22+read<u16>(raw,pos+20)==raw.size() &&
               u64(read<u32>(raw,pos+16))+read<u32>(raw,pos+12)==pos;
    };
    u64 end=raw.size()-22;
    if(!validEocd(end)) {
        const u64 minPos=raw.size()>65557?raw.size()-65557:0;
        bool found=false;
        for(u64 pos=end;pos>minPos;) {
            --pos;
            if(validEocd(pos)) { end=pos; found=true; break; }
        }
        require(found,"unsupported ZIP trailer");
    }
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
bool Zip::compressed(string_view name) const {
    const auto it=members.find(name);
    if(it==members.end()) throw std::runtime_error("missing file: "+string(name));
    return it->second.method==8;
}
size_t Zip::memberSize(string_view name) const {
    const auto it=members.find(name);
    if(it==members.end()) throw std::runtime_error("missing file: "+string(name));
    return it->second.size;
}
std::optional<string> Zip::signerCertificate() const {
    auto isAsciiEq=[](string_view a,string_view b) {
        return a.size()==b.size() && _strnicmp(a.data(),b.data(),a.size())==0;
    };
    string_view entry;
    if(contains("META-INF/CERT.RSA")) {
        entry="META-INF/CERT.RSA";
    } else {
        for(const auto& path:ordered) {
            if(path.size()<13 || _strnicmp(path.data(),"META-INF/",9)!=0) continue;
            const auto rest=string_view(path).substr(9);
            if(rest.find('/')!=rest.npos) continue;
            const auto dot=rest.rfind('.');
            if(dot==rest.npos || dot==0) continue;
            const auto ext=rest.substr(dot);
            if(isAsciiEq(ext,".RSA") || isAsciiEq(ext,".DSA") || isAsciiEq(ext,".EC")) {
                entry=path;
                break;
            }
        }
    }
    if(entry.empty()) return std::nullopt;
    const auto size=memberSize(entry);
    if(size==0 || size>(1ull<<20)) return std::nullopt;
    string encoded;
    try {
        encoded=readFile(entry);
    } catch(const std::runtime_error&) {
        return std::nullopt;
    }
    CRYPT_DATA_BLOB blob{static_cast<DWORD>(encoded.size()),reinterpret_cast<BYTE*>(encoded.data())};
    HCERTSTORE store=nullptr;
    if(!CryptQueryObject(CERT_QUERY_OBJECT_BLOB,&blob,CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED,
        CERT_QUERY_FORMAT_FLAG_BINARY,0,nullptr,nullptr,nullptr,&store,nullptr,nullptr))
        return std::nullopt;
    string der;
    if(auto cert=CertEnumCertificatesInStore(store,nullptr)) {
        der.assign(reinterpret_cast<const char*>(cert->pbCertEncoded),cert->cbCertEncoded);
        CertFreeCertificateContext(cert);
    }
    CertCloseStore(store,0);
    if(der.empty()) return std::nullopt;
    return der;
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
    auto contents=readFile("resources.arsc");
    Bytes table{reinterpret_cast<const u8*>(contents.data()),contents.size()};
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
string Zip::readFile(string_view name) const {
    const auto it=members.find(name);
    if(it==members.end()) throw std::runtime_error("missing file: "+string(name));
    const auto size=it->second.size;
    require(size<=32ull<<20,"oversized ZIP member");
    string result(size,'\0');
    readInto(name,{reinterpret_cast<u8*>(result.data()),result.size()});
    return result;
}
void Zip::readInto(string_view name,std::span<u8> output) const {
    const auto it=members.find(name);
    if(it==members.end()) throw std::runtime_error("missing file: "+string(name));
    const auto [off,size,crc,packed,method]=it->second;
    require(output.size()==size,"unexpected ZIP member size");
    if(method==0) {
        const auto raw=stored(name);
        std::copy(raw.begin(),raw.end(),output.begin());
        return;
    }
    require(method==8,"expected DEFLATE member");
    auto input=slice(data,off,packed);
    z_stream z{};
    z.next_in=const_cast<u8*>(input.data());z.avail_in=packed;
    z.next_out=output.data();z.avail_out=size;
    require(inflateInit2(&z,-MAX_WBITS)==Z_OK,"DEFLATE init");
    const auto status=inflate(&z,Z_FINISH);
    inflateEnd(&z);
    require(status==Z_STREAM_END && z.total_in==packed && z.total_out==size &&
            crc32_z(0,output.data(),size)==crc,"invalid DEFLATE member");
}
void ExpansionSet::check() const {
    Zip base(main),overlay(patch);
    require(base.size()==8422 && overlay.size()==20,"expansion directory mismatch");
    require(sha256(base.stored("texts"))!=sha256(overlay.stored("texts")),"overlay sample not distinct");
    require(!base.stored("levels.pak").empty() && !overlay.stored("sprites/ui_shop.bsprite").empty(),"missing OBB sample");
    std::cout<<"OBB read main=8422 patch=20 CRC=ok texts=different priority=unobserved\n";
}
}

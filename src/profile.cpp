#include "android.hpp"
#include <windows.h>
#include <fstream>

namespace sg {
namespace {
// Only guest save slots, never the analytics cache, tokens or arbitrary paths.
// Fixed order, a missing slot is encoded separately from a zero-length file.
constexpr std::array names={"save_a","save_b","save_common","save_settings","save_td","save_tracking"};
constexpr auto header="SGPC299A:1\n"sv;
// v1 is still accepted. Keep its exact output until the game creates
// quest slots. Only these literal guest basenames may be persisted.
constexpr auto questHeader="SGPC299A:2\n"sv;
constexpr std::array questNames={"save_quests","save_hiddenquests","save_llvl",
    "save_a04","save_b04","save_hiddenquests_a04","save_hiddenquests_b04"};
constexpr u32 missing=0xffffffff,limit=8<<20,prefLimit=1<<20;
void append32(Buffer& b,u32 value) {
    auto at=b.size();
    b.resize(at+4);
    std::memcpy(b.data()+at,&value,4);
}
}

void Android::loadProfile(const std::filesystem::path& file) {
    require(!screen.ready && profile.empty() && !file.empty(),"invalid profile init");
    profile=file;
    if(!std::filesystem::exists(profile)) return;
    const auto size=std::filesystem::file_size(profile);
    require(size>=header.size()+64 && size<=header.size()+64+prefLimit+(64ull<<20)+4*(names.size()+questNames.size()),"profile size");
    Buffer data(size);
    std::ifstream in(profile,std::ios::binary);
    in.read(reinterpret_cast<char*>(data.data()),size);
    const bool extended=std::equal(questHeader.begin(),questHeader.end(),data.begin());
    require(in && (extended || std::equal(header.begin(),header.end(),data.begin())),"profile header");
    Bytes body=Bytes(data).first(size-64);
    lastDigest=sha256(body);
    require(lastDigest.size()==64 && std::equal(lastDigest.begin(),lastDigest.end(),data.end()-64),"profile checksum");
    auto offset=header.size();
    std::map<string,RamFile> files;
    u64 total=0;
    auto getSlot=[&](const char* name) {
        const auto n=read<u32>(body,offset);
        offset+=4;
        if(n==missing) return;
        total+=n;
        require(n<=limit && total<=(64ull<<20),"profile slot size");
        const auto b=slice(body,offset,n);
        files[privateDir+"/"+name]=std::make_shared<Buffer>(b.begin(),b.end());
        offset+=n;
    };
    for(auto name:names) getSlot(name);
    if(extended) for(auto name:questNames) getSlot(name);
    // String preferences live inside this offline game instance. They stay
    // separate from Windows settings and never become filesystem paths.
    decltype(preferences) prefs;
    const auto prefStart=offset;
    require(body.size()-offset<=prefLimit,"preferences too large");
    auto get=[&]() {
        auto n=read<u32>(body,offset);
        offset+=4;
        auto v=slice(body,offset,n);
        offset+=n;
        return string(v.begin(),v.end());
    };
    unsigned entries=0;
    while(offset<body.size()) {
        require(++entries<=1024,"too many preferences");
        auto group=get(),key=get(),value=get();
        require(prefs[group].emplace(key,value).second,"duplicate preference");
    }
    std::cout<<"PROFILE preferences="<<entries<<" bytes="<<offset-prefStart<<'\n';
    preferences=std::move(prefs);
    std::cout<<"PROFILE loaded slots="<<files.size()<<" bytes="<<size<<'\n';
    transientFiles.merge(files);
}

void Android::checkpoint() {
    if(writing.valid() && writing.wait_for(std::chrono::seconds(0))==std::future_status::ready) finishCommit();
    if(profile.empty() || !saveDirty) return;
    const bool extended=std::any_of(questNames.begin(),questNames.end(),
        [&](auto name){return transientFiles.contains(privateDir+"/"+name);});
    const auto version=extended?questHeader:header;
    Buffer data(version.begin(),version.end());
    unsigned count=0;
    auto putSlot=[&](const char* name) {
        auto it=transientFiles.find(privateDir+"/"+name);
        auto file=it==transientFiles.end()?RamFile{}:it->second;
        if(file) {
            // The engine re-opens committed files as rb+ for verification.
            // A read-only use of that handle must not block unrelated saves.
            for(auto& [_,r]:readers) if(r.pendingWrite && r.memory==file) return false;
            require(file->size()<=limit,"profile slot too large");
            ++count;
        }
        u32 n=file?u32(file->size()):missing;
        append32(data,n);
        if(file) data.insert(data.end(),file->begin(),file->end());
        return true;
    };
    for(auto name:names) if(!putSlot(name)) return;
    if(extended) for(auto name:questNames) if(!putSlot(name)) return;
    saveDirty=false;
    if(!count) return;
    auto prefStart=data.size();
    auto put=[&](const string& v) {
        require(v.size()+4+data.size()-prefStart<=prefLimit,"preferences too large");
        append32(data,u32(v.size()));
        data.insert(data.end(),v.begin(),v.end());
    };
    unsigned entries=0;
    for(auto& [group,map]:preferences) for(auto& [key,value]:map) {
        require(++entries<=1024,"too many preferences");
        put(group);put(key);put(value);
    }
    const auto digest=sha256(data);
    if(digest==lastDigest) return;
    data.insert(data.end(),digest.begin(),digest.end());
    // No guest pointers leave the owner. Allow a single disk commit to
    // overlap the next update, serialize writes and drain before shutdown.
    finishCommit();
    const auto size=data.size();
    auto write=[file=profile,bytes=std::move(data)] {
        auto tmp=file;
        tmp+=L".tmp";
        std::ofstream out(tmp,std::ios::binary|std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
        out.close();
        require(out.good(),"profile write");
        require(MoveFileExW(tmp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0,"profile commit");
    };
    if(asyncCommit) writing=std::async(std::launch::async,std::move(write));
    else write();
    lastDigest=digest;
    std::cout<<"PROFILE "<<(asyncCommit?"queued":"saved")<<" slots="<<count<<" bytes="<<size<<" prefs="<<entries<<"\n";
}
}

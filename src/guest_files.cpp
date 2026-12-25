#include "android.hpp"
#include <bit>
#include <cmath>

namespace sg {
// Android-only namespace. No argument from the guest becomes a Windows path.
string Android::guestPath(string_view in) const {
    require(!in.empty() && in.size()<=4096 && in.find('\0')==in.npos,"invalid guest path");
    string out=(in.front()=='/' || cwd=="/")?"":cwd;
    while(!in.empty()) {
        auto end=in.find('/');
        auto component=in.substr(0,end);
        if(component=="..") {
            if(!out.empty()) out.resize(out.rfind('/'));
        } else if(!component.empty() && component!=".") {
            out+='/';
            out+=component;
        }
        if(end==in.npos) break;
        in.remove_prefix(end+1);
    }
    if(out.empty()) return "/";
    const auto replaceRoot=[&](string_view prefix,string_view replacement) {
        if(out==prefix || (out.starts_with(prefix) && out[prefix.size()]=='/'))
            out.replace(0,prefix.size(),replacement);
    };
    replaceRoot("/sdcard","/storage/emulated/0");
    replaceRoot("/mnt/sdcard","/storage/emulated/0");
    replaceRoot("/storage/emulated/0/android","/storage/emulated/0/Android");
    replaceRoot("/storage/emulated/0/Android/OBB","/storage/emulated/0/Android/obb");
    // The native archive reader lowercases filenames on Android shared storage.
    // Only resolve existing mapped files. Private storage remains case sensitive.
    for(const auto& [path,bytes]:expansions)
        if(path.size()==out.size() && _stricmp(path.c_str(),out.c_str())==0) return path;
    return out;
}

std::optional<u64> Android::nativeIo(const string& name) {
    const auto a=cpu.arg(0),b=cpu.arg(1),c=cpu.arg(2),d=cpu.arg(3);
    if(name=="sysconf" && (a==0x27 || a==0x28)) return 4096;
    if(name=="sysconf" && (a==0x60 || a==0x61)) {
        // Only guest contexts capable of sharing pages count as vCPUs.
        // The isolated decoder and host thread pool are not guest CPUs.
        if(++counts["cpu.online.queries"]==1)
            std::cout<<format("CPU sysconf online={}\n",cpu.onlineCpus());
        return cpu.onlineCpus();
    }
    if(name=="mmap" || name=="mmap64") {
        const auto fd=cpu.arg(4),offset=cpu.arg(5);
        if(a || !b || c!=1 || (d!=1 && d!=2) || (offset&4095) || !readers.contains(fd) || readers.at(fd).stream)
            throw Unsupported(format("guest {} start={:#x} size={} prot={:#x} flags={:#x} fd={} offset={:#x}",
                                    name,a,b,c,d,fd,offset));
        if(readers.at(fd).memory) throw Unsupported("mmap of mutable file");
        auto data=slice(readers.at(fd).contents(),offset,b);
        auto base=cpu.mapFile(data);
        std::cout<<format("VFS mmap fd={} offset={:#x} size={} base={:#x} read-only\n",fd,offset,b,base);
        return base;
    }
    if(name=="msync" && a>=0x100000000ull && a<0x110000000ull && !(a&4095) &&
       b && b<=0x110000000ull-a && (c==0 || c==1 || c==4)) {
        // This address range contains only immutable file pages. Check every
        // referenced page. There can be no dirty data for the host to flush.
        for(u64 offset=0;offset<b;offset+=4096) cpu.load<u8>(a+offset);
        return 0;
    }
    if(name=="munmap") {
        cpu.unmapFile(a,b);
        std::cout<<format("VFS munmap base={:#x} size={}\n",a,b);
        return 0;
    }
    auto failure=[&](u32 error,u64 result=~0ull) {
        cpu.store<u32>(tlsBase+0x100,error);
        return result;
    };
    if(name=="opendir") {
        auto path=guestPath(cpu.text(a));
        if(!directories.contains(path)) return failure(2,0);
        if(openDirectories.size()>=64) return failure(24,0);
        const auto handle=allocate(288);
        auto& entries=openDirectories[handle].entries;
        entries.emplace_back(".",4);entries.emplace_back("..",4);
        const string prefix=path=="/"?"/":path+"/";
        auto child=[&](const string& p,u8 type) {
            if(!p.starts_with(prefix)) return;
            auto leaf=p.substr(prefix.size());
            if(leaf.empty() || leaf.find('/')!=string::npos) return;
            require(leaf.size()<256,"guest directory name");
            entries.emplace_back(leaf,type);
        };
        for(auto& dir:directories) child(dir,4);
        for(auto& [file,_]:transientFiles) child(file,8);
        for(auto& [file,_]:expansions) child(file,8);
        child(baseDir+"/base.apk",8);
        child(baseDir+"/lib/arm64/libAndroid.so",8);
        child(baseDir+"/lib/arm64/libgenerator.so",8);
        std::cout<<format("VFS opendir {} count={}\n",path,entries.size());
        return handle;
    }
    if(name=="closedir" || name=="readdir") {
        if(!openDirectories.contains(a)) return failure(9,name=="closedir"?~0ull:0);
        if(name=="closedir") {openDirectories.erase(a);deallocate(a);return 0;}
        auto& dir=openDirectories.at(a);
        if(dir.next==dir.entries.size()) return 0;
        const auto& [filename,type]=dir.entries[dir.next++];
        const auto dst=a+8;
        cpu.store<u64>(dst,dir.next);
        cpu.store<u64>(dst+8,dir.next);
        cpu.store<std::uint16_t>(dst+16,std::uint16_t(up(20+filename.size(),8)));
        cpu.store<u8>(dst+18,type);
        cpu.put(dst+19,{reinterpret_cast<const u8*>(filename.c_str()),filename.size()+1});
        return dst;
    }
    if(name=="statfs" || name=="statfs64") {
        auto path=guestPath(cpu.text(a));
        if(!directories.contains(path) && !transientFiles.contains(path) && !expansions.contains(path)) return failure(2);
        u64 used=0;
        for(auto& [_,file]:transientFiles) used+=up(file->size());
        const u64 blocks=(64ull<<20)/4096,free=blocks-std::min(blocks,used/4096);
        // LP64 Android statfs. Report the temporary volume, never the host disk.
        const u64 fs[]={0x01021994,4096,blocks,free,free,256,256-transientFiles.size(),0,255,4096,0,0,0,0,0};
        cpu.put(b,{reinterpret_cast<const u8*>(fs),sizeof(fs)});
        std::cout<<format("VFS statfs {} available_blocks={}\n",path,free);
        return 0;
    }
    // Android arm64 bionic sys/stat.h. Guest timestamps use the virtual epoch.
    auto writeStat=[&](string_view path,Bytes bytes,bool dir,bool writable) {
        u64 inode=14695981039346656037ull;
        for(u8 ch:path) inode=(inode^ch)*1099511628211ull;
        cpu.put(b,Buffer(128));
        cpu.store<u64>(b,1);
        cpu.store<u64>(b+8,inode);
        cpu.store<u32>(b+16,dir?(writable?0040700u:0040555u):(writable?0100600u:0100444u));
        cpu.store<u32>(b+20,dir?2:1);
        cpu.store<u64>(b+48,bytes.size());
        cpu.store<u32>(b+56,4096);
        cpu.store<u64>(b+64,(bytes.size()+511)/512);
        return 0;
    };
    if((name=="fstat" || name=="fstat64") && readers.contains(a) && !readers.at(a).stream) {
        auto bytes=readers.at(a).contents();
        for(auto& [path,data]:transientFiles) if(data==readers.at(a).memory) return writeStat(path,bytes,false,true);
        for(auto& [path,data]:expansions) if(data.data()==bytes.data()) return writeStat(path,bytes,false,false);
        if(bytes.data()==assets->raw().data()) return writeStat(baseDir+"/base.apk",bytes,false,false);
        throw Unsupported("guest fstat unknown file");
    }
    if(name=="getcwd") {
        if(!a) throw Unsupported("allocating getcwd");
        if(b<=cwd.size()) return failure(34,0);
        cpu.put(a,{reinterpret_cast<const u8*>(cwd.c_str()),cwd.size()+1});
        return a;
    }
    const bool stream=name=="fopen" || name=="fopen64";
    const bool metadata=name=="stat" || name=="stat64" || name=="lstat" || name=="lstat64";
    if(stream || metadata || name=="open" || name=="open64" || name=="access" || name=="chdir" || name=="mkdir" ||
       name=="remove" || name=="unlink") {
        const auto input=cpu.text(a);
        if(input=="/dev/urandom") return std::nullopt;
        if(input.empty()) return failure(2,stream?0:~0ull);
        const auto path=guestPath(input);
        const bool dir=directories.contains(path);
        const bool writable=(path.starts_with(privateDir+"/") || path.starts_with(dataDir+"/")) &&
            path!=privateDir+"/AndroidDevConfig.bin";
        const bool inMemory=transientFiles.contains(path);
        if(name=="remove" || name=="unlink") {
            if(!writable) return failure(13);
            saveDirty=true;
            return transientFiles.erase(path)?0:failure(2);
        }
        Bytes bytes{};
        if(inMemory) bytes=*transientFiles.at(path);
        else if(expansions.contains(path)) bytes=expansions.at(path);
        else if(path==baseDir+"/base.apk") bytes=assets->raw();
        else if(path==baseDir+"/lib/arm64/libAndroid.so") bytes=nativeBytes("libAndroid.so");
        else if(path==baseDir+"/lib/arm64/libgenerator.so") bytes=nativeBytes("libgenerator.so");
        else if(path==privateDir+"/AndroidDevConfig.bin" && !screen.deviceReport.empty())
            bytes={reinterpret_cast<const u8*>(screen.deviceReport.data()),screen.deviceReport.size()};
        const bool file=inMemory || !bytes.empty();
        if(metadata) {
            std::cout<<format("VFS stat {} exists={}\n",path,dir || file);
            if(!dir && !file) return failure(2);
            return writeStat(path,bytes,dir,writable);
        }
        if(name=="chdir") {
            std::cout<<"VFS chdir "<<path<<" exists="<<dir<<"\n";
            if(!dir) return failure(file?20:2);
            cwd=path;
            return 0;
        }
        if(name=="mkdir") {
            if(dir || file) return failure(17);
            if(!writable) return failure(13);
            if(!directories.contains(path.substr(0,path.rfind('/')))) return failure(2);
            require(directories.size()<2048,"guest directory limit");
            directories.insert(path);
            std::cout<<"VFS mkdir "<<path<<" memory-only\n";
            return 0;
        }
        if(name=="access") {
            if(!dir && !file) return failure(2);
            if(((b&2) && !writable) || ((b&1) && !dir)) return failure(13);
            return 0;
        }
        const string mode=stream?cpu.text(b,16):format("{:#x}",b);
        bool read=stream?(mode=="rb" || mode=="r"):(u32(b)&~0x88000u)==0;
        if(stream && !read) {
            auto normalized=mode;
            std::erase(normalized,'b');
            if(normalized!="a" && normalized!="w" && normalized!="a+" && normalized!="w+" && normalized!="r+")
                throw Unsupported("unrecognized fopen mode");
            if(!writable || dir) return failure(13,0);
            if(!directories.contains(path.substr(0,path.rfind('/'))) || (!file && normalized=="r+")) return failure(2,0);
            require(readers.size()<128 && (inMemory || transientFiles.size()<256),"guest RAM file limit");
            auto& backing=transientFiles[path];
            if(!backing) backing=std::make_shared<Buffer>();
            if(normalized.front()=='w') backing->clear();
            const bool append=normalized.front()=='a';
            auto handle=allocate(256);
            readers.emplace(handle,NativeReader{{},append?backing->size():0,false,true,backing,
                                               normalized.ends_with('+'),true,append,false,normalized.front()=='w'});
            std::cout<<format("VFS RAM fopen {} mode={}\n",path,mode);
            return handle;
        }
        if(!read) throw Unsupported(format("guest write mode={} path={}",mode,path));
        if(!file) {
            std::cout<<"VFS read unavailable "<<path<<"\n";
            return failure(dir?21:2,stream?0:~0ull);
        }
        require(readers.size()<128,"guest reader limit");
        const u64 handle=stream?allocate(256):nextFd++;
        readers.emplace(handle,NativeReader{inMemory?Bytes{}:bytes,0,false,stream,
                                           inMemory?transientFiles.at(path):RamFile{}});
        std::cout<<format("VFS native {} {} size={} handle={:#x}\n",name,path,bytes.size(),handle);
        return handle;
    }
    if(name=="fflush" && !a) return 0; // guest RAM writes are unbuffered
    if(name=="clearerr" || name=="getc" || name=="ungetc" || name=="fgets" || name=="setvbuf") {
        auto handle=name=="fgets"?c:name=="ungetc"?b:a;
        if(!readers.contains(handle)) return std::nullopt;
        auto& r=readers.at(handle);
        require(r.stream,"stdio stream required");
        if(name=="clearerr") {r.eof=r.error=false;return 0;}
        if(name=="setvbuf") return u32(c)<=2?0:u32(-1); // RAM streams are always coherent
        require(r.readable,"unreadable stream");
        auto data=r.contents();
        if(name=="ungetc") {
            if(u32(a)==UINT32_MAX || !r.position || r.position>data.size() || data[r.position-1]!=u8(a)) return u32(-1);
            --r.position;
            r.eof=false;
            return u8(a);
        }
        if(name=="getc") {
            if(r.position>=data.size()) {r.eof=true;return u32(-1);}
            return data[r.position++];
        }
        if(std::int32_t(b)<=0) return 0;
        if(u32(b)==1) {cpu.store<u8>(a,0);return a;}
        if(r.position>=data.size()) {r.eof=true;return 0;}
        const auto begin=r.position;
        while(r.position-begin<u32(b)-1) {
            if(r.position==data.size()) {r.eof=true;break;}
            if(data[r.position++]=='\n') break;
        }
        cpu.put(a,data.subspan(begin,r.position-begin));
        cpu.store<u8>(a+(r.position-begin),0);
        return a;
    }
    if(name!="fread" && name!="read" && name!="fseek" && name!="ftell" && name!="feof" &&
       name!="fwrite" && name!="fflush" && name!="ferror" &&
       name!="fclose" && name!="close" && name!="lseek" && name!="lseek64" && name!="rewind" &&
       name!="fseeko" && name!="ftello" && name!="fseeko64" && name!="ftello64") return std::nullopt;
    const u64 handle=(name=="fread" || name=="fwrite")?d:a;
    auto it=readers.find(handle);
    if(it==readers.end()) return std::nullopt;
    auto& r=it->second;
    require(r.stream==(name.starts_with('f') || name=="rewind"),"guest handle type mismatch");
    if(name=="fclose" || name=="close") {
        if(r.stream) deallocate(handle);
        if(r.pendingWrite) saveDirty=true;
        readers.erase(it);
        return 0;
    }
    if(name=="ftell" || name.starts_with("ftello")) return r.position;
    if(name=="fflush") {
        if(r.pendingWrite) {saveDirty=true;r.pendingWrite=false;}
        return 0;
    }
    if(name=="ferror") return r.error;
    if(name=="fwrite") {
        if(!b || !c) return 0;
        if(!r.writable || !r.memory) {
            r.error=true;
            std::cout<<format("VFS fwrite EBADF handle={:#x} count={} stride={}\n",handle,c,b);
            return failure(9,0);
        }
        if(r.append) r.position=r.memory->size();
        constexpr u64 maxSize=8ull<<20;
        require(r.position<=maxSize && c<=(maxSize-r.position)/b,"RAM file write bound");
        auto end=r.position+b*c;
        if(end>r.memory->size()) {
            u64 used=end-r.memory->size();
            for(auto& [_,memory]:transientFiles) used+=memory->size();
            require(used<=64ull<<20,"RAM file budget");
            r.memory->resize(end);
        }
        cpu.get(a,std::span<u8>(*r.memory).subspan(r.position,b*c));
        r.pendingWrite=true;
        r.position=end;
        return c;
    }
    if(name=="feof") return r.eof;
    if(name=="rewind") {r.position=0;r.eof=r.error=false;return 0;}
    if(name=="fread" || name=="read") {
        u64 stride=r.stream?b:1;
        if(!stride || !c) return 0;
        require(c<=(64ull<<20)/stride,"guest read limit");
        auto total=stride*c;
        if(!r.readable) {
            r.error=true;
            return failure(9,r.stream?0:~0ull);
        }
        const auto data=r.contents();
        auto remaining=data.size()-std::min<u64>(r.position,data.size());
        auto n=std::min<u64>(total,remaining);
        if(n) cpu.put(r.stream?a:b,data.subspan(r.position,n));
        r.position+=n;
        if(r.stream && n<total) r.eof=true;
        return n/stride;
    }
    if(u32(c)>2) return failure(22);
    auto base=u32(c)==0?0:u32(c)==1?r.position:r.contents().size();
    auto next=base+b;
    if(next>INT64_MAX || (std::int64_t(b)>0 && next<base)) return failure(22);
    r.position=next;r.eof=false;
    return r.stream?0:next;
}
}

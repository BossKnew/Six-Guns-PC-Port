#include "android.hpp"
#include <zlib.h>

namespace sg {
// dup() shares the open file description, including its cursor. detachFd()
// transfers ownership to guest native code. None of these integers is a host FD.
u64 Android::descriptorCall(const string& sig,const Words& args) {
    auto id=args.at(0);
    auto publish=[&](std::shared_ptr<OpenFile> data){
        require(nextFd<4096,"descriptor limit");
        auto wrapper=newRef({"android/os/ParcelFileDescriptor",""});
        descriptors[nextFd]=std::move(data);
        parcels[wrapper]=nextFd++;
        return wrapper;
    };
    if(sig=="android/os/ParcelFileDescriptor.open(Ljava/io/File;I)Landroid/os/ParcelFileDescriptor;") {
        const auto& path=object(id).value;
        require(args.at(1)==0x10000000 && cacheFiles.contains(path),"expected read-only cache descriptor");
        auto file=cacheFiles.at(path);
        std::cout<<format("VFS fd open mode=r bytes={} read_only={}\n",file->bytes.size(),file->readOnly);
        return publish(std::make_shared<OpenFile>(OpenFile{file}));
    }
    if(sig=="android/os/ParcelFileDescriptor.getFileDescriptor()Ljava/io/FileDescriptor;") {
        require(parcels.contains(id),"closed parcel");
        auto ref=newRef({"java/io/FileDescriptor",""});
        fdOwners[ref]=id;
        return ref;
    }
    if(sig=="android/os/ParcelFileDescriptor.dup(Ljava/io/FileDescriptor;)Landroid/os/ParcelFileDescriptor;")
        return publish(descriptors.at(parcels.at(fdOwners.at(id))));
    if(sig=="android/os/ParcelFileDescriptor$AutoCloseInputStream.<init>(Landroid/os/ParcelFileDescriptor;)V") {
        auto parcel=args.at(1);
        auto& fd=*descriptors.at(parcels.at(parcel));
        auto& bytes=fd.file->bytes;
        inputs[id]={{reinterpret_cast<const u8*>(bytes.data()),bytes.size()},fd.position,0,parcel};
        return 0;
    }
    if(sig=="android/system/Os.lseek(Ljava/io/FileDescriptor;JI)J") {
        auto& fd=*descriptors.at(parcels.at(fdOwners.at(id)));
        u64 offset=args.at(1)|(args.at(2)<<32);
        u64 origin=args.at(3);
        require(origin<=2,"undefined whence");
        u64 pos=(origin==0?0:origin==1?fd.position:fd.file->bytes.size())+offset;
        require(pos<=fd.file->bytes.size(),"bad seek");
        return fd.position=pos;
    }
    if(sig=="android/os/ParcelFileDescriptor.close()V") {
        if(parcels.contains(id)) {descriptors.erase(parcels.at(id));parcels.erase(id);}
        return 0;
    }
    if(sig=="android/os/ParcelFileDescriptor.detachFd()I") {
        auto result=parcels.at(id);
        parcels.erase(id);
        std::cout<<"VFS detach guest fd="<<result<<"\n";
        return result;
    }
    throw Unsupported("descriptor API "+sig);
}
// POSIX guest names have no conversion to Windows paths.
u64 Android::fileCall(const string& sig,const Words& args) {
    auto& self=object(args.at(0));
    const string cache=string("/data/user/0/")+pkg+"/code_cache";
    if(sig=="android/app/Application.getCodeCacheDir()Ljava/io/File;")
        return newRef({"java/io/File",cache});
    auto normal=[](string_view path){
        if(!path.starts_with('/') || path.size()>4096 || path.find('\0')!=path.npos)
            throw Unsupported("non-absolute or invalid guest file name");
        string result;
        while(!path.empty()) {
            auto next=path.find('/',1);
            auto part=path.substr(1,next-1);
            if(part=="..") {
                if(!result.empty()) result.resize(result.rfind('/'));
            } else if(!part.empty() && part!=".") {
                result+='/';result+=part;
            }
            if(next==path.npos) break;
            path.remove_prefix(next);
        }
        return result.empty()?string("/"):result;
    };
    if(sig=="java/io/File.<init>(Ljava/lang/String;)V") {
        self.value=normal(object(args.at(1)).value);
        return 0;
    }
    if(sig=="java/io/File.<init>(Ljava/io/File;Ljava/lang/String;)V" ||
       sig=="java/io/File.<init>(Ljava/lang/String;Ljava/lang/String;)V") {
        self.value=normal(object(args.at(1)).value+"/"+object(args.at(2)).value);
        return 0;
    }
    auto cached=[&](const string& path) {
        require(path.starts_with(cache+"/") && path==normal(path),"only virtual code cache is writable");
        return path;
    };
    if(sig=="android/system/Os.rename(Ljava/lang/String;Ljava/lang/String;)V") {
        auto from=cached(self.value),to=cached(object(args.at(1)).value);
        require(cacheFiles.contains(from) && !cacheDirs.contains(to) &&
            cacheDirs.contains(to.substr(0,to.rfind('/'))),"invalid cache rename");
        if(from!=to) {
            cacheFiles[to]=cacheFiles.at(from);
            cacheFiles.erase(from);
        }
        return 0;
    }
    auto id=args.at(0);
    if(sig=="java/io/FileOutputStream.<init>(Ljava/io/File;)V") {
        auto name=cached(object(args.at(1)).value);
        require(cacheFiles.size()<64 && !cacheDirs.contains(name) &&
                cacheDirs.contains(name.substr(0,name.rfind('/'))),"cache file location");
        if(auto it=cacheFiles.find(name);it!=cacheFiles.end()) require(!it->second->readOnly,"read-only cache file");
        cacheWrites[id]=cacheFiles[name]=std::make_shared<CachedFile>();
        std::cout<<"VFS opened transient output in code_cache\n";
        return 0;
    }
    if(sig=="java/io/FileOutputStream.write([BII)V") {
        auto& out=cacheWrites.at(id)->bytes;
        auto& src=object(args.at(1));
        auto start=args.at(2),n=args.at(3);
        require(src.kind=="[B" && start<=src.value.size() && n<=src.value.size()-start &&
                out.size()+n<=64ull<<20,"cache write bounds");
        out.append(src.value,start,n);
        return 0;
    }
    if(sig=="java/io/FileOutputStream.getFD()Ljava/io/FileDescriptor;") {
        require(cacheWrites.contains(id),"no pending output");
        auto fd=newRef({"java/io/FileDescriptor",""});
        fileDescriptors[fd]=id;
        return fd;
    }
    if(sig=="java/io/FileDescriptor.sync()V") {
        // All writes target the in-memory file itself, with no buffered OS handle.
        require(cacheWrites.contains(fileDescriptors.at(id)),"closed descriptor");
        return 0;
    }
    if(sig=="java/io/FileOutputStream.close()V") {
        if(auto it=cacheWrites.find(id);it!=cacheWrites.end()) {
            std::cout<<"VFS closed transient output bytes="<<it->second->bytes.size()<<"\n";
            cacheWrites.erase(it);
        }
        return 0;
    }
    const auto& path=self.kind=="java/io/File"?self.value:object(args.at(1)).value;
    const auto& native=object(nativeDir).value;
    const bool apk=path==object(apksource).value;
    const bool lib=path==native+"/libAndroid.so" || path==native+"/libgenerator.so";
    cacheDirs.insert(cache);
    const bool expansion=expansions.contains(path);
    const bool file=apk || lib || expansion || cacheFiles.contains(path);
    const bool dir=path=="/" || cacheDirs.contains(path) || path==native || (cache+"/").starts_with(path+"/")
                   || (native+"/").starts_with(path+"/") || (!expansions.empty() && (obbDir+"/").starts_with(path+"/"));
    if(sig=="java/io/File.length()J" && expansion) return expansions.at(path).size();
    if(sig=="java/io/File.exists()Z") return file || dir;
    if(sig=="java/io/File.isFile()Z") return file;
    if(sig=="java/io/File.mkdirs()Z") {
        if(dir || file || !path.starts_with(cache+"/")) return 0;
        for(size_t p=cache.size()+1;p<=path.size();++p) if(p==path.size() || path[p]=='/') {
            auto name=path.substr(0,p);
            if(cacheFiles.contains(name)) return 0;
            require(cacheDirs.size()<128,"too many cache directories");
            cacheDirs.insert(name);
        }
        std::cout<<"VFS mkdir under code_cache (RAM only)\n";
        return 1;
    }
    if(sig=="java/io/File.setReadOnly()Z") {
        if(!cacheFiles.contains(path)) return 0;
        cacheFiles.at(path)->readOnly=true;
        return 1;
    }
    if(sig=="java/io/File.delete()Z") {
        if(!path.starts_with(cache+"/")) return 0;
        if(cacheFiles.erase(path)) return 1;
        auto child=path+"/";
        for(auto& kv:cacheFiles) if(kv.first.starts_with(child)) return 0;
        for(auto& key:cacheDirs) if(key.starts_with(child)) return 0;
        return cacheDirs.erase(path);
    }
    if(sig=="java/io/File.isDirectory()Z") return dir;
    if(sig=="java/io/File.getAbsolutePath()Ljava/lang/String;" || sig=="java/io/File.getPath()Ljava/lang/String;")
        return newRef({"java/lang/String",path});
    if(sig=="java/io/File.getCanonicalFile()Ljava/io/File;") return newRef({"java/io/File",path});
    if(sig=="java/io/File.getParentFile()Ljava/io/File;") {
        if(path=="/") return 0;
        return newRef({"java/io/File",path.substr(0,std::max<size_t>(1,path.rfind('/')))});
    }
    if(sig=="java/io/File.equals(Ljava/lang/Object;)Z")
        return args.at(1) && object(args.at(1)).kind=="java/io/File" && path==object(args.at(1)).value;
    if(sig=="java/io/FileInputStream.<init>(Ljava/io/File;)V" && (apk || lib || expansion)) {
        auto data=expansion?expansions.at(path):apk?assets->raw():nativeBytes(path.substr(native.size()+1));
        std::cout<<"VFS read installed "<<path.substr(path.rfind('/')+1)<<" bytes="<<data.size()<<"\n";
        inputs[args.at(0)]={data,0,0};
        return 0;
    }
    if(sig=="java/io/FileInputStream.<init>(Ljava/io/File;)V" && cacheFiles.contains(path)) {
        self.value=cacheFiles.at(path)->bytes;
        inputs[id]={{reinterpret_cast<const u8*>(self.value.data()),self.value.size()},0,0};
        return 0;
    }
    throw Unsupported("guest file API "+sig);
}
u64 Android::zipCall(const string& sig,const Words& args) {
    const auto id=args.at(0);
    auto& self=object(id);
    auto param=[&](string_view kind)->const string& {
        auto& in=object(args.at(1));
        require(in.kind==kind,"unexpected stream argument");
        return in.value;
    };
    if(sig=="java/util/zip/ZipFile.<init>(Ljava/lang/String;)V") {
        require(param("java/lang/String")==object(apksource).value,"unexpected ZIP path");
        require(openZips.insert(id).second,"ZIP already open");
        std::cout<<"VFS ZipFile base.apk entries="<<assets->size()<<"\n";
        return 0;
    }
    if(sig.starts_with("java/util/zip/ZipFile.")) {
        require(openZips.contains(id),"closed ZipFile");
        if(sig=="java/util/zip/ZipFile.getEntry(Ljava/lang/String;)Ljava/util/zip/ZipEntry;") {
            const auto& name=param("java/lang/String");
            if(!assets->contains(name)) return 0;
            return newRef({"java/util/zip/ZipEntry",name});
        }
        if(sig=="java/util/zip/ZipFile.entries()Ljava/util/Enumeration;") {
            auto ref=newRef({"java/util/Enumeration",""});
            enumerations[ref]=0;
            return ref;
        }
        if(sig=="java/util/zip/ZipFile.getInputStream(Ljava/util/zip/ZipEntry;)Ljava/io/InputStream;") {
            const auto& name=param("java/util/zip/ZipEntry");
            const auto stream=newRef({"java/io/InputStream",""});
            if(assets->compressed(name)) {
                auto& bytes=object(stream).value;
                bytes=assets->deflated(name);
                inputs[stream]={{reinterpret_cast<const u8*>(bytes.data()),bytes.size()},0,id};
            } else {
                inputs[stream]={assets->stored(name),0,id};
            }
            ++streamCount;
            return stream;
        }
        if(sig=="java/util/zip/ZipFile.close()V") {
            std::erase_if(inputs,[&](const auto& entry){return entry.second.zip==id;});
            openZips.erase(id);
            return 0;
        }
    }
    if(sig=="java/util/Enumeration.hasMoreElements()Z") return enumerations.at(id)<assets->paths().size();
    if(sig=="java/util/Enumeration.nextElement()Ljava/lang/Object;")
        return newRef({"java/util/zip/ZipEntry",assets->paths().at(enumerations.at(id)++)});
    if(sig=="java/util/zip/ZipEntry.getName()Ljava/lang/String;") return newRef({"java/lang/String",self.value});
    if(sig=="java/util/zip/ZipEntry.isDirectory()Z") return self.value.ends_with("/");
    if(sig=="java/io/ByteArrayInputStream.<init>([B)V") {
        self.value=param("[B");
        inputs[id]={{reinterpret_cast<const u8*>(self.value.data()),self.value.size()},0,0};
        return 0;
    }
    if(sig=="java/util/zip/InflaterInputStream.<init>(Ljava/io/InputStream;)V") {
        auto& source=inputs.at(args.at(1));
        auto input=source.data.subspan(source.position);
        require(!input.empty() && input.size()<=64ull<<20,"invalid inflater input");
        z_stream z{};
        z.next_in=const_cast<u8*>(input.data());
        z.avail_in=static_cast<uInt>(input.size());
        require(inflateInit(&z)==Z_OK,"inflater init");
        struct End {z_stream* z;~End(){inflateEnd(z);}} guard{&z};
        int status=Z_OK;
        do {
            require(self.value.size()<64ull<<20,"inflater output bound");
            const auto offset=self.value.size();
            self.value.resize(offset+65536);
            z.next_out=reinterpret_cast<u8*>(self.value.data()+offset);
            z.avail_out=65536;
            status=inflate(&z,Z_NO_FLUSH);
            self.value.resize(z.total_out);
        } while(status==Z_OK);
        require(status==Z_STREAM_END,"inflater failed");
        source.position+=z.total_in;
        inputs[id]={{reinterpret_cast<const u8*>(self.value.data()),self.value.size()},0,0};
        std::cout<<"VFS inflate in memory input="<<z.total_in<<" output="<<z.total_out<<"\n";
        return 0;
    }
    if(sig=="java/io/InputStream.read([B)I") {
        auto& dst=object(args.at(1));
        auto& input=inputs.at(id);
        if(input.parcel) input.position=descriptors.at(parcels.at(input.parcel))->position;
        require(dst.kind=="[B","expected stream destination byte array");
        if(dst.value.empty()) return 0;
        auto n=std::min(dst.value.size(),input.data.size()-input.position);
        if(!n) return u32(-1);
        std::memcpy(dst.value.data(),input.data.data()+input.position,n);
        input.position+=n;
        if(input.parcel) descriptors.at(parcels.at(input.parcel))->position=input.position;
        if(input.zip) streamBytes+=n;
        return n;
    }
    if(sig=="java/io/InputStream.close()V") {
        if(self.kind!="java/io/ByteArrayInputStream") {
            if(auto it=inputs.find(id);it!=inputs.end() && it->second.parcel)
                descriptorCall("android/os/ParcelFileDescriptor.close()V",{it->second.parcel});
            inputs.erase(id);
            string{}.swap(self.value);
        }
        return 0;
    }
    if(sig=="java/io/ByteArrayOutputStream.<init>()V") {self.value.clear();return 0;}
    if(sig=="java/io/ByteArrayOutputStream.write([BII)V") {
        auto& in=param("[B");
        const auto off=args.at(2),n=args.at(3);
        require(off<=in.size() && n<=in.size()-off && self.value.size()+n<=32ull<<20,"stream write bounds");
        self.value.append(in,off,n);
        return 0;
    }
    if(sig=="java/io/ByteArrayOutputStream.toByteArray()[B") return newRef({"[B",self.value});
    if(sig=="java/io/ByteArrayOutputStream.size()I") return self.value.size();
    if(sig=="java/io/ByteArrayOutputStream.close()V") return 0;
    if(sig=="java/io/ByteArrayOutputStream.toString(Ljava/lang/String;)Ljava/lang/String;") {
        require(param("java/lang/String")=="UTF-8","unsupported stream encoding");
        return newRef({"java/lang/String",self.value});
    }
    if(sig=="java/util/HashSet.<init>()V") {sets.try_emplace(id);return 0;}
    if(sig=="java/util/HashSet.add(Ljava/lang/Object;)Z" || sig=="java/util/Set.add(Ljava/lang/Object;)Z")
        return sets.at(id).insert(param("java/lang/String")).second;
    if(sig=="java/util/HashSet.contains(Ljava/lang/Object;)Z")
        return sets.at(id).contains(param("java/lang/String"));
    throw Unsupported("Android stream API "+sig);
}
}

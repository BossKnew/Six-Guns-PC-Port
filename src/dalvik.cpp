#include "android.hpp"
#include "platform.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <regex>
#include <bit>
#include <cmath>

namespace sg {
namespace {
u64 intOp(unsigned op,u64 x,u64 y,bool wide) {
    const auto mask=wide?63u:31u;
    const auto amount=unsigned(y)&mask;
    switch(op) {
    case 0: return x+y;
    case 1: return x-y;
    case 2: return x*y;
    case 3:case 4:{
        const auto a=wide?std::int64_t(x):std::int64_t(std::int32_t(x));
        const auto b=wide?std::int64_t(y):std::int64_t(std::int32_t(y));
        require(b!=0,"Dalvik integer division by zero");
        if(a==INT64_MIN && b==-1) return op==3?x:0;
        return u64(op==3?a/b:a%b);
    }
    case 5: return x&y;
    case 6: return x|y;
    case 7: return x^y;
    case 8: return x<<amount;
    case 9: return wide?u64(std::int64_t(x)>>amount):u32(std::int32_t(x)>>amount);
    case 10:return x>>amount;
    default:throw Unsupported(format("Dalvik integer operation {}",op));
    }
}
}
// Interpret the authenticated, in-memory DEX using bounded, checked virtual registers.
// Java references use opaque small guest handles. Wide values occupy two DEX words.
u64 Android::executeDex(const DexMethod& method,const Words& input,unsigned depth) {
    const auto* source=dexFor(string_view(method.key).substr(0,method.key.find('.')));
    require(source && method.code && depth<32,"invalid DEX invocation");
    const auto raw=source->raw();
    const u64 code=method.code;
    const auto regs=read<u16>(raw,code),ins=read<u16>(raw,code+2);
    require(regs>=ins && ins==input.size() && regs<=4096,"invalid DEX frame");
    const u64 units=read<u32>(raw,code+12);
    const auto stream=slice(raw,code+16,units*2);
    Words v(regs);
    std::copy(input.begin(),input.end(),v.end()-ins);
    u64 result=0;
    std::int64_t pc=0;
    auto wide=[&](unsigned i){return v.at(i)|(v.at(i+1)<<32);};
    auto putWide=[&](unsigned i,u64 value){v.at(i)=u32(value);v.at(i+1)=u32(value>>32);};
    auto word=[&](unsigned offset){return read<u16>(stream,2ull*(pc+offset));};
    auto i32=[&](unsigned offset){return read<std::int32_t>(stream,2ull*(pc+offset));};
    if(++dexCalls[method.key]==1) std::cout<<format("DALVIK enter {} units={}\n",method.key,units);
    while(pc>=0 && u64(pc)<units) {
        if(!dexBudget) throw Unsupported("DEX instruction limit");
        --dexBudget;
        const unsigned op=word(0)&255,aa=word(0)>>8,a=aa&15,b=aa>>4;
        if(op>=1 && op<=9) {
            const auto form=(op-1)%3;
            const auto dst=form==0?a:form==1?aa:word(1),src=form==0?b:form==1?word(1):word(2);
            if(op>=4 && op<=6) putWide(dst,wide(src)); else v.at(dst)=v.at(src);
            pc+=1+form;continue;
        }
        if((op>=0x6e && op<=0x72) || (op>=0x74 && op<=0x78)) {
            Words args;
            const auto list=word(2);
            if(op>=0x74) {
                for(unsigned k=0;k<aa;++k) args.push_back(v.at(list+k));
            } else {
                require(b<=5,"bad DEX invoke arguments");
                for(unsigned k=0;k<b;++k) args.push_back(v.at(k==4?a:((list>>(4*k))&15)));
            }
            const auto sig=source->signature(word(1));
            try {
                result=invokeDex(sig,args,depth+1);
            } catch(const Unsupported&) {
                std::cout<<format("DEX_BLOCK {} +{} -> {}\n",method.key,pc,sig);
                throw;
            }
            pc+=3;continue;
        }
        if(op>=0x32 && op<=0x3d) {
            const auto x=std::int32_t(v.at(op<0x38?a:aa)),y=op<0x38?std::int32_t(v.at(b)):0;
            const bool yes[]={x==y,x!=y,x<y,x>=y,x>y,x<=y};
            pc+=yes[(op-0x32)%6]?std::int16_t(word(1)):2;continue;
        }
        if((op>=0x90 && op<=0xa5) || (op>=0xb0 && op<=0xc5)) {
            const bool two=op>=0xb0;
            const unsigned off=op-(two?0xb0:0x90),k=off%11;
            const unsigned to=two?a:aa,x=two?a:word(1)&255,y=two?b:word(1)>>8;
            if(off>=11) putWide(to,intOp(k,wide(x),k>=8?v.at(y):wide(y),true));
            else v.at(to)=u32(intOp(k,v.at(x),v.at(y),false));
            pc+=two?1:2;continue;
        }
        if(op>=0xd0 && op<=0xe2) {
            const bool small=op>=0xd8;
            const unsigned k=op-(small?0xd8:0xd0),to=small?aa:a,from=small?word(1)&255:b;
            const u32 value=small?u32(std::int8_t(word(1)>>8)):u32(std::int16_t(word(1)));
            v.at(to)=k==1?value-u32(v.at(from)):u32(intOp(k,v.at(from),value,false));
            pc+=2;continue;
        }
        switch(op) {
        case 0x00: require(aa==0,"DEX data reached");++pc;break;
        case 0x0a:case 0x0c:v.at(aa)=u32(result);++pc;break;
        case 0x0b:putWide(aa,result);++pc;break;
        case 0x0e:return 0;
        case 0x0f:case 0x11:return v.at(aa);
        case 0x10:return wide(aa);
        case 0x12:v.at(a)=u32(b<8?int(b):int(b)-16);++pc;break;
        case 0x13:v.at(aa)=u32(std::int16_t(word(1)));pc+=2;break;
        case 0x14:v.at(aa)=u32(i32(1));pc+=3;break;
        case 0x15:v.at(aa)=u32(word(1))<<16;pc+=2;break;
        case 0x16:putWide(aa,u64(std::int16_t(word(1))));pc+=2;break;
        case 0x17:putWide(aa,u64(i32(1)));pc+=3;break;
        case 0x18:putWide(aa,read<u64>(stream,2ull*(pc+1)));pc+=5;break;
        case 0x19:putWide(aa,u64(word(1))<<48);pc+=2;break;
        case 0x1a:{
            const auto literal=source->text(word(1));
            v.at(aa)=screen.game && literal.empty()?dexStatics.at("java/lang/String.EMPTY"):
                newRef({"java/lang/String",string(literal)});
            pc+=2;break;
        }
        case 0x1c:{
            const auto cls=source->type(word(1));
            v.at(aa)=newRef({"java/lang/Class",string(cls.substr(1,cls.size()-2)),"apk"});
            pc+=2;break;
        }
        case 0x1d:case 0x1e:{
            // Single guest thread. Track monitor recursion and reject an unbalanced exit.
            auto id=v.at(aa);
            object(id);
            auto& count=screen.monitors[id];
            if(op==0x1d) ++count;
            else {require(count>0,"unowned guest monitor");if(!--count) screen.monitors.erase(id);}
            ++pc;break;
        }
        case 0x1f:{
            auto cls=source->type(word(1));
            if(auto id=v.at(aa);id && cls!="Ljava/lang/Object;" && cls!=object(id).kind &&
               !(cls=="Landroid/content/Context;" && (id==screen.game || id==application)) &&
               cls!="L"+object(id).kind+";") throw Unsupported("check-cast "+string(cls));
            pc+=2;break;
        }
        case 0x21:{
            if(auto it=arrays.find(v.at(b));it!=arrays.end()){v.at(a)=it->second.size();++pc;break;}
            auto& obj=object(v.at(b));require(obj.kind=="[B","array-length type");
            v.at(a)=obj.value.size();++pc;break;
        }
        case 0x22:{
            const auto cls=source->type(word(1));
            v.at(aa)=newRef({string(cls.substr(1,cls.size()-2)),""});pc+=2;break;
        }
        case 0x23:{
            const auto cls=source->type(word(1));
            if(cls.starts_with("[L") || cls.starts_with("[[") || cls=="[I" || cls=="[Z") {
                require(v.at(b)<=65536,"object array length");
                const auto dest=newRef({string(cls),""});
                arrays.emplace(dest,Words(v.at(b)));
                v.at(a)=dest;pc+=2;break;
            }
            if(cls!="[B") throw Unsupported("new-array "+string(cls));
            require(v.at(b)<=16ull<<20,"DEX array length");
            v.at(a)=newRef({"[B",string(v.at(b),'\0')});pc+=2;break;
        }
        case 0x24:case 0x25:{
            auto cls=source->type(word(1));
            require(cls.starts_with("[L"),"filled-new-array expects reference type");
            result=newRef({string(cls),""});
            const auto list=word(2);
            auto& out=arrays[result];
            if(op==0x25) {
                for(unsigned k=0;k<aa;++k) out.push_back(v.at(list+k));
            } else {
                require(b<=5,"filled-new-array count");
                for(unsigned k=0;k<b;++k) out.push_back(v.at(k==4?a:((list>>(4*k))&15)));
            }
            pc+=3;break;
        }
        case 0x26:{
            auto& dest=object(v.at(aa));
            const auto table=pc+i32(1);
            require(table>=0 && u64(table)<units && read<u16>(stream,2*table)==0x300,"bad array payload");
            require(dest.kind=="[B" && read<u16>(stream,2*table+2)==1,"expected byte-array payload");
            auto n=read<u32>(stream,2*table+4);
            require(n<=dest.value.size(),"array payload overflow");
            auto data=slice(stream,2*table+8,n);
            if(n) std::memcpy(dest.value.data(),data.data(),n);
            pc+=3;break;
        }
        case 0x28:pc+=std::int8_t(aa);break;
        case 0x29:pc+=std::int16_t(word(1));break;
        case 0x2a:pc+=i32(1);break;
        case 0x2b:{
            auto table=pc+i32(1);
            require(table>=0 && u64(table)<units && read<u16>(stream,2*table)==0x100,"bad packed-switch");
            auto n=read<u16>(stream,2*table+2);
            auto k=std::int64_t(std::int32_t(v.at(aa)))-read<std::int32_t>(stream,2*table+4);
            pc+=k>=0 && k<n?read<std::int32_t>(stream,2*table+8+4*k):3;
            break;
        }
        case 0x2d:case 0x2e:{
            const auto x=std::bit_cast<float>(u32(v.at(word(1)&255)));
            const auto y=std::bit_cast<float>(u32(v.at(word(1)>>8)));
            v.at(aa)=std::isunordered(x,y)?u32(op==0x2d?-1:1):u32((x>y)-(x<y));
            pc+=2;break;
        }
        case 0x31:{
            const auto x=std::int64_t(wide(word(1)&255)),y=std::int64_t(wide(word(1)>>8));
            v.at(aa)=u32((x>y)-(x<y));pc+=2;break;
        }
        case 0x81:putWide(a,u64(std::int32_t(v.at(b))));++pc;break;
        case 0x82:v.at(a)=std::bit_cast<u32>(float(std::int32_t(v.at(b))));++pc;break;
        case 0x85:v.at(a)=std::bit_cast<u32>(float(std::int64_t(wide(b))));++pc;break;
        case 0xc9:v.at(a)=std::bit_cast<u32>(std::bit_cast<float>(u32(v.at(a)))/
                                           std::bit_cast<float>(u32(v.at(b))));++pc;break;
        case 0x84:v.at(a)=u32(wide(b));++pc;break;
        case 0x8d:v.at(a)=u32(std::int8_t(v.at(b)));++pc;break;
        case 0x8e:v.at(a)=u16(v.at(b));++pc;break;
        case 0x8f:v.at(a)=u32(std::int16_t(v.at(b)));++pc;break;
        case 0x44:case 0x46:case 0x47:case 0x4b:case 0x4d:case 0x4e:{
            const auto id=v.at(word(1)&255);
            const auto& kind=object(id).kind;
            auto type=op>=0x4b?op-7:op;
            require(type==0x44?kind=="[I":type==0x47?kind=="[Z":kind.starts_with("[L") || kind.starts_with("[["),"array opcode type");
            auto& item=arrays.at(id).at(v.at(word(1)>>8));
            if(op<0x4b) v.at(aa)=item;else item=v.at(aa);
            pc+=2;break;
        }
        case 0x48:case 0x4f:{
            auto& array=object(v.at(word(1)&255));
            require(array.kind=="[B","byte array type");
            auto& item=array.value.at(v.at(word(1)>>8));
            if(op==0x48) v.at(aa)=u32(std::int8_t(item));else item=char(v.at(aa));
            pc+=2;break;
        }
        case 0x59:case 0x5a:case 0x5b:case 0x5c:case 0x5d:case 0x5e:case 0x5f:{
            auto key=source->field(word(1));
            auto id=v.at(b);
            require(key.starts_with(object(id).kind+"."),"incompatible field receiver");
            instanceFields[id][key]=op==0x5a?wide(a):v.at(a);
            pc+=2;break;
        }
        case 0x52:case 0x53:case 0x54:case 0x55:case 0x56:case 0x57:case 0x58:{
            auto key=source->field(word(1));
            if(v.at(b)!=appInfo) {
                if(!key.starts_with(object(v.at(b)).kind+".")) throw Unsupported("iget "+key);
                auto x=instanceFields[v.at(b)][key];
                if(op==0x53) putWide(a,x);else v.at(a)=x;
                pc+=2;break;
            }
            if(key=="android/content/pm/ApplicationInfo.sourceDir" ||
               key=="android/content/pm/ApplicationInfo.publicSourceDir") v.at(a)=apksource;
            else if(key=="android/content/pm/ApplicationInfo.nativeLibraryDir") v.at(a)=nativeDir;
            else if(key=="android/content/pm/ApplicationInfo.targetSdkVersion") v.at(a)=30;
            else throw Unsupported("ApplicationInfo "+key);
            pc+=2;break;
        }
        case 0x60:case 0x61:case 0x62:case 0x63:{
            auto key=source->field(word(1));
            if(key=="java/nio/ByteOrder.LITTLE_ENDIAN" && !dexStatics.contains(key))
                dexStatics[key]=newRef({"java/nio/ByteOrder","little"},true);
            if((key=="java/nio/charset/StandardCharsets.US_ASCII" || key=="java/nio/charset/StandardCharsets.UTF_8")
               && !dexStatics.contains(key))
                dexStatics[key]=newRef({"java/nio/charset/Charset",key},true);
            if((key=="java/util/Locale.US" || key=="java/util/Locale.ROOT") && !dexStatics.contains(key))
                dexStatics[key]=newRef({"java/util/Locale",key},true);
            if(!dexStatics.contains(key)) throw Unsupported("sget "+key);
            if(op==0x61) putWide(aa,dexStatics.at(key));else v.at(aa)=dexStatics.at(key);
            pc+=2;break;
        }
        case 0x67:case 0x68:case 0x69:case 0x6a:
            dexStatics[source->field(word(1))]=op==0x68?wide(aa):v.at(aa);pc+=2;break;
        default:throw Unsupported(format("DEX opcode {:#04x} at {} +{} units",op,method.key,pc));
        }
    }
    throw std::runtime_error("DEX fell through");
}

u64 Android::invokeDex(const string& sig,const Words& args,unsigned depth) {
    if(screen.game) if(auto answer=displayApi(sig,args)) return *answer;
    if(screen.game) if(auto answer=activityApi(sig,args)) return *answer;
    auto pair=[&](unsigned i){return args.at(i)|(args.at(i+1)<<32);};
    if(sig=="java/lang/Math.min(JJ)J") return u64(std::min(std::int64_t(pair(0)),std::int64_t(pair(2))));
    if(sig=="java/lang/Math.min(II)I") return u32(std::min(std::int32_t(args.at(0)),std::int32_t(args.at(1))));
    if(sig=="java/lang/Integer.reverseBytes(I)I") return _byteswap_ulong(u32(args.at(0)));
    if(sig=="java/lang/Long.reverseBytes(J)J") return _byteswap_uint64(pair(0));
    if(sig.starts_with("java/nio/ByteBuffer.")) return nio(sig,args);
    if(sig.starts_with("android/os/ParcelFileDescriptor") || sig.starts_with("android/system/Os.lseek("))
        return descriptorCall(sig,args);
    if(sig.starts_with("java/io/File") || sig.starts_with("android/system/Os.rename(") ||
       sig=="android/app/Application.getCodeCacheDir()Ljava/io/File;")
        return fileCall(sig,args);
    if(sig.starts_with("org/json/JSONObject.") || sig.starts_with("java/util/Iterator.")) return jsonCall(sig,args);
    if(sig.starts_with("java/util/zip/") || sig.starts_with("java/util/Enumeration.") ||
       sig.starts_with("java/io/InputStream.") || sig.starts_with("java/io/ByteArray") ||
       sig.starts_with("java/util/HashSet.") || sig.starts_with("java/util/Set.")) return zipCall(sig,args);
    auto obj=[&](unsigned i)->Object& {return object(args.at(i));};
    if(sig=="java/lang/Object.<init>()V") {object(args.at(0));return 0;}
    if(sig=="java/util/ArrayList.<init>()V") {arrays[args.at(0)].clear();return 0;}
    if(sig=="android/util/Log.i(Ljava/lang/String;Ljava/lang/String;)I" ||
       sig=="android/util/Log.w(Ljava/lang/String;Ljava/lang/String;)I") {
        auto bytes=obj(0).value.size()+obj(1).value.size()+3;
        std::cout<<"ANDROID_LOG "<<sig.substr(17,1)<<" bytes="<<bytes<<" content=omitted\n";
        return bytes;
    }
    if(sig=="android/app/Application.registerActivityLifecycleCallbacks(Landroid/app/Application$ActivityLifecycleCallbacks;)V" ||
       sig=="android/app/Application.registerComponentCallbacks(Landroid/content/ComponentCallbacks;)V") {
        require(refs.at(args.at(0))==refs.at(application),"unexpected callback owner");
        auto& list=sig.find("registerComponent")!=string::npos?componentCallbacks:activityCallbacks;
        list.push_back(refs.at(args.at(1)));
        std::cout<<"LIFECYCLE registered "<<obj(1).kind<<" "<<sig<<"\n";
        return 0;
    }
    if(sig=="android/util/Base64.decode(Ljava/lang/String;I)[B") {
        const auto& encoded=obj(0).value;
        require((args.at(1)&~3ull)==0 && !encoded.empty() && encoded.size()<=16ull<<20,"unsupported base64 input");
        DWORD n=DWORD(encoded.size());
        string output(n,'\0');
        require(CryptStringToBinaryA(encoded.data(),n,CRYPT_STRING_BASE64|CRYPT_STRING_STRICT,
                reinterpret_cast<BYTE*>(output.data()),&n,nullptr,nullptr)!=0,"invalid base64 data");
        output.resize(n);
        return newRef({"[B",std::move(output)});
    }
    if(sig=="java/lang/Integer.valueOf(I)Ljava/lang/Integer;")
        return newRef({"java/lang/Integer",std::to_string(std::int32_t(args.at(0)))});
    if(sig=="java/lang/String.format(Ljava/util/Locale;Ljava/lang/String;[Ljava/lang/Object;)Ljava/lang/String;") {
        const auto& fmt=obj(1).value;
        auto& items=arrays.at(args.at(2));
        if(items.size()!=1 || (fmt!="%02x" && fmt!="%02X") || object(items[0]).kind!="java/lang/Integer")
            throw Unsupported("unsupported String.format");
        auto n=u32(std::stoi(object(items[0]).value));
        return newRef({"java/lang/String",fmt=="%02x"?format("{:02x}",n):format("{:02X}",n)});
    }
    if(sig=="java/util/Arrays.equals([B[B)Z") {
        if(!args.at(0) || !args.at(1)) return args[0]==args[1];
        return obj(0).value==obj(1).value;
    }
    if(sig=="java/lang/String.getBytes(Ljava/nio/charset/Charset;)[B" ||
       sig=="java/lang/String.<init>([BLjava/nio/charset/Charset;)V") {
        bool ctor=args.size()==3;
        const auto& cs=obj(ctor?2:1);
        const auto& value=obj(ctor?1:0).value;
        require(cs.kind=="java/nio/charset/Charset" && (cs.value.ends_with("UTF_8") ||
            std::ranges::all_of(value,[](unsigned char c){return c<128;})),"unsupported charset");
        if(ctor) {obj(0).value=value;return 0;}
        return newRef({"[B",value});
    }
    if(sig=="java/lang/StringBuilder.<init>()V") {obj(0).value.clear();return 0;}
    if(sig=="java/lang/StringBuilder.append(Ljava/lang/String;)Ljava/lang/StringBuilder;") {
        obj(0).value+=args.at(1)?obj(1).value:"null";return args[0];
    }
    if(sig=="java/lang/StringBuilder.append(I)Ljava/lang/StringBuilder;") {
        obj(0).value+=std::to_string(std::int32_t(args.at(1)));return args[0];
    }
    if(sig=="java/lang/StringBuilder.append(J)Ljava/lang/StringBuilder;") {
        obj(0).value+=std::to_string(std::int64_t(pair(1)));return args[0];
    }
    if(sig=="java/lang/StringBuilder.append(Z)Ljava/lang/StringBuilder;") {
        obj(0).value+=args.at(1)?"true":"false";return args[0];
    }
    if(sig=="java/lang/StringBuilder.toString()Ljava/lang/String;")
        return newRef({"java/lang/String",obj(0).value});
    if(sig=="java/security/MessageDigest.getInstance(Ljava/lang/String;)Ljava/security/MessageDigest;") {
        require(obj(0).value=="SHA-256","unsupported MessageDigest");
        return newRef({"java/security/MessageDigest",""});
    }
    if(sig=="java/security/MessageDigest.update([BII)V") {
        require(args[2]<=obj(1).value.size() && args[3]<=obj(1).value.size()-args[2],"MessageDigest range");
        require(obj(0).value.size()+args[3]<=64ull<<20,"digest buffering limit");
        obj(0).value.append(obj(1).value,args[2],args[3]);
        return 0;
    }
    if(sig=="java/security/MessageDigest.digest([B)[B" || sig=="java/security/MessageDigest.digest()[B") {
        auto& data=obj(0).value;
        if(args.size()>1) data+=obj(1).value;
        string result(32,'\0');
        require(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,reinterpret_cast<PUCHAR>(data.data()),
            ULONG(data.size()),reinterpret_cast<PUCHAR>(result.data()),32)==0,"SHA-256 calculation");
        data.clear();
        return newRef({"[B",std::move(result)});
    }
    if(sig.starts_with("java/security/KeyFactory.") || sig.starts_with("java/security/spec/") ||
       sig.starts_with("java/security/Signature.") || sig.starts_with("javax/crypto/")) {
        const bool factory=sig.find(".getInstance(")!=string::npos;
        return security(sig,factory?0:args.at(0),[&](unsigned i){return args.at(i+(factory?0:1));});
    }
    if(sig.starts_with("java/io/RandomAccessFile.")) {
        const auto id=args.at(0);
        if(sig=="java/io/RandomAccessFile.<init>(Ljava/lang/String;Ljava/lang/String;)V") {
            const auto& path=object(args.at(1)).value;
            require(path==object(apksource).value && object(args.at(2)).value=="r","APK read-only path required");
            filePosition.emplace(id,0);
            std::cout<<"VFS open base.apk read-only\n";
            return 0;
        }
        auto& pos=filePosition.at(id);
        const auto bytes=assets->raw();
        if(sig=="java/io/RandomAccessFile.length()J") return bytes.size();
        if(sig=="java/io/RandomAccessFile.readInt()I") {
            auto x=read<u32>(bytes,pos);pos+=4;return _byteswap_ulong(x);
        }
        if(sig=="java/io/RandomAccessFile.readLong()J") {
            auto x=read<u64>(bytes,pos);pos+=8;return _byteswap_uint64(x);
        }
        if(sig=="java/io/RandomAccessFile.getFilePointer()J") return pos;
        if(sig=="java/io/RandomAccessFile.close()V") {filePosition.erase(id);return 0;}
        if(sig=="java/io/RandomAccessFile.seek(J)V") {
            const u64 dest=args.at(1)|(args.at(2)<<32);
            require(dest<=bytes.size(),"out of bounds APK seek");pos=dest;return 0;
        }
        if(sig=="java/io/RandomAccessFile.readFully([B)V" || sig=="java/io/RandomAccessFile.readFully([BII)V") {
            auto& out=object(args.at(1));
            const auto off=args.size()==2?0:args.at(2),n=args.size()==2?out.value.size():args.at(3);
            require(out.kind=="[B" && off<=out.value.size() && n<=out.value.size()-off,"readFully bounds");
            std::memcpy(out.value.data()+off,slice(bytes,pos,n).data(),n);
            pos+=n;return 0;
        }
    }
    if(sig=="android/app/Application.getApplicationInfo()Landroid/content/pm/ApplicationInfo;" ||
       sig=="android/content/Context.getApplicationInfo()Landroid/content/pm/ApplicationInfo;")
        return appInfo;
    if(sig=="android/app/Application.getPackageCodePath()Ljava/lang/String;") return apksource;
    if(sig=="java/lang/String.isEmpty()Z") return object(args.at(0)).value.empty();
    if(sig=="java/lang/String.trim()Ljava/lang/String;") {
        string_view s=obj(0).value;
        while(!s.empty() && u8(s.front())<=32) s.remove_prefix(1);
        while(!s.empty() && u8(s.back())<=32) s.remove_suffix(1);
        return newRef({"java/lang/String",string(s)});
    }
    if(sig=="java/lang/String.matches(Ljava/lang/String;)Z") {
        auto& pattern=obj(1).value;
        auto& data=obj(0).value;
        if(pattern.size()>256 || data.size()>512 || pattern.find_first_not_of(
           "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789^$[]{}()|?.,\\/:_+*=-")!=string::npos)
            throw Unsupported(format("unsupported String.matches syntax {}:{}",pattern.size(),data.size()));
        static thread_local std::map<string,std::regex> expressions;
        const bool insensitive=pattern.starts_with("(?i)");
        const auto flags=insensitive?std::regex::ECMAScript|std::regex::icase:std::regex::ECMAScript;
        auto it=expressions.try_emplace(pattern,pattern.c_str()+(insensitive?4:0),flags).first;
        return std::regex_match(data,it->second);
    }
    if(sig=="java/lang/String.charAt(I)C") {
        const auto& s=obj(0).value;
        require(std::ranges::all_of(s,[](unsigned char c){return c<128;}),"charAt requires UTF-16");
        return u8(s.at(args.at(1)));
    }
    if(sig=="java/lang/String.startsWith(Ljava/lang/String;)Z")
        return object(args.at(0)).value.starts_with(object(args.at(1)).value);
    if(sig=="java/lang/String.endsWith(Ljava/lang/String;)Z")
        return object(args.at(0)).value.ends_with(object(args.at(1)).value);
    if(sig=="android/os/SystemClock.elapsedRealtime()J") return elapsedRealtimeMs();
    if(sig=="android/os/SystemClock.uptimeMillis()J") {
        ULONGLONG ticks=0;
        require(QueryUnbiasedInterruptTime(&ticks)!=0,"uptimeMillis");
        return ticks/10000;
    }
    if(sig=="android/os/Looper.getMainLooper()Landroid/os/Looper;") {
        if(!mainLooper) mainLooper=newRef({"android/os/Looper","main"},true);
        return mainLooper;
    }
    if(sig=="android/os/Handler.<init>()V" && running==mainId) {
        const auto looper=invokeDex("android/os/Looper.getMainLooper()Landroid/os/Looper;",{},depth+1);
        return invokeDex("android/os/Handler.<init>(Landroid/os/Looper;)V",{args.at(0),looper},depth+1);
    }
    if(sig=="android/os/Handler.<init>(Landroid/os/Looper;)V") {
        auto& handler=object(args.at(0));
        require(handler.kind=="android/os/Handler" && mainLooper && args.at(1)==mainLooper,"bad looper");
        handler.value="main";
        return 0;
    }
    if(sig=="android/app/Application.getPackageName()Ljava/lang/String;" ||
       sig=="android/content/Context.getPackageName()Ljava/lang/String;") {
        require(refs.at(args.at(0))==refs.at(application),"unexpected application");
        return newRef({"java/lang/String",object(application).value});
    }
    if(sig=="java/lang/String.length()I") {
        const auto& s=object(args.at(0)).value;
        require(std::ranges::all_of(s,[](unsigned char c){return c<128;}),"String.length UTF-16 needed");
        return s.size();
    }
    if(sig=="java/lang/String.equals(Ljava/lang/Object;)Z") {
        if(!args.at(1)) return 0;
        auto& other=object(args.at(1));
        return other.kind=="java/lang/String" && object(args.at(0)).value==other.value;
    }
    const auto cls=sig.substr(0,sig.find('.'));
    if(auto source=dexFor(cls)) {
        for(const auto& method:source->declared(cls)) {
            if(method.key!=sig) continue;
            if(method.flags&0x100) {
                if(cls.starts_with(gameRoot)) return nativeMethod(method,args);
                if(!registered.contains(sig)) throw Unsupported("unbound DEX native: "+sig);
                require(args.empty() && (method.flags&8),"unsupported native signature");
                const auto type=newRef({"java/lang/Class",cls,"runtime"});
                std::cout<<"CALLBACK "<<sig<<"\n";
                return cpu.call(registered.at(sig),{env,type});
            }
            auto result=executeDex(method,args,depth);
            return result;
        }
    }
    throw Unsupported("Android API "+sig);
}
u64 Android::nio(const string& sig,const Words& args) {
    const auto id=args.at(0);
    auto& obj=object(id);
    auto view=[&](string backing){
        auto dest=newRef({"java/nio/ByteBuffer",std::move(backing)});
        byteViews.emplace(dest,ByteView{0,object(dest).value.size(),false});
        return dest;
    };
    if(sig=="java/nio/ByteBuffer.wrap([B)Ljava/nio/ByteBuffer;") {
        require(obj.kind=="[B","wrap byte array");
        return view(obj.value);
    }
    auto& state=byteViews.at(id);
    auto& pos=state.position;
    auto& end=state.limit;
    auto remaining=end-pos;
    if(sig=="java/nio/ByteBuffer.hasRemaining()Z") return remaining!=0;
    if(sig=="java/nio/ByteBuffer.remaining()I") return remaining;
    if(sig=="java/nio/ByteBuffer.position()I") return pos;
    if(sig=="java/nio/ByteBuffer.limit(I)Ljava/nio/Buffer;") {
        require(args.at(1)<=obj.value.size(),"bad ByteBuffer limit");
        end=args.at(1);pos=std::min(pos,end);return id;
    }
    if(sig=="java/nio/ByteBuffer.position(I)Ljava/nio/Buffer;") {
        require(args.at(1)<=end,"bad ByteBuffer position");
        pos=args.at(1);return id;
    }
    if(sig=="java/nio/ByteBuffer.order(Ljava/nio/ByteOrder;)Ljava/nio/ByteBuffer;") {
        state.little=object(args.at(1)).value=="little";return id;
    }
    if(sig=="java/nio/ByteBuffer.slice()Ljava/nio/ByteBuffer;") return view(obj.value.substr(pos,remaining));
    Bytes data{reinterpret_cast<const u8*>(obj.value.data()),end};
    if(sig=="java/nio/ByteBuffer.getInt()I" || sig=="java/nio/ByteBuffer.getInt(I)I") {
        auto x=read<u32>(data,args.size()==2?args[1]:pos);
        if(args.size()==1) pos+=4;
        return state.little?x:_byteswap_ulong(x);
    }
    if(sig=="java/nio/ByteBuffer.getShort(I)S") {
        auto x=read<u16>(data,args.at(1));
        return u32(std::int16_t(state.little?x:_byteswap_ushort(x)));
    }
    if(sig=="java/nio/ByteBuffer.get([B)Ljava/nio/ByteBuffer;") {
        auto& dst=object(args.at(1));
        require(dst.kind=="[B" && dst.value.size()<=remaining,"short ByteBuffer");
        std::memcpy(dst.value.data(),data.data()+pos,dst.value.size());
        pos+=dst.value.size();return id;
    }
    throw Unsupported("NIO "+sig);
}
}

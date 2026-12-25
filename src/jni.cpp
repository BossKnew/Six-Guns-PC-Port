#include "android.hpp"
#include "platform.hpp"
#include "playback.hpp"
#include <windows.h>

namespace sg {
// JNI's ellipsis, va_list and jvalue[] forms. Only integer/pointer arguments here.
u64 Android::javaArg(unsigned form,u64 arg,unsigned index) {
    if(form==0) return cpu.arg(3+index);
    if(form==2) return cpu.load<u64>(arg+index*8);
    const auto grOff=cpu.load<std::int32_t>(arg+24);
    const auto delta=static_cast<std::int64_t>(grOff)+8ll*index;
    if(delta<0) return cpu.load<u64>(cpu.load<u64>(arg+8)+delta);
    return cpu.load<u64>(cpu.load<u64>(arg)+(grOff>=0?8ll*index:delta));
}
u64 Android::security(const string& name,u64 target,const std::function<u64(unsigned)>& arg) {
    auto value=[&](unsigned i,string_view kind)->const string& {
        const auto& v=object(arg(i));
        require(v.kind==kind,"unexpected argument class");
        return v.value;
    };
    if(name=="java/security/KeyFactory.getInstance(Ljava/lang/String;)Ljava/security/KeyFactory;") {
        require(value(0,"java/lang/String")=="RSA","unsupported key factory");
        return newRef({"java/security/KeyFactory","RSA"});
    }
    if(name=="java/security/spec/X509EncodedKeySpec.<init>([B)V") {
        object(target).value=value(0,"[B");
        return target;
    }
    if(name=="java/security/KeyFactory.generatePublic(Ljava/security/spec/KeySpec;)Ljava/security/PublicKey;")
        return newRef({"java/security/PublicKey",value(0,"java/security/spec/X509EncodedKeySpec")});
    if(name=="java/security/Signature.getInstance(Ljava/lang/String;)Ljava/security/Signature;") {
        require(value(0,"java/lang/String")=="SHA256withRSA","unsupported signature algorithm");
        return newRef({"java/security/Signature",""});
    }
    if(name=="javax/crypto/Cipher.getInstance(Ljava/lang/String;)Ljavax/crypto/Cipher;") {
        require(value(0,"java/lang/String")=="AES/GCM/NoPadding","unknown cipher");
        return newRef({"javax/crypto/Cipher",""});
    }
    auto& obj=object(target);
    if(name=="java/security/Signature.initVerify(Ljava/security/PublicKey;)V") {
        obj.value=value(0,"java/security/PublicKey");
        obj.aux.clear();
        return 0;
    }
    if(name=="java/security/Signature.update([B)V") {
        obj.aux+=value(0,"[B");
        return 0;
    }
    if(name=="java/security/Signature.verify([B)Z") {
        const auto& sig=value(0,"[B");
        const bool ok=verifyRsaSha256(obj.value,obj.aux,sig);
        std::cout<<format("VERIFY SHA256withRSA bytes={} valid={}\n",obj.aux.size(),ok);
        obj.aux.clear();
        return ok;
    }
    if(name=="javax/crypto/spec/SecretKeySpec.<init>([BLjava/lang/String;)V") {
        require(value(1,"java/lang/String")=="AES","unknown algorithm");
        obj.value=value(0,"[B");return target;
    }
    if(name=="javax/crypto/spec/GCMParameterSpec.<init>(I[B)V") {
        require(u32(arg(0))==128,"unsupported tag size");
        obj.value=value(1,"[B");return target;
    }
    if(name=="javax/crypto/Cipher.init(ILjava/security/Key;Ljava/security/spec/AlgorithmParameterSpec;)V") {
        require(u32(arg(0))==2,"only Cipher.DECRYPT_MODE implemented");
        obj.value=value(1,"javax/crypto/spec/SecretKeySpec");
        obj.aux=value(2,"javax/crypto/spec/GCMParameterSpec");
        obj.aad.clear();
        return 0;
    }
    if(name=="javax/crypto/Cipher.updateAAD([B)V") {
        obj.aad+=value(0,"[B");
        return 0;
    }
    if(name=="javax/crypto/Cipher.doFinal([B)[B") {
        auto output=gcmOpen(obj.value,obj.aux,value(0,"[B"),obj.aad);
        std::cout<<"VERIFY AES-GCM authenticated\n";
        return newRef({"[B",std::move(output)});
    }
    throw Unsupported("security API "+name);
}
u64 Android::javaCall(unsigned slot,u64 target,u64 method,u64 data) {
    auto& obj=object(target);
    const auto& name=methodNames.at(method);
    // The pinned Game.GetCurrentTime DEX body is 11 code units. Keep
    // the live pair of game clock origins and the same elapsedRealtime
    // source used by the interpreter. No wall-clock substitution.
    if(slot==133 && screen.game && name=="com/gameloft/android/ANMP/GloftSXHM/Game.GetCurrentTime()J"
       && !kernels.empty()) {
        static const bool verify=hostOption("SG_NATIVE")=="verify";
        auto& k=kernels["native.clock"];
        if(k.disabled) return invokeDex(name,{},0);
        static const auto start=string(gameRoot)+"Game.aW",epoch=string(gameRoot)+"Game.aX";
        const u64 origin=dexStatics.at(start),base=dexStatics.at(epoch);
        const u64 before=elapsedRealtimeMs();
        const u64 result=origin+(before-base);
        ++k.calls;
        if(verify || k.checks<64) {
            const u64 actual=invokeDex(name,{},0);
            // A real timer can tick during interpretation. Compare only
            // values inside the two timestamps bracketing the original.
            if(actual-result>elapsedRealtimeMs()-before) {
                k.disabled=true;
                std::cout<<"KERNEL_FALLBACK native.clock timing mismatch\n";
            } else if(++k.checks==64 && !verify) {
                cpu.leafMethodId=method;
                cpu.leafMethodGate=imports.at("JNI[133]");
            }
            ++k.units;
            return actual;
        }
        ++k.units;
        return result;
    }
    const auto form=(slot>100?slot:slot-1)%3;
    auto arg=[&](unsigned i){return javaArg(form,data,i);};
    auto value=[&](unsigned i,string_view kind)->const string& {
        const auto& v=object(arg(i));
        require(v.kind==kind,"unexpected argument class");
        return v.value;
    };
    if(name.starts_with("java/security/") || name.starts_with("javax/crypto/")) {
        if(slot>=28 && slot<=30) target=newRef({obj.value,""});
        return security(name,target,arg);
    }
    if(name=="java/nio/ByteBuffer.wrap([B)Ljava/nio/ByteBuffer;")
        return newRef({"java/nio/ByteBuffer",value(0,"[B")});
    if(name=="android/app/ActivityThread.currentApplication()Landroid/app/Application;")
        return alias(refs.at(application));
    if(name=="java/lang/Class.getName()Ljava/lang/String;") {
        require(obj.kind=="java/lang/Class","not a class object");
        string s=obj.value;
        std::replace(s.begin(),s.end(),'/','.');
        return newRef({"java/lang/String",std::move(s)});
    }
    if((name.ends_with(".getMessage()Ljava/lang/String;") || name.ends_with(".toString()Ljava/lang/String;"))
       && obj.kind=="java/lang/NoClassDefFoundError") {
        auto message=string("Failed resolution of: L")+obj.value+";";
        if(name.ends_with(".toString()Ljava/lang/String;")) message="java.lang.NoClassDefFoundError: "+message;
        return newRef({"java/lang/String",std::move(message)});
    }
    if(name=="java/lang/Class.getClassLoader()Ljava/lang/ClassLoader;") {
        if(dexFor(obj.value)) return alias(refs.at(appLoader));
        return 0;
    }
    if(name=="android/content/Context.getClassLoader()Ljava/lang/ClassLoader;")
        return alias(refs.at(appLoader));
    if(name=="java/lang/ClassLoader.getParent()Ljava/lang/ClassLoader;") {
        if(obj.value=="apk") return newRef({"java/lang/ClassLoader","boot"});
        if(obj.value=="boot") return 0;
        throw Unsupported("ClassLoader parent");
    }
    if(name=="java/lang/ClassLoader.loadClass(Ljava/lang/String;)Ljava/lang/Class;") {
        string key=value(0,"java/lang/String");
        std::replace(key.begin(),key.end(),'.','/');
        if(obj.value!="apk" || !dexFor(key)) throw Unsupported("unresolved class "+key);
        return newRef({"java/lang/Class",key,"apk"});
    }
    if(screen.game && name.starts_with(string(gameRoot)+"PackageUtils/AndroidUtils.Retrieve") &&
       name.ends_with("Path()Ljava/lang/String;") && slot>=114 && slot<=116) {
        auto ref=invokeDex(name,{},0);
        auto& path=object(ref);
        require(path.kind=="java/lang/String" && path.value.starts_with("/"),"invalid guest resource path");
        std::cout<<"ANDROID_PATH "<<name.substr(name.find('.')+1,name.find('(')-name.find('.')-1)<<" "<<path.value<<"\n";
        return alias(refs.at(ref));
    }
    const auto renderer=string(gameRoot)+"GameRenderer.";
    if(screen.game && name.starts_with(renderer)) {
        const auto key=name.substr(renderer.size());
        if(key=="setKeyboard(ILjava/lang/String;IIIII)V") {
            const auto mode=u32(arg(0));
            require(mode<=3,"unknown guest keyboard mode");
            keyboard.open=mode!=0;
            keyboard.returned=!mode;
            if(mode) {
                auto limit=u32(arg(2));
                keyboard.limit=limit?std::min(limit,1024u):1024u;
                keyboard.numeric=mode==3;
                keyboard.original=keyboard.text=arg(1)?value(1,"java/lang/String"):"";
            }
            std::cout<<format("KEYBOARD mode={} max={} initial_bytes={}\n",mode,keyboard.limit,keyboard.text.size());
            return 0;
        }
        if(key=="isKeyboardRequired()I") return keyboard.open;
        if(key=="isReturnkeyboard()I") return keyboard.returned;
        if(key=="getKeyboardText()[B") {
            auto text=keyboard.text;
            const auto start=text.find_first_not_of(" \t\r\n");
            if(start==string::npos) text.clear();
            else text=text.substr(start,text.find_last_not_of(" \t\r\n")-start+1);
            return newRef({"[B",std::move(text)});
        }
        if(key=="setKeyboardText(Ljava/lang/String;)V") {
            keyboard.text=arg(0)?value(0,"java/lang/String"):"";
            return 0;
        }
    }
    const auto game=string(gameRoot)+"Game.";
    if(screen.game && name==string(gameRoot)+"PopUpsBridgeClass.PopUpsViewState()I")
        return u32(-1); // PopUpsManager$ViewState.a with no web view component
    if(screen.game && (name=="android/content/Intent.<init>()V" || name=="android/os/Bundle.<init>()V")) {
        auto bundle=newRef({"android/os/Bundle","local"});
        object(bundle).aux=std::to_string(bundle);
        if(name.starts_with("android/os/Bundle.")) return bundle;
        return newRef({"android/content/Intent","local",std::to_string(bundle)});
    }
    if(screen.game && (obj.kind=="android/content/Intent" || obj.kind=="android/os/Bundle") && obj.value=="local") {
        auto id=std::stoull(obj.aux);
        auto& fields=instanceFields[id];
        if(name=="android/os/Bundle.clear()V") {fields.clear();return 0;}
        if(name=="android/content/Intent.setClassName(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;") {
            obj.aad=value(0,"java/lang/String")+"/"+value(1,"java/lang/String");
            return alias(refs.at(target));
        }
        if(name=="android/content/Intent.getExtras()Landroid/os/Bundle;")
            return fields.empty()?0:alias(refs.at(id));
        if(name.starts_with("android/content/Intent.putExtra(Ljava/lang/String;") ||
           name.starts_with("android/os/Bundle.put")) {
            const auto& key=value(0,"java/lang/String");
            if(name.find("String;Ljava/lang/String;")!=string::npos || name.find("String;[B")!=string::npos)
                fields[key]=arg(1)?alias(refs.at(arg(1))):0;
            else if(name.find("String;J)")!=string::npos) fields[key]=arg(1);
            else if(name.find("String;I)")!=string::npos || name.find("String;Z)")!=string::npos)
                fields[key]=u32(arg(1));
            else throw Unsupported("unsupported local extras "+name);
            return obj.kind=="android/content/Intent"?alias(refs.at(target)):0;
        }
        if(name.starts_with("android/os/Bundle.get") || name.starts_with("android/os/Bundle.containsKey")) {
            auto key=value(0,"java/lang/String");
            if(name.starts_with("android/os/Bundle.containsKey")) return fields.contains(key);
            if(!fields.contains(key)) return name.ends_with(";I)I")?u32(arg(1)):0;
            auto item=fields.at(key);
            return item && (name.ends_with(";)Ljava/lang/String;") || name.ends_with(";)[B"))?alias(refs.at(item)):item;
        }
    }
    if(screen.game && name==string(gameRoot)+"iab/InAppBilling.getData(Landroid/os/Bundle;)Landroid/os/Bundle;") {
        // No store connection or transaction data. Never report a purchase or entitlement.
        require(arg(0) && object(arg(0)).kind=="android/os/Bundle","billing request type");
        const auto response=newRef({"android/os/Bundle","local"});
        object(response).aux=std::to_string(response);
        instanceFields[response]["RESPONSE_CODE"]=3; // BILLING_UNAVAILABLE
        std::cout<<"NETWORK billing service unavailable, no transaction data\n";
        return response;
    }
    constexpr string_view browser="com/gameloft/ingamebrowser/InGameBrowser.";
    if(screen.game && name.starts_with(browser)) {
        // No browser or remote news feed in the offline profile. Account settings
        // are write-only browser metadata, never copy the arguments to the host.
        const auto op=string_view(name).substr(browser.size());
        if(op=="SetParameters(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;II)V" ||
           op=="SetAnonymousAccount(Ljava/lang/String;)V" || op=="SetFacebookAccount(Ljava/lang/String;)V" ||
           op=="SetGoogleAccount(Ljava/lang/String;)V" || op=="SetGLLiveAccount(Ljava/lang/String;)V" ||
           op=="SetGameLanguage(I)V" || op=="SetGameLanguage(Ljava/lang/String;)V" ||
           op=="SetUserAge(I)V" || op=="SetUserGender(I)V" || op=="SetBaseUrl(Ljava/lang/String;)V") {
            std::cout<<"NETWORK embedded browser unavailable, parameters discarded\n";
            return 0;
        }
        if(op=="refreshUnreadNewsNumber()V" || op=="getUnreadNewsNumber()I") {
            std::cout<<"NETWORK offline news unavailable\n";
            return 0;
        }
    }
    if(screen.game && name.starts_with(string(gameRoot)+"DataSharing.")) {
        // Local map only. No Android providers, shared Windows folders or other apps.
        auto& local=preferences["\1DataSharing"];
        auto key=value(0,"java/lang/String");
        if(name.ends_with(".isSharedValue(Ljava/lang/String;)Z"))
            return local.contains(key) && !local.at(key).empty();
        if(name.ends_with(".getSharedValue(Ljava/lang/String;)Ljava/lang/String;"))
            return newRef({"java/lang/String",local.contains(key)?local.at(key):""});
        if(name.ends_with(".setSharedValue(Ljava/lang/String;Ljava/lang/String;)V")) {
            saveDirty=true;
            if(arg(1)) local[key]=value(1,"java/lang/String");
            else local.erase(key);
            return 0;
        }
        if(name.ends_with(".deleteSharedValue(Ljava/lang/String;)V")) {saveDirty=true;local.erase(key);return 0;}
    }
    if(screen.game && name==game+"getuservalue(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;") {
        const auto result=invokeDex(name,{arg(0),arg(1)},0);
        return result?alias(refs.at(result)):0;
    }
    if(screen.game && name==game+"setuservalue(Ljava/lang/String;Ljava/lang/String;)V")
        return invokeDex(name,{arg(0),arg(1)},0);
    if(screen.game && name.starts_with(game) && slot>=114 && slot<=143) {
        const auto key=string_view(name).substr(game.size());
        if(key=="getGLLIVEUser()Ljava/lang/String;" || key=="getGLLIVEPassword()Ljava/lang/String;" ||
           key=="getGLLIVEUid()Ljava/lang/String;" || key=="getRewardsUser()Ljava/lang/String;") {
            const auto ref=invokeDex(name,{},0);
            return ref?alias(refs.at(ref)):0;
        }
        if(key=="popupGLLiveWelcomeUser()V" || key=="checkFreeCashReady()Z" ||
           key=="showFreeCash()V" || key=="hideAds()V" || key=="isSurfaceReCreated()I" ||
           key=="isPowerAConnected()I" || key=="GetPushNotificationType()I" ||
           key=="gameLunchedfromPN()I" || key=="isInIGP()I") return invokeDex(name,{},0);
        if(key=="getAchievementId(Ljava/lang/String;)Ljava/lang/String;" && slot<=116) {
            // Mirrors Resources.getIdentifier(name, "string", getPackageName())
            // and getString. A missing name returns a non-null empty string.
            auto id=achievementIds.find(value(0,"java/lang/String"));
            const bool found=id!=achievementIds.end();
            std::cout<<"ACHIEVEMENT lookup="<<(found?id->first:"missing")<<" offline=true\n";
            return newRef({"java/lang/String",found?id->second:""});
        }
        if(key=="launchWelcomeScr(I)V" && slot>=141) {
            // The DEX stores the requested language index, then passes
            // Game.ax[index] to the external SplashScreenActivity. There
            // is no remote welcome page or Android Activity offline.
            dexStatics[game+"ar"]=std::max(0,std::int32_t(arg(0)));
            std::cout<<"NETWORK SplashScreenActivity offline, gameplay retained\n";
            return 0;
        }
        if(key=="notifyTrophy(I)V" && slot>=141) {
            // Game.cr is int[100]. The DEX ignores ID 21 and invalid IDs.
            // Serialize the original androidTrophy.dat rows in the private
            // profile, without exposing an Android shared directory.
            const auto id=u32(arg(0));
            if(id>=100 || id==21) return 0;
            auto& rows=preferences["\1LocalTrophies"]["androidTrophy.dat"];
            std::array<bool,100> reached{};
            size_t cursor=0;
            for(auto& flag:reached) {
                if(rows.compare(cursor,2,"1\n")==0) {flag=true;cursor+=2;}
                else if(rows.compare(cursor,4,"127\n")==0) cursor+=4;
                else break;
            }
            if(!reached[id]) {
                reached[id]=true;
                rows.clear();
                for(bool won:reached) rows+=won?"1\n":"127\n";
                saveDirty=true;
                std::cout<<format("TROPHY local={} source=Game.notifyTrophy offline=true\n",id)<<std::flush;
            }
            return 0;
        }
        if(key=="popupGLLiveTrophy(I)V" && slot>=141) {
            // This wrapper only requests an online GLive overlay.
            std::cout<<"NETWORK GLive trophy overlay unavailable offline\n";
            return 0;
        }
        if(key=="loadFreeCash(I)V") return invokeDex(name,{u32(arg(0))},0);
        if(key=="showAds(III)V") return invokeDex(name,{u32(arg(0)),u32(arg(1)),u32(arg(2))},0);
        if(key=="refreshUnreadNewsCount(ILjava/lang/String;Ljava/lang/String;Ljava/lang/String;)V")
            return invokeDex(name,{u32(arg(0)),arg(1),arg(2),arg(3)},0);
    }
    if(screen.game && slot>=141 && slot<=143) {
        if(name==game+"showToast(Ljava/lang/String;)V") return invokeDex(name,{arg(0)},0);
        if(name==game+"showLoadingCircle()V" || name==game+"cancelLoadingCircle()V")
            return invokeDex(name,{},0);
        if(name==game+"SetProgress(I)V" || name==game+"changeAPPLanguage(I)V")
            return invokeDex(name,{u32(arg(0))},0);
    }
    if(screen.game && name.starts_with("android/media/AudioTrack.")) {
        // Preserve guest timing on diagnostic runs with no output device.
        auto rateBytes=[](u32 rate,u32 channels,u32 fmt) {
            if(rate<4000 || rate>192000 || (channels!=4 && channels!=12) || (fmt!=2 && fmt!=3))
                throw Unsupported(format("AudioTrack rate={} mask={} format={}",rate,channels,fmt));
            return rate*(channels==12?2:1)*(fmt==2?2:1);
        };
        if(name.ends_with(".getMinBufferSize(III)I"))
            return up((rateBytes(u32(arg(0)),u32(arg(1)),u32(arg(2)))+49)/50,64);
        if(name.ends_with(".<init>(IIIIII)V")) {
            const auto bytes=rateBytes(u32(arg(1)),u32(arg(2)),u32(arg(3)));
            require(u32(arg(4)) && u32(arg(5))==1,"expected streaming PCM");
            std::cout<<format("AUDIO PCM rate={} mask={} encoding={} buffer={}\n",
                              u32(arg(1)),u32(arg(2)),u32(arg(3)),u32(arg(4)));
            Object track{"android/media/AudioTrack","1",std::to_string(bytes)};
            if(playAudio) track.output=std::make_shared<Playback>(u32(arg(1)),u32(arg(2)),u32(arg(3)),muteAudio);
            return newRef(std::move(track));
        }
        require(obj.kind=="android/media/AudioTrack","invalid AudioTrack");
        if(name.ends_with(".play()V")) {if(obj.output) obj.output->play();obj.value="3";return 0;}
        if(name.ends_with(".pause()V")) {if(obj.output) obj.output->pause(false);obj.value="2";return 0;}
        if(name.ends_with(".stop()V")) {if(obj.output) obj.output->pause(true);obj.value="1";return 0;}
        if(name.ends_with(".release()V")) {obj.output.reset();obj.value="1";return 0;}
        if(name.ends_with(".getPlayState()I")) return std::stoul(obj.value);
        if(name.ends_with(".write([BII)I")) {
            const u64 size=u32(arg(2));
            const auto offset=u32(arg(1));
            string_view samples=value(0,"[B");
            if(offset+size>samples.size()) return u32(-2);
            auto delay=obj.output?obj.output->write(samples.substr(offset,size)):-1;
            if(delay==-2) {
                if(running==mainId || !cpu.canPark()) return 0;
                return park(Wait::Sleep,0,GetTickCount64()+3,true);
            }
            if(delay<0) delay=int(std::max<u64>(1,size*1000/std::stoul(obj.aux)));
            if(size && delay && running!=mainId)
                park(Wait::Sleep,0,GetTickCount64()+delay,false);
            return size;
        }
    }
    if(screen.game && name.starts_with(string(gameRoot)+"PushNotification/SimplifiedAndroidUtils.")) {
        // Match the unregistered branch. There is no push service, launch payload or account.
        if(name.ends_with(".GetDeviceToken(I)I")) return 1;
        if(name.ends_with(".IsEnable()Z")) return 0;
        if(name.ends_with(".SetEnable(Z)V")) return 0;
        if(name.ends_with(".IsAppLaunchedFromPN()Ljava/lang/String;")) return newRef({"java/lang/String",""});
    }
    const string facebook="com/gameloft/GLSocialLib/facebook/FacebookAndroidGLSocialLib.";
    const string play="com/gameloft/GLSocialLib/GameAPI/GameAPIAndroidGLSocialLib.";
    if(screen.game && name.starts_with(play)) {
        if(name==play+"InitGameAPI(ZZ)V" || name==play+"TryAutoConnectToService()V" ||
           name==play+"DisconnectFromService()V") {
            std::cout<<"NETWORK Play Games unavailable, signed out\n";
            return 0;
        }
        if(name==play+"UnlockAchievement(Ljava/lang/String;)V" ||
           name==play+"IncrementAchievement(Ljava/lang/String;I)V") {
            std::cout<<"NETWORK Play Games signed out, no achievement submitted\n";
            return 0;
        }
        if(name==play+"IsLoggedIn()Z") return 0;
        if(name==play+"GetAccessToken()Ljava/lang/String;" || name==play+"GetUid()Ljava/lang/String;")
            return newRef({"java/lang/String",""});
    }
    if(screen.game && name==facebook+"Init()V") return invokeDex(name,{},0);
    if(screen.game && name==facebook+"IsLoggedIn()Z") return 0;
    if(screen.game && name=="com/gameloft/adsmanager/JavaUtils.LogAdvertisingId()V") {
        // No AdsManager Activity was started in the offline host. Use the
        // original DEX null-parent branch, never a Windows advertising ID.
        dexStatics.try_emplace("com/gameloft/adsmanager/AdsManager.parentActivity",0);
        return invokeDex(name,{},0);
    }
    if(screen.game && slot>=28 && slot<=30 && name=="com/gameloft/glads/AndroidAds.<init>(J)V") {
        require(obj.kind=="java/lang/Class" && obj.value=="com/gameloft/glads/AndroidAds","wrong constructor owner");
        const auto instance=newRef({obj.value,""});
        const auto parent=arg(0);
        invokeDex(name,{instance,u32(parent),parent>>32},0);
        return alias(refs.at(instance));
    }
    constexpr auto device="com/gameloft/glads/AndroidDevice."sv;
    if(screen.game && name.starts_with(device) && slot>=114 && name.find("()")!=string::npos) {
        const auto key=name.substr(device.size());
        if(key=="GetAndroidID()Ljava/lang/String;" || key=="GetGoogleAdID()Ljava/lang/String;" ||
           key=="GetNetworkCountryIso()Ljava/lang/String;" || key=="GetUniqueDeviceID()Ljava/lang/String;" ||
           key=="GetOperatorMCC()Ljava/lang/String;" || key=="GetOperatorMNC()Ljava/lang/String;")
            return newRef({"java/lang/String",""});
        if(key=="GetUserAgent()Ljava/lang/String;")
            return newRef({"java/lang/String","SixGunsHost/1.0 (Windows x64; offline)"});
        if(key=="GetGoogleOptOut()Ljava/lang/String;") return newRef({"java/lang/String","1"});
        if(key=="GetSystemVersion()Ljava/lang/String;" || key=="GetModel()Ljava/lang/String;" ||
           key=="GetCachePath()Ljava/lang/String;" || key=="GetConnectionType()Ljava/lang/String;")
            return alias(refs.at(invokeDex(name,{},0)));
        if(key=="HasInternetConnection()Z" || key=="GetLogicalDensity()F" || key=="GetDIPScaleFactor()F" ||
           key=="GetScreenXDPI()F" || key=="GetScreenYDPI()F" || key=="GetTotalMemory()F" ||
           key=="GetUsedMemory()F" || key=="GetOrientation()I") return invokeDex(name,{},0);
    }
    if(screen.game && name.starts_with(game) && slot>=114 && name.find("()")!=string::npos) {
        auto key=name.substr(game.size());
        if(key.starts_with("Get") || key.starts_with("getSD") || key.starts_with("getExternalFolder") ||
             key=="isFreeSpaceAvailable()Z" || key.starts_with("isSurfaceReCreated")) {
            auto result=invokeDex(name,{},0);
            if(slot<=116 && result) {
                // Guest DeleteLocalRef must never invalidate an interned string or a DEX static field.
                require(object(result).kind=="java/lang/String","unexpected getter type");
                return alias(refs.at(result));
            }
            return result;
        }
    }
    const auto utils=string(gameRoot)+"PackageUtils/AndroidUtils.";
    if(screen.game && name.starts_with(utils)) {
        auto methodKey=name.substr(utils.size());
        if(methodKey=="GetMetaDataValue(Ljava/lang/String;)Ljava/lang/String;")
            return alias(refs.at(invokeDex(name,{arg(0)},0)));
        if(methodKey=="retrieveBarrels()[I") {
            auto result=invokeDex(name,{},0);
            auto handle=alias(refs.at(result));
            arrays[handle]=arrays.at(result);
            return handle;
        }
        if(methodKey=="initBatteryInfo()V") return invokeDex(name,{},0);
        if(methodKey=="initCheckConnectionType()I") {
            const auto type=invokeDex(name,{},0);
            require(type==0,"guest must remain offline");
            std::cout<<"NETWORK offline type="<<type<<"\n";
            return type;
        }
        if(methodKey=="GetActivity()Landroid/app/Activity;") return alias(refs.at(screen.game));
        if(methodKey=="GetAssetManager()Landroid/content/res/AssetManager;")
            return newRef({"android/content/res/AssetManager","base.apk"});
        if(methodKey.ends_with("()Ljava/lang/String;")) {
            auto getter=methodKey.substr(0,methodKey.find('('));
            // Offline guest has no Android registration, accounts, SIM or hardware identifiers.
            static const std::map<string,string> guest={
                {"GetAndroidID",""},{"GetCPUSerial",""},{"GetSerial",""},{"GetMacAddress",""},{"GetHDIDFV",""},
                {"GetGameName","Six-Guns"},{"GetUserAgent","SixGunsHost/1.0 (Windows x64; offline)"},
                {"GetGoogleAdId",""},{"GetCarrierAgent",""},{"GetDeviceIMEI",""},{"GetCPUAbi","arm64-v8a"},
                {"GetDeviceLanguage",DeviceLocale::language},{"GetCountry",DeviceLocale::country},{"GetFirmware","9"},
                {"GetDeviceModel","SixGunsHost x64"},{"GetDeviceManufacturer","SixGunsHost"},
                {"GetPhoneProduct","sg_host"},{"GetPhoneDevice","sg_host"},
                {"GetInjectedIGP",""},{"GetInjectedSerialKey",""}
            };
            if(guest.contains(getter)) return newRef({"java/lang/String",guest.at(getter)});
            if(getter=="GetApkPath") return alias(refs.at(apksource));
            if(getter=="GetDefaultIGP") return invokeDex(name,{},0);
        }
        if(methodKey=="IsSimReady()Z" || methodKey=="AreNotificationsEnabled()Z") return 0;
        if(methodKey=="GetGoogleAdIdStatus()I") return invokeDex(name,{},0);
        if(methodKey.starts_with("GetPreferenceString("))
            return arg(2)?alias(refs.at(arg(2))):0;
        if(methodKey.starts_with("GetPreferenceBool(") || methodKey.starts_with("GetPreferenceInt("))
            return u32(arg(2));
    }
    throw Unsupported("Java call "+name);
}
}

#include "android.hpp"
#include "platform.hpp"
#include <windows.h>
#include <wincrypt.h>
#include <chrono>
#include <bit>

namespace sg {
namespace {
string signerCertificate(const Zip& assets) {
    auto encoded=assets.deflated("META-INF/CERT.RSA");
    CRYPT_DATA_BLOB blob{DWORD(encoded.size()),reinterpret_cast<BYTE*>(encoded.data())};
    HCERTSTORE store=nullptr;
    require(CryptQueryObject(CERT_QUERY_OBJECT_BLOB,&blob,CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED,
        CERT_QUERY_FORMAT_FLAG_BINARY,0,nullptr,nullptr,nullptr,&store,nullptr,nullptr)!=0,"read APK signer");
    string der;
    auto cert=CertEnumCertificatesInStore(store,nullptr);
    if(cert) {
        der.assign(reinterpret_cast<const char*>(cert->pbCertEncoded),cert->cbCertEncoded);
        CertFreeCertificateContext(cert);
    }
    CertCloseStore(store,0);
    const string_view pin="2173a248e2b11f9760b9167f398b183c92816cf8fc74afd3c64b22eddf50481c";
    require(sha256({reinterpret_cast<const u8*>(der.data()),der.size()})==pin,"unexpected package certificate");
    return der;
}
}
const Dex* Android::dexFor(string_view cls) const {
    for(auto* dex:{&classes1,&classes2})
        if(*dex && (*dex)->contains(cls)) return &**dex;
    return nullptr;
}

u64 Android::nativeMethod(const DexMethod& method,const Words& args) {
    const auto& key=method.key;
    auto dot=key.find('.'),paren=key.find('(');
    require((method.flags&0x108)==0x108 && dot<paren && key.starts_with(gameRoot),"expected static native");
    const auto owner=key.substr(0,dot);
    const auto descriptor=key.substr(paren);
    auto symbol=key.substr(0,paren);
    std::replace(symbol.begin(),symbol.end(),'/','_');
    symbol[dot]='_';
    const auto target=modules.front().symbol("Java_"+symbol);
    const auto type=newRef({"java/lang/Class",owner,"apk"});
    std::cout<<format("NATIVE_ENTER {} wrapper={:#x}\n",key,target);
    if(descriptor=="()V" && args.empty()) cpu.call(target,{env,type});
    // Both signatures use four integer registers. Only the surface view
    // wrapper accepts four unrestricted ints.
    else if(args.size()==4 && (descriptor=="(ZZZI)V" ||
            (descriptor=="(IIII)V" && owner==string(gameRoot)+"GameGLSurfaceView")))
        cpu.call(target,{env,type,args[0],args[1],args[2],args[3]});
    else if(key==string(gameRoot)+"GameRenderer.onKeyboardFinish(Ljava/lang/String;I)V" && args.size()==2) {
        require(object(args.at(0)).kind=="java/lang/String","keyboard text type");
        cpu.call(target,{env,type,args[0],args[1]});
    }
    else if(descriptor=="(II)V" && args.size()==2)
        cpu.call(target,{env,type,args[0],args[1]});
    else if(descriptor=="(IIILjava/lang/String;)V" && args.size()==4) {
        const auto& version=object(args.at(3));
        require(version.kind=="java/lang/String","renderer version type");
        std::cout<<format("SURFACE manufacturer={} width={} height={} version={}\n",
            args[0],args[1],args[2],version.value);
        cpu.call(target,{env,type,args[0],args[1],args[2],args[3]});
    } else throw Unsupported("game native descriptor "+key);
    require(!pendingException,"game native pending exception");
    std::cout<<"NATIVE_RETURN "<<key<<"\n";
    return 0;
}

std::optional<u64> Android::activityApi(const string& sig,const Words& args) {
    const string root=gameRoot;
    auto obj=[&](unsigned i)->Object& {return object(args.at(i));};
    auto textRef=[&](string s){return newRef({"java/lang/String",std::move(s)});};
    if(sig==root+"DataSharing.getSharedValue(Ljava/lang/String;)Ljava/lang/String;") {
        require(obj(0).kind=="java/lang/String","shared value key");
        const auto& local=preferences["\1DataSharing"];
        return textRef(local.contains(obj(0).value)?local.at(obj(0).value):"");
    }
    if(sig==root+"GLiveHTML/GLLiveActivity.popupWelcomeUser(Landroid/app/Activity;Landroid/widget/RelativeLayout;)V") {
        // Only the external welcome service is unavailable. Game still executes
        // its DEX wrapper and reads the empty, process-local profile itself.
        require(args.at(0)==screen.game && obj(1).kind=="android/widget/RelativeLayout","GLive owner");
        std::cout<<"NETWORK GLive welcome unavailable offline\n";
        return 0;
    }
    // Keep the app's original no-token branch and its own completion notification.
    const string social="com/gameloft/GLSocialLib/";
    const auto fb=social+"facebook/FacebookAndroidGLSocialLib.";
    if(sig==social+"ConsoleAndroidGLSocialLib.Log_Debug(Ljava/lang/String;)V" ||
       sig=="com/facebook/FacebookSdk.setAutoInitEnabled(Z)V" ||
       sig=="com/facebook/FacebookSdk.setAutoLogAppEventsEnabled(Z)V" ||
       sig=="com/facebook/FacebookSdk.fullyInitialize()V" || sig==fb+"FetchDeferredAppLinkData()V") return 0;
    if(sig=="com/facebook/CallbackManager$Factory.create()Lcom/facebook/CallbackManager;")
        return newRef({"com/facebook/CallbackManager","offline"});
    if(sig=="com/facebook/AccessToken.getCurrentAccessToken()Lcom/facebook/AccessToken;") return 0;
    if(sig==fb+"nativeOnFBDataLoad(Ljava/lang/String;)V") {
        const auto symbol="Java_com_gameloft_GLSocialLib_facebook_FacebookAndroidGLSocialLib_nativeOnFBDataLoad";
        const auto type=newRef({"java/lang/Class",fb.substr(0,fb.size()-1),"apk"});
        std::cout<<"NETWORK facebook offline no token\n";
        const auto address=registered.contains(sig)?registered.at(sig):modules.front().symbol(symbol);
        cpu.call(address,{env,type,args.at(0)});
        return 0;
    }
    if(sig=="javax/microedition/khronos/opengles/GL10.glClear(I)V") {
        require(args.at(0)==screen.gl && screen.graphics && screen.ready && screen.resumed,"no active target");
        if(args.at(1)!=0x4100) throw Unsupported("glClear mask");
        screen.graphics->clearAndVerify(false);
        std::cout<<"GL_CLEAR source=GameRenderer color=0 depth=1\n";
        return 0;
    }
    if(sig=="java/util/Arrays.fill([ZZ)V") {
        require(obj(0).kind=="[Z","Arrays.fill type");
        std::ranges::fill(arrays.at(args.at(0)),u64(!!args.at(1)));
        return 0;
    }
    if(sig=="java/lang/System.arraycopy(Ljava/lang/Object;ILjava/lang/Object;II)V") {
        require(obj(0).kind==obj(2).kind && (obj(0).kind=="[I" || obj(0).kind=="[Z"),"arraycopy type");
        auto& src=arrays.at(args[0]);
        auto& dst=arrays.at(args[2]);
        const auto from=args[1],to=args[3],n=args.at(4);
        require(from<=src.size() && to<=dst.size() && n<=src.size()-from && n<=dst.size()-to,"arraycopy bounds");
        if(n) std::memmove(dst.data()+to,src.data()+from,n*sizeof(u64));
        return 0;
    }
    if(sig=="android/app/ActivityManager$MemoryInfo.<init>()V") {
        instanceFields[args.at(0)]["android/app/ActivityManager$MemoryInfo.availMem"]=0;
        return 0;
    }
    if(sig=="android/app/ActivityManager.getMemoryInfo(Landroid/app/ActivityManager$MemoryInfo;)V") {
        MEMORYSTATUSEX status{sizeof(MEMORYSTATUSEX)};
        require(GlobalMemoryStatusEx(&status),"physical memory query failed");
        instanceFields.at(args.at(1)).at("android/app/ActivityManager$MemoryInfo.availMem")=status.ullAvailPhys;
        instanceFields.at(args.at(1))["android/app/ActivityManager$MemoryInfo.totalMem"]=status.ullTotalPhys;
        return 0;
    }
    if(sig=="javax/microedition/khronos/opengles/GL10.glGetString(I)Ljava/lang/String;") {
        require(args.at(0)==screen.gl && screen.graphics && screen.resumed,"no current graphics device");
        auto value=screen.graphics->query(u32(args.at(1)));
        std::cout<<format("GL_QUERY token={:#x} value={}\n",args[1],value);
        return textRef(std::move(value));
    }
    if(sig==root+"GLUtils/SUtils.getApplicationContext()Landroid/content/Context;") return application;
    if(sig=="android/content/Context.getPackageManager()Landroid/content/pm/PackageManager;")
        return newRef({"android/content/pm/PackageManager",""});
    if(sig=="android/content/pm/PackageManager.getApplicationInfo(Ljava/lang/String;I)Landroid/content/pm/ApplicationInfo;" &&
       obj(1).value==pkg && args.at(2)==128) {
        auto info=newRef({"android/content/pm/ApplicationInfo",pkg});
        instanceFields[info]["android/content/pm/ApplicationInfo.metaData"]=newRef({"android/os/Bundle","manifest"});
        return info;
    }
    if(sig=="android/os/Bundle.get(Ljava/lang/String;)Ljava/lang/Object;" && obj(0).value=="manifest") {
        // The application-level keys in the pinned AndroidManifest.xml. Never invent a missing value.
        static const std::set<string> present={
            "com.samsung.android.infinitedisplay.supported","android.max_aspect","com.google.android.gms.version",
            "com.google.android.gms.analytics.globalConfigResource","com.facebook.sdk.ApplicationId",
            "xperiaplayoptimized_content","game_display_name","game_icon","com.google.android.gms.games.APP_ID",
            "com.google.android.play.billingclient.version"};
        const auto& key=obj(1).value;
        if(present.contains(key)) throw Unsupported("manifest value "+key);
        return 0;
    }
    if(sig=="android/text/TextUtils.isEmpty(Ljava/lang/CharSequence;)Z")
        return !args.at(0) || obj(0).value.empty();
    if(sig=="android/content/pm/PackageManager.getPackageInfo(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;" &&
       obj(1).value==pkg && args.at(2)==64) {
        auto info=newRef({"android/content/pm/PackageInfo",pkg});
        auto chain=newRef({"[Landroid/content/pm/Signature;",""});
        arrays[chain]={newRef({"android/content/pm/Signature",signerCertificate(*assets)})};
        instanceFields[info]["android/content/pm/PackageInfo.signatures"]=chain;
        return info;
    }
    if(sig=="android/content/pm/Signature.hashCode()I") {
        u32 h=1;
        for(char byte:obj(0).value) h=31*h+u32(std::int8_t(byte));
        std::cout<<format("PACKAGE signature.hashCode={:#x}\n",h);
        return h;
    }
    if(sig=="com/gameloft/glads/Utils.GetContext()Landroid/content/Context;") return application;
    if(sig=="android/content/Context.getMainLooper()Landroid/os/Looper;")
        return invokeDex("android/os/Looper.getMainLooper()Landroid/os/Looper;",{},0);
    if(sig=="android/database/ContentObserver.<init>(Landroid/os/Handler;)V" && obj(1).value=="main") {
        instanceFields[args.at(0)]["handler"]=args.at(1);
        return 0;
    }
    if(sig=="android/content/Context.getContentResolver()Landroid/content/ContentResolver;")
        return dexStatics.at("android/content/Context.guestResolver");
    if(sig=="android/content/ContentResolver.registerContentObserver(Landroid/net/Uri;ZLandroid/database/ContentObserver;)V" &&
       obj(1).value=="content://settings/system") {
        // No Windows registry access. Only changes to the guest settings would notify these observers.
        require(instanceFields.at(args.at(3)).contains("handler"),"missing observer handler");
        instanceFields[args.at(0)][std::to_string(args[3])]=args[2];
        return 0;
    }
    if(sig=="java/lang/ref/WeakReference.get()Ljava/lang/Object;")
        return instanceFields.at(args[0]).at("referent");
    if(sig=="android/content/IntentFilter.<init>(Ljava/lang/String;)V") {
        obj(0).value=obj(1).value;
        return 0;
    }
    if(sig=="android/content/Context.registerReceiver(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)Landroid/content/Intent;" &&
       !args.at(1) && obj(2).value=="android.intent.action.BATTERY_CHANGED") {
        auto intent=newRef({"android/content/Intent",obj(2).value});
        SYSTEM_POWER_STATUS state{};
        auto& info=instanceFields[intent];
        if(GetSystemPowerStatus(&state)) {
            bool ac=state.ACLineStatus==1;
            info["plugged"]=ac;
            info["status"]=ac ? ((state.BatteryFlag&8)?2:5) : (state.ACLineStatus==0?3:1);
            if(state.BatteryLifePercent<=100) info["level"]=state.BatteryLifePercent;
        }
        return intent;
    }
    if(sig=="android/content/Intent.getIntExtra(Ljava/lang/String;I)I") {
        const auto& info=instanceFields.at(args[0]);
        auto it=info.find(obj(1).value);
        return it==info.end()?args.at(2):it->second;
    }
    if(sig=="android/os/Environment.getExternalStorageDirectory()Ljava/io/File;")
        return newRef({"java/io/File","/storage/emulated/0"});
    if(sig=="android/content/Context.getObbDir()Ljava/io/File;")
        return newRef({"java/io/File",obbDir});
    if(sig=="android/os/StatFs.<init>(Ljava/lang/String;)V") {
        require(directories.contains(obj(1).value),"unknown StatFs directory");
        obj(0).value=obj(1).value;
        return 0;
    }
    if(sig=="android/os/StatFs.getBlockSizeLong()J") return 4096;
    if(sig=="android/os/StatFs.getAvailableBlocksLong()J") {
        u64 used=0;
        for(auto& [_,file]:transientFiles) used+=up(file->size());
        constexpr u64 space=64ull<<20;
        return (space-std::min(space,used))/4096;
    }
    if(sig==root+"Game.getFilesDir()Ljava/io/File;" || sig=="android/content/Context.getFilesDir()Ljava/io/File;")
        return newRef({"java/io/File",privateDir+"/files"});
    if(sig==root+"Game.getCacheDir()Ljava/io/File;" || sig=="android/content/Context.getCacheDir()Ljava/io/File;")
        return newRef({"java/io/File",privateDir+"/cache"});
    if((sig==root+"Game.getExternalFilesDir(Ljava/lang/String;)Ljava/io/File;" ||
        sig=="android/content/Context.getExternalFilesDir(Ljava/lang/String;)Ljava/io/File;") && !args.at(1))
        return newRef({"java/io/File",dataDir+"/files"});
    if((sig=="android/content/Context.getSharedPreferences(Ljava/lang/String;I)Landroid/content/SharedPreferences;" ||
        sig==root+"Game.getSharedPreferences(Ljava/lang/String;I)Landroid/content/SharedPreferences;") &&
       args.at(2)==0) return newRef({"android/content/SharedPreferences",obj(1).value});
    if(sig=="android/content/SharedPreferences.getString(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;" &&
       obj(0).kind=="android/content/SharedPreferences") {
        const auto& prefs=preferences[obj(0).value];
        const auto key=prefs.find(obj(1).value);
        return key==prefs.end()?args.at(2):textRef(key->second);
    }
    if(sig=="android/content/SharedPreferences.edit()Landroid/content/SharedPreferences$Editor;")
        return newRef({"android/content/SharedPreferences$Editor",obj(0).value});
    if(sig=="android/content/SharedPreferences$Editor.putString(Ljava/lang/String;Ljava/lang/String;)Landroid/content/SharedPreferences$Editor;") {
        instanceFields[args[0]][obj(1).value]=args.at(2);
        return args[0];
    }
    if(sig=="android/content/SharedPreferences$Editor.commit()Z") {
        auto& prefs=preferences[obj(0).value];
        saveDirty=true;
        for(auto& [key,ref]:instanceFields[args[0]]) {
            if(ref) prefs[key]=object(ref).value;
            else prefs.erase(key);
        }
        instanceFields.erase(args[0]);
        return 1;
    }
    if(sig=="java/io/File.toString()Ljava/lang/String;") return textRef(obj(0).value);
    if(sig=="java/lang/String.substring(II)Ljava/lang/String;") {
        const auto& str=obj(0).value;
        const auto start=args.at(1),end=args.at(2);
        require(start<=end && end<=str.size() && std::ranges::all_of(str,[](unsigned char c){return c<128;}),"substring bounds");
        return textRef(str.substr(start,end-start));
    }
    if(sig=="android/content/Context.getSystemService(Ljava/lang/String;)Ljava/lang/Object;") {
        if(obj(1).value=="activity") return newRef({"android/app/ActivityManager",""});
        if(obj(1).value=="window") return screen.manager;
        if(obj(1).value=="connectivity") return newRef({"android/net/ConnectivityManager","offline"});
        if(obj(1).value=="sensor") return newRef({"android/hardware/SensorManager",""});
        if(obj(1).value=="wifi") return newRef({"android/net/wifi/WifiManager","offline"});
    }
    if(sig=="android/net/ConnectivityManager.getActiveNetworkInfo()Landroid/net/NetworkInfo;" &&
       obj(0).value=="offline") return 0;
    if(sig=="android/hardware/SensorManager.getSensorList(I)Ljava/util/List;")
        return newRef({"java/util/List","sensors"});
    if(sig=="java/util/List.size()I" && obj(0).value=="sensors") return 0;
    if(sig=="java/util/Locale.getDefault()Ljava/util/Locale;")
        return newRef({"java/util/Locale",DeviceLocale::name});
    if(sig=="java/util/Locale.getISO3Language()Ljava/lang/String;" && obj(0).value==DeviceLocale::name)
        return textRef(DeviceLocale::iso3);
    if(sig=="java/util/concurrent/CountDownLatch.<init>(I)V") {
        require(std::int32_t(args.at(1))>=0 && screen.latches.emplace(args.at(0),u32(args.at(1))).second,"bad latch");
        return 0;
    }
    if(sig=="java/util/concurrent/CountDownLatch.countDown()V") {
        auto& count=screen.latches.at(args.at(0));
        if(count) --count;
        std::cout<<"LATCH countdown remaining="<<count<<"\n";
        return 0;
    }
    if(sig=="java/util/concurrent/CountDownLatch.await(JLjava/util/concurrent/TimeUnit;)Z") {
        auto count=screen.latches.at(args.at(0));
        auto timeout=args.at(1)|(args.at(2)<<32);
        require(obj(3).value=="SECONDS","latch unit");
        if(count && timeout) throw Unsupported("await would block before onResume");
        std::cout<<format("LATCH await remaining={} seconds={}\n",count,timeout);
        return !count;
    }
    if(sig=="java/lang/String.getBytes()[B") return newRef({"[B",obj(0).value});
    if(sig=="java/lang/String.startsWith(Ljava/lang/String;)Z") return obj(0).value.starts_with(obj(1).value);
    if(sig=="java/lang/StringBuilder.append(Ljava/lang/Object;)Ljava/lang/StringBuilder;" && obj(1).kind=="java/io/File") {
        obj(0).value+=obj(1).value;
        return args[0];
    }
    if(sig=="android/os/SystemClock.elapsedRealtime()J") return elapsedRealtimeMs();
    if(sig=="java/lang/System.currentTimeMillis()J") return u64(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    if(sig=="java/lang/String.toLowerCase()Ljava/lang/String;") {
        auto s=obj(0).value;
        for(char& c:s) {
            if(u8(c)>=128) throw Unsupported("Unicode lowercase");
            if(c>='A' && c<='Z') c+=32;
        }
        return textRef(std::move(s));
    }
    if(sig=="java/lang/String.indexOf(Ljava/lang/String;)I") {
        const auto& haystack=obj(0).value;
        require(std::ranges::all_of(haystack,[](unsigned char ch){return ch<128;}),"indexOf needs UTF-16");
        return u32(haystack.find(obj(1).value));
    }
    if(sig=="java/lang/String.replaceAll(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;" &&
       obj(1).value==" " && (obj(2).value=="^" || obj(2).value.empty())) {
        auto s=obj(0).value;
        if(obj(2).value.empty()) std::erase(s,' ');
        else std::replace(s.begin(),s.end(),' ','^');
        return textRef(std::move(s));
    }
    if(sig==root+"Game.getWindowManager()Landroid/view/WindowManager;") return screen.manager;
    if(sig=="android/view/WindowManager.getDefaultDisplay()Landroid/view/Display;") return screen.display;
    if(sig=="android/view/Display.getWidth()I") return screen.width;
    if(sig=="android/view/Display.getHeight()I") return screen.height;
    if(sig=="android/view/Display.getRotation()I") return 0;
    if(sig=="android/util/DisplayMetrics.<init>()V") {
        instanceFields[args.at(0)].clear();
        return 0;
    }
    if(sig=="android/view/Display.getMetrics(Landroid/util/DisplayMetrics;)V") {
        // Virtual mdpi display: one guest layout unit corresponds to one output pixel.
        auto& fields=instanceFields.at(args.at(1));
        fields["android/util/DisplayMetrics.widthPixels"]=screen.width;
        fields["android/util/DisplayMetrics.heightPixels"]=screen.height;
        fields["android/util/DisplayMetrics.densityDpi"]=160;
        fields["android/util/DisplayMetrics.density"]=std::bit_cast<u32>(1.0f);
        fields["android/util/DisplayMetrics.xdpi"]=std::bit_cast<u32>(160.0f);
        fields["android/util/DisplayMetrics.ydpi"]=std::bit_cast<u32>(160.0f);
        return 0;
    }
    if(sig==root+"Game.getApplicationContext()Landroid/content/Context;" ||
       sig=="android/app/Activity.getApplicationContext()Landroid/content/Context;") return application;
    if(sig=="android/view/ViewConfiguration.get(Landroid/content/Context;)Landroid/view/ViewConfiguration;")
        return newRef({"android/view/ViewConfiguration","Windows"});
    if(sig=="android/view/ViewConfiguration.hasPermanentMenuKey()Z") return 0;
    if(sig==root+"Game.getWindow()Landroid/view/Window;" ||
       sig=="android/app/Activity.getWindow()Landroid/view/Window;") return screen.surface;
    if(sig=="androidx/core/view/ViewConfigurationCompat.hasPermanentMenuKey(Landroid/view/ViewConfiguration;)Z")
        return invokeDex("android/view/ViewConfiguration.hasPermanentMenuKey()Z",args,0);
    if(sig=="android/os/Handler.postDelayed(Ljava/lang/Runnable;J)Z" &&
       obj(1).kind==root+"GLUtils/LowProfileListener$1") {
        require(args.size()==4 && !args.at(3),"UI delay range");
        auto& pending=instanceFields[screen.view];
        pending["immersiveUntil"]=GetTickCount64()+args[2];
        pending["immersiveAction"]=args[1];
        return 1;
    }
    if(sig=="android/view/Window.getDecorView()Landroid/view/View;")
        return args.at(0)==screen.surface?screen.view:instanceFields.at(args[0]).at("decor");
    if(sig=="android/view/View.getSystemUiVisibility()I") return instanceFields[args.at(0)]["systemUI"];
    if(sig=="android/view/View.setSystemUiVisibility(I)V") {
        instanceFields[args.at(0)]["systemUI"]=args.at(1);return 0;
    }
    if(sig=="java/io/FileWriter.<init>(Ljava/io/File;)V") {
        require(obj(1).value==privateDir+"/AndroidDevConfig.bin","unmapped FileWriter path");
        obj(0).value=obj(1).value;
        return 0;
    }
    if(sig=="java/io/BufferedWriter.<init>(Ljava/io/Writer;)V") {
        require(obj(1).kind=="java/io/FileWriter" && !obj(1).value.empty(),"writer not open");
        obj(0).aux=obj(1).value;
        return 0;
    }
    if(sig.starts_with("java/io/BufferedWriter.")) {
        auto& dst=obj(0);
        require(!dst.aux.empty(),"closed writer");
        if(sig=="java/io/BufferedWriter.write(Ljava/lang/String;)V") dst.value+=obj(1).value;
        else if(sig=="java/io/BufferedWriter.newLine()V") dst.value+='\n';
        else if(sig=="java/io/BufferedWriter.close()V") {
            screen.deviceReport=dst.value;
            dst.aux.clear();
            std::cout<<"VFS AndroidDevConfig.bin RAM bytes="<<dst.value.size()<<"\n";
        } else throw Unsupported(sig);
        require(dst.value.size()<=65536,"device report limit");
        return 0;
    }
    return std::nullopt;
}

void Android::lifecycle(u32 width,u32 height) {
    require(assets && classes1 && classes2 && !screen.game && width && height,"invalid activity state");
    const string root=gameRoot;
    auto call=[&](const string& sig,Words args=Words{}) {return invokeDex(sig,args,0);};
    auto instance=[&](string type){return newRef({std::move(type),""},true);};
    screen.width=width;screen.height=height;
    video.current.height=int(height);
    for(auto dir:{dataDir+"/files",dataDir+"/cache",privateDir+"/files",privateDir+"/cache",obbDir,baseDir,baseDir+"/lib/arm64"}) {
        while(!dir.empty()) {
            directories.insert(dir);
            dir.resize(dir.rfind('/'));
        }
    }
    directories.insert("/");
    screen.game=instance(root+"Game");
    screen.view=instance(root+"GameGLSurfaceView");
    screen.surface=instance("android/view/Window");
    const auto weak=instance("java/lang/ref/WeakReference");
    instanceFields[weak]["referent"]=screen.game;
    dexStatics[root+"PackageUtils/AndroidUtils.a"]=weak;
    screen.renderer=instance(root+"GameRenderer");
    screen.manager=instance("android/view/WindowManager");
    screen.display=instance("android/view/Display");
    screen.gl=instance("javax/microedition/khronos/opengles/GL10");
    screen.config=instance("javax/microedition/khronos/egl/EGLConfig");
    dexStatics["java/lang/String.EMPTY"]=instance("java/lang/String");
    dexStatics["android/content/Context.guestResolver"]=instance("android/content/ContentResolver");
    dexStatics["android/provider/Settings$System.CONTENT_URI"]=newRef({"android/net/Uri","content://settings/system"},true);
    call(root+"installer/GameInstaller.<clinit>()V");
    call(root+"GLUtils/Device.<clinit>()V");
    auto& market=object(dexStatics.at(root+"installer/GameInstaller.marketPath")).value;
    require(market==obbDir,"installer path differs from expansion mount");
    std::cout<<"VFS installer marketPath="<<market<<"\n";
    dexStatics["java/util/concurrent/TimeUnit.SECONDS"]=newRef({"java/util/concurrent/TimeUnit","SECONDS"},true);
    for(auto [key,value]:std::map<string,string>{{"DISPLAY","SG Host"},{"HOST","local"},{"ID","sg-host"},
        {"TAGS","development"},{"TYPE","user"},{"USER","local"},{"$VERSION.CODENAME","REL"},
        {"$VERSION.INCREMENTAL","1"},{"$VERSION.SDK","28"}})
        dexStatics["android/os/Build"+string(key.starts_with('$')?"":".")+key]=newRef({"java/lang/String",value},true);
    dexStatics["android/os/Build.TIME"]=0;
    dexStatics[root+"Game.l"]=screen.game;
    dexStatics[root+"Game.B"]=instance("android/widget/RelativeLayout");
    auto barrels=instance("[I");
    arrays[barrels]=Words(4);
    dexStatics[root+"GLUtils/SUtils.k"]=barrels;
    dexStatics[root+"Game.w"]=newRef({"java/lang/String","2.9.9a"},true);
    dexStatics[root+"GLiveHTML/GLLiveActivity.t"]=newRef({"java/lang/String",""},true);
    dexStatics[root+"IGPFreemiumActivity.a"]=0;
    for(auto key:{"E","af","be","am","M","N","O"}) dexStatics[root+"Game."+key]=0;
    dexStatics[root+"Game.n"]=0;
    dexStatics[root+"Game.o"]=0;
    dexStatics[root+"Game.I"]=0;
    dexStatics[root+"Game.aV"]=0;
    dexStatics[root+"Game.aU"]=0;
    auto progress=instance("android/widget/ProgressBar");
    dexStatics[root+"Game.H"]=progress;
    instanceFields[progress]["visibility"]=8;
    dexStatics[root+"Game.J"]=0;
    dexStatics[root+"GameRenderer.memoryPollAfter"]=0;
    dexStatics[root+"Game.aW"]=u64(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    dexStatics[root+"Game.aX"]=elapsedRealtimeMs();
    dexStatics[root+"Game.aL"]=dexStatics.at("android/os/Build.CPU_ABI");
    dexStatics[root+"Game.aN"]=0;
    dexStatics[root+"Game.aP"]=0;
    dexStatics[root+"Game.aQ"]=0;
    dexStatics[root+"GameGLSurfaceView.a"]=width;
    dexStatics[root+"GameGLSurfaceView.b"]=height;
    for(auto [key,build]:std::map<string,string>{{"aI","MODEL"},{"aJ","MANUFACTURER"},{"aK","PRODUCT"}})
        dexStatics[root+"Game."+key]=call("java/lang/String.toLowerCase()Ljava/lang/String;",{dexStatics.at("android/os/Build."+build)});
    std::cout<<"ACTIVITY modeled Game.onCreate\n";
    call(root+"GameRenderer.<clinit>()V");
    call(root+"GameRenderer.<init>(Landroid/content/Context;L"+root+"GameGLSurfaceView;)V",{screen.renderer,screen.game,screen.view});
    call(root+"PackageUtils/JNIBridge.NativeInit()V");
    call(root+"GameRenderer.nativeCodeLoaded()V");
    require(call(root+"GameRenderer.isNativeCodeLoaded()Z")==1,"renderer code not marked loaded");
    std::cout<<"ACTIVITY modeled Game.onResume\n";
    call(root+"PackageUtils/JNIBridge.NativeOnResume()V");
    screen.resumed=true;
    screen.graphics=std::make_unique<Graphics>(width,height);
    screen.graphics->prepareMaterials(expansions.at(obbDir+"/"+string(ExpansionSet::mainName)));
    screen.graphics->clearAndVerify(true);
    dexStatics[root+"Game.aO"]=newRef({"java/lang/String",screen.graphics->query(0x1f01)},true);
    std::cout<<"ACTIVITY invoke surface creation\n";
    call(root+"GameRenderer.a(Ljavax/microedition/khronos/opengles/GL10;Ljavax/microedition/khronos/egl/EGLConfig;)V",
         {screen.renderer,screen.gl,screen.config});
    screen.ready=true;
    std::cout<<"ACTIVITY surface callback returned\n";
    call(root+"GameRenderer.a(Ljavax/microedition/khronos/opengles/GL10;II)V",
         {screen.renderer,screen.gl,width,height});
    require(!screen.deviceReport.empty() && expansions.size()==2 && !pendingException,"incomplete renderer setup");
    std::cout<<"LIFECYCLE init=ok resume=ok surface=ok resize=ok game_frame=not_run\n";
}

void Android::suspend() {
    require(screen.ready && screen.resumed,"unexpected suspend");
    const string root=gameRoot;
    invokeDex(root+"PackageUtils/AndroidUtils.onPause()V",{},0);
    screen.resumed=false;
    require(screen.monitors.empty() && !pendingException,"invalid pause state");
    std::cout<<"ACTIVITY paused\n";
}

void Android::resume() {
    require(screen.ready && !screen.resumed,"unexpected resume");
    invokeDex(string(gameRoot)+"PackageUtils/AndroidUtils.onResume()V",{},0);
    screen.resumed=true;
    std::cout<<"ACTIVITY resumed\n";
}

// The game's EditText callback delivers plain text to the original native
// method. No game-specific defaults or synthetic age/consent flags.
void Android::key(char c) {
    if(store.owner) {
        if(c==27) closeStore();
        return;
    }
    if(video.open()) {
        if(c==27) playMenuCue(video.activate({GraphicsMenu::Item::Back}));
        if(c=='\r') playMenuCue(video.activate({GraphicsMenu::Item::Apply}));
        return;
    }
    if(!keyboard.open) {
        if(desktopControl.input && c==27) {
            const auto state=ui();
            if(state.play && state.sub && state.menu && !state.tutorial && !state.dialog)
                cpu.call(0x30cd2900); // KeyHandler::backPressed
        }
        return;
    }
    auto& text=keyboard.text;
    if(c=='\r' || c==27) {
        if(c==27) text=keyboard.original;
        keyboard.open=false;
        keyboard.returned=true;
        auto value=newRef({"java/lang/String",text});
        std::cout<<format("KEYBOARD finish bytes={} cancelled={}\n",text.size(),c==27);
        invokeDex(string(gameRoot)+"GameRenderer.onKeyboardFinish(Ljava/lang/String;I)V",{value,0},0);
    } else if(c=='\b') {
        if(!text.empty()) {
            auto pos=text.size()-1;
            while(pos && (u8(text[pos])&0xc0)==0x80) --pos;
            text.resize(pos);
        }
    } else if(c>=32 && c<127 && text.size()<keyboard.limit &&
              (!keyboard.numeric || (c>='0' && c<='9'))) text.push_back(c);
}

// A tutorial card can be visible while its entry animation is still
// consuming touches. Latch exactly one user gesture on its Confirm button.
// No input is forwarded to another card or synthesized for notifications.
void Android::pointer(Touch action,u32 x,u32 y,u32 id) {
    auto& r=rewardInput;
    if(store.owner) {
        if(action==Touch::Down && store.finger==~0u) {
            store.finger=id;
            store.downX=x;store.downY=y;
            store.released=store.cancelled=false;
        }
        if(store.finger!=id) return;
        // A release can arrive several updates after the corresponding
        // press. Never use a cancelled or dragged gesture to buy a pack.
        const int slop=int(screen.width)/64;
        if(std::abs(int(x)-int(store.downX))>slop || std::abs(int(y)-int(store.downY))>slop)
            store.cancelled=true;
        if(action==Touch::Up) {
            store.released=!store.cancelled;
            store.finger=~0u;
            if(store.cancelled) x=y=0;
        }
        pointerNow(action,x,y,id);
        return;
    }
    const auto state=ui();
    if(auto cue=video.pointer(u32(action),id,int(u64(x)*2560/screen.width),int(u64(y)*1440/screen.height),
                              state.menu==GraphicsMenu::options && !state.dialog && kernels.contains("native.optionsRender"))) {
        playMenuCue(*cue);
        return;
    }
    const auto inside=[&] {
        const auto px=u64(x)*2560/screen.width,py=u64(y)*1440/screen.height;
        return px>=1210 && px<=2050 && py>=1070 && py<=1172;
    };
    if(r.finger==id) {
        if(action==Touch::Up) {
            r.finger=~0u;
            if(inside() && state.card() && r.phase==0) {
                r.id=id;r.phase=1;r.attempt=0;
                std::cout<<"REWARD confirm queued tip="<<state.tip<<"\n";
            }
        }
        return;
    }
    if(action==Touch::Down && inside() && state.card() && r.finger==~0u) {
        r.finger=id;
        return;
    }
    pointerNow(action,x,y,id);
}
void Android::advanceReward() {
    const auto state=ui();
    auto& r=rewardInput;
    const u64 now=GetTickCount64();
    if(!state.card()) {
        // Keep a gesture balanced even if a control was removed by the game.
        if(r.phase==2) pointerNow(Touch::Up,r.x,r.y,r.id);
        if(r.phase>=2) r.confirmed=true;
        r.phase=0;r.since=0;
        // Persist only once the game itself has advanced to the map lesson.
        // This flag is local to the profile and cannot issue a reward.
        if(r.confirmed && state.play && !state.sub && !state.dialog &&
           state.tutorial && state.depth==1 && state.tip==22 && state.reward==9) {
            auto& marker=preferences["\1SixGunsPC"]["tutorial.51.confirmed"];
            if(marker!="22") {
                marker="22";saveDirty=true;
                std::cout<<"REWARD confirmed=51 next=22 stored=true\n";
            }
            r.confirmed=false;
        }
        return;
    }
    if(!r.since) {r.since=now;r.confirmed=false;}
    if(r.phase==1 && now-r.since>=750) {
        r.x=(1630*screen.width+1280)/2560;
        r.y=(1110*screen.height+720)/1440;
        r.when=now;r.phase=2;++r.attempt;
        pointerNow(Touch::Down,r.x,r.y,r.id);
        std::cout<<"REWARD press attempt="<<r.attempt<<" age_ms="<<(now-r.since)<<"\n";
    } else if(r.phase==2 && now-r.when>=48) {
        pointerNow(Touch::Up,r.x,r.y,r.id);
        r.when=now;r.phase=3;
    } else if(r.phase==3 && now-r.when>=650) {
        // Retry only the same stable, already credited tutorial card.
        r.phase=r.attempt==1?1:0;
    }
}

void Android::pointerNow(Touch action,u32 x,u32 y,u32 id) {
    require(id<=1,"invalid touch ID");
    require(screen.resumed && screen.ready && x<screen.width && y<screen.height,"touch outside surface");
    if(desktopControl.input) {
        // Direct Game::OnPointer* for a real mouse gesture. The game owns UI
        // hit testing, drag capture, lottery and puzzle rules. Its native
        // viewport can differ from the desktop surface (including XeSS).
        const auto app=cpu.load<u64>(0x319bead0);
        if(!app || !cpu.load<u32>(0x319bea14) || cpu.load<u32>(0x319bea10)) return;
        const auto table=cpu.load<u64>(app);
        const u64 slot=action==Touch::Down?0x98:action==Touch::Move?0x90:0xa0;
        const auto callback=cpu.load<u64>(table+slot);
        require(callback==(action==Touch::Down?0x30aea584:action==Touch::Move?0x30aea630:0x30aea6dc),
                "unexpected game pointer callback");
        const auto [surfaceW,surfaceH,gameW,gameH]=cpu.load<std::array<u32,4>>(0x319a304c);
        if(!surfaceW || !surfaceH || !gameW || !gameH) return;
        const auto px=u32(float(gameW)/surfaceW*x),py=u32(float(gameH)/surfaceH*y);
        if(desktopControl.trace)
            std::cout<<format("PC pointer={} x={} y={} id={}\n",u32(action),px,py,id);
        cpu.call(callback,{app,id,px,py});
        return;
    }
    // Game.onTouchEvent maps each contact to (1 for down, 0 for up, 2 for move, X, Y, ID).
    std::cout<<format("INPUT touch={} x={} y={} id={}\n",action==Touch::Down?"down":action==Touch::Move?"move":"up",x,y,id);
    invokeDex(string(gameRoot)+"GameGLSurfaceView.nativeOnTouch(IIII)V",{static_cast<u32>(action),x,y,id},0);
}

// Reloading can recreate an already confirmed card. Only end the exact
// single-entry tutorial stack recorded by advanceReward. No synthetic input
// may reach a claim or notification dialog during restoration.
bool Android::restoreReward() {
    if(rewardInput.restored || rewardInput.finger!=~0u || rewardInput.phase) return false;
    const auto prefs=preferences.find("\1SixGunsPC");
    if(prefs==preferences.end()) return false;
    const auto marker=prefs->second.find("tutorial.51.confirmed");
    if(marker==prefs->second.end() || marker->second!="22") return false;
    const auto state=ui();
    if(!state.card() || !state.complete) return false;
    const auto play=cpu.load<u64>(0x319bef08);
    const auto menu=cpu.load<u64>(cpu.load<u64>(0x319bef20)+0x78);
    rewardInput.restored=true;
    // Restore the consumed notification offer for this session. Let the
    // quest script start lesson 22 so the first map tap reaches that lesson.
    cpu.call(0x30bdeb40,{play,0}); // SetNotificationsPopupEnabled(false)
    cpu.call(0x30c622d4,{menu});   // Menu_Tutorial::ClearStack
    cpu.call(0x30c6211c,{play});   // GS_GamePlay::EndShowingTutorials
    std::cout<<"REWARD resume notification_offer="<<int(cpu.load<u8>(play+0x3ac))
             <<"\nREWARD restore previous=51 ended="<<!ui().tutorial<<"\n";
    return true;
}

// The loading spinner draws two quads. Continue running every callback
// and submitting all commands, without a DXGI vsync wait for every update.
bool Android::present(void* window,u32 draws) {
    if(restoreReward()) {
        screen.graphics->finishFrame();
        return false;
    }
    if(draws==2) {
        const auto now=GetTickCount64();
        if(lastSpinner && now-lastSpinner<33) {
            screen.graphics->finishFrame();
            ++merged;
            return false;
        }
        lastSpinner=now;
    } else lastSpinner=0;
    screen.graphics->present(window);
    return true;
}
// A dedicated virtual touch, read ONLY by PlayerCtrl::UpdateFreeCamera.
// It never enters the HUD touch list or steals a WASD/fire contact.
// The engine interpolates floats and computes successive differences.
// Keeping the same pointer and unbounded coordinates means a long sweep
// needs no lifted/recentered finger. Set both points on every new stroke.
void Android::relativeView(bool live,int dx,int dy) {
    auto& v=viewFeed;
    if(!live || !hasViewFeed()) {v.moving=false;return;}
    if(!v.contact) v.contact=allocate(128);
    if(!v.moving) {
        ++v.runs;
        v.x=0;v.y=0;
        cpu.store<std::array<float,2>>(v.contact+8,{0,0});
        cpu.store<u32>(v.contact+4,2); // Touch::Move
    }
    v.moving=true;
    constexpr float sensitivity=0.16f;
    v.x+=float(dx)*sensitivity;
    v.y+=float(dy)*sensitivity;
    cpu.store<std::array<float,2>>(v.contact+16,{v.x,v.y});
}

// Snapshot at a completed game frame. All addresses are for the checked
// 2.9.9a image. Read state on the emulation thread, never from the HWND.
Android::Ui Android::ui() const {
    Ui s{};
    s.shopping=store.owner!=0;
    try {
        const auto game=cpu.load<u64>(0x319bef10),play=cpu.load<u64>(0x319bef08),
                   current=cpu.load<u64>(0x319c86f0),menus=cpu.load<u64>(0x319bef20),
                   popup=cpu.load<u64>(0x319bef28),level=cpu.load<u64>(0x319c4088);
        if(current) s.state=cpu.load<u64>(current);
        if(game) s.complete=cpu.load<u8>(game+0xca8);
        if(popup) s.dialog=cpu.load<u8>(popup+0x60);
        if(level) s.paused=cpu.load<u8>(level+0x350) && !cpu.load<u8>(level+0x351);
        if(menus) {
            const auto idx=cpu.load<u32>(menus+0x50);
            const auto data=cpu.load<u64>(menus+0x38),end=cpu.load<u64>(menus+0x40);
            if(idx<256 && data && end>data && (end-data)/8>idx) {
                auto p=cpu.load<u64>(data+8*idx);
                if(p) s.menu=cpu.load<u64>(p);
            }
        }
        if(play && current==play) {
            s.play=true;
            s.sub=cpu.load<u32>(play+0x174);
            s.cinema=cpu.load<u8>(play+0x58);
            s.reward=cpu.load<u32>(play+0x374);
            s.tutorial=cpu.load<u8>(play+0x379);
            if(s.tutorial && menus) {
                const auto panel=cpu.load<u64>(menus+0x78);
                if(panel && cpu.load<u64>(panel)==0x31901c10) {
                    s.depth=cpu.load<u32>(panel+0x38);
                    if(s.depth && s.depth<=5) s.tip=cpu.load<u32>(panel+0x24+4*(s.depth-1));
                }
            }
            s.pad=cpu.load<u8>(play+0x37a);
            s.rotate=cpu.load<u8>(play+0x386);
            s.menus=cpu.load<u8>(play+0x380);
        }
    } catch(const std::runtime_error&) { return {}; }
    return s;
}
void Android::frame(bool desktop) {
    require(screen.resumed && screen.ready && screen.graphics,"renderer not ready");
    video.drawn=false;
    if(desktopControl.input) pcFrame();
    const auto page=(video.open() || video.current.xess || video.current.xessFg)?ui():Ui{};
    if(video.open() && page.menu!=GraphicsMenu::options) video.cancel();
    screen.graphics->configure(video.current,page.menu?page.menu:page.state,&video);
    // pointer() queues reward presses for both windowed and offscreen runs.
    if(desktop || rewardInput.phase || rewardInput.since) advanceReward();
    const auto before=drawCount();
    const string root=gameRoot;
    auto& pending=instanceFields[screen.view];
    if(pending.contains("immersiveAction") && GetTickCount64()>=pending.at("immersiveUntil")) {
        auto runnable=pending.at("immersiveAction");
        pending.erase("immersiveAction");
        invokeDex(root+"GLUtils/LowProfileListener$1.run()V",{runnable},0);
    }
    // Only the checked 2.9.9a image has this layout. OnUpdate draws the
    // PREVIOUS step, then accumulates elapsed time and runs FrameUpdate.
    // Use its one-shot render skip only when there is no pending new pose.
    // Never change the update interval, game time, pause or slow-motion flags.
    u64 game=0;
    bool skip=false;
    if(desktop && cpu.linkedImage()) {
        const auto state=ui();
        if((state.world() || state.cinematicScene()) && !editing()) game=cpu.load<u64>(0x319bef10);
        bool active=false;
        u32 tick=0,age=0,pendingMs=0;
        if(game && !cpu.load<u32>(game+0xcd4) && !cpu.load<u32>(game+0xcd8)) {
            tick=cpu.load<u32>(game+0xccc);
            pendingMs=cpu.load<u32>(game+0xcb0);
            const auto now=dexStatics.at(root+"Game.aW")+(elapsedRealtimeMs()-dexStatics.at(root+"Game.aX"));
            age=u32(now)-cpu.load<u32>(game+0xcbc);
            active=age<80 && pendingMs<=40 && cpu.load<u32>(game+0xcb8)==40;
        }
        skip=screen.graphics->startScene(active,tick,age,pendingMs!=0,state.cinematicScene());
        if(skip) cpu.store<u32>(game+0xcd4,1);
    }
    invokeDex(root+"GameRenderer.a(Ljavax/microedition/khronos/opengles/GL10;)V",
              {screen.renderer,screen.gl},0);
    require(screen.monitors.empty(),"held frame monitor");
    if(store.owner && (store.owner!=cpu.load<u64>(0x319c86f0) || !cpu.load<u8>(store.owner+0xe)))
        closeStore();
    // Let UpdateUI finish dispatching the old button before rebuilding the
    // calendar layout with its original active-member caption.
    else if(store.refresh) populateStore(store.page);
    if(renderedMenu) finishDesktopMenu();
    if(desktop && cpu.linkedImage()) {
        if(skip && cpu.load<u32>(0x319bef10)==game && cpu.load<u32>(game+0xcd4)==1)
            cpu.store<u32>(game+0xcd4,0);
        screen.graphics->finishScene(skip && drawCount()==before);
    }
    if(drawCount()!=before) screen.graphics->finishDisplay(video);
    // A replay with no swap chain never calls present().
    if(!desktop && !profile.empty() && drawCount()!=before) restoreReward();
    if(!desktop || drawCount()==before) screen.graphics->finishFrame();
    std::cout<<"FRAME callback=returned presented=no\n";
}
}

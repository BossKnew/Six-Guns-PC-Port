#pragma once
#include "archive.hpp"
#include "elf.hpp"
#include "dex.hpp"
#include "graphics.hpp"
#include "display.hpp"
#include "presentation.hpp"
#include "pc_input.hpp"
#include <deque>
#include <set>
#include <future>

namespace sg {
class Playback;
class Android {
    friend struct MotionBenchmark;
    using Words=std::vector<u64>;
    Cpu cpu;
    PcController desktopControl;
    u64 pcDispatch(string_view name,u64 original);
    void pcTick(u64 ctrl);
    void pcFrame();
    void pcRelease();
    void pcActions(PcInput::Sample input);
    u64 drawDesktopMenu(u64 original,u64 menu,u32 x,u32 y);
    void playMenuCue(GraphicsMenu::Cue cue);
    void finishDesktopMenu();
    struct LocalStore {
        struct Offer {u32 product{},amount{},points{},days{};};
        std::array<Offer,6> offers{};
        u64 owner{},menu{};
        int page=-1;
        u32 finger=~0u,downX{},downY{};
        bool refresh=false,promotion=false,cancelled=false,released=false;
    } store;
    u64 storeOffers{},buyLabel{};
    void populateStore(int category);
    void closeStore();
    bool storeAward(u32 product);
    u64 renderedMenu{};
    std::map<std::wstring,u64,std::less<>> menuLabels;
    // FontMgr's sprite count, font tables and character map (0x08..0x2b).
    // The dynamic glyph provider and animation scales stay with the game.
    using FontTables=std::array<u32,9>;
    u64 menuFontManager{};
    std::optional<FontTables> latinFonts;
    struct CjkFont {
        u64 library{},source{},mapping{};
        bool traditional=false;
    } cjk;
    void loadFontLanguage(u64 manager,u32 id);
    u64 lastSpinner{},merged{};
    struct Native {
        u64 original{},gate{},calls{},checks{},units{};
        bool disabled=false,candidate=false;
        unsigned threshold=16;
        unsigned arcSlot=0;
    };
    std::map<string,Native> kernels;
    u64 storeService(const string&,Native&);
    // Addresses of std::map nodes are stable. Index once after relocation.
    std::vector<Native*> nativeByGate;
    struct Dsp;
    struct Decoder;
    std::shared_ptr<Decoder> decoder;
    bool decoderReady() const;
    void waitDecoder();
    u64 decodeFrame(Native&);
    std::shared_ptr<Dsp> dsp;
    void bindCalls(u64);
    u64 substitute(string_view,u64);
    u64 accelerated(const string&,Native&);
    void logKernels();
    std::filesystem::path profile;
    string lastDigest;
    bool saveDirty=false;
    std::future<void> writing;
    bool asyncCommit=false;
    struct RewardInput {
        u32 finger=~0u,id{},phase{},attempt{},x{},y{};
        u64 since{},when{};
        bool confirmed=false,restored=false;
    } rewardInput;
    void advanceReward();
    bool restoreReward();
    struct ViewFeed {
        u64 contact{},samples{},runs{};
        float x{},y{};
        bool enabled{},moving{};
    } viewFeed;
    u64 monoPan{};
    struct Keyboard {
        bool open=false,returned=false,numeric=false;
        u32 limit=0;
        string original,text;
    } keyboard;
    std::deque<Module> modules;
    std::map<string,u64,std::less<>> imports;
    // SVC slots are contiguous. References must survive nested resolutions.
    std::deque<string> gates;
    std::map<string,u64> counts;
    // Bounded, exact-size recycling of transient objects on the emulation thread.
    std::array<std::vector<u64>,16> smallFree;
    u64 smallHits=0;
    bool bulkRecycle=true;
    u64 bulkReturns=0;
    void returnExtent(u64 addr,u64 size);
    void flushSmall();
    std::vector<std::array<u64,3>> destructors;
    // Match every free range by address for coalescing, and by size for best fit.
    std::map<u64,u64> freeByAddress;
    std::set<std::pair<u64,u64>> freeBySize;
    void addFree(u64 addr,u64 bytes);
    void removeFree(u64 addr);
    void consumeFree(decltype(freeBySize)::iterator extent,u64 bytes);
    void deallocate(u64 addr);
    u64 resizeAllocation(u64 addr,u64 bytes);
    static constexpr u64 heap=0x40000000, capacity=384ull<<20, growth=32ull<<20;
    // Every allocation begins on a 16-byte boundary. Lazily create a size
    // table for each occupied MiB to avoid allocating/hash-walking hundreds
    // of thousands of host nodes in guest save and load callbacks. Only
    // the owner thread may mutate this index. Free extents stay unchanged.
    struct AllocationIndex {
        static constexpr u64 region=1ull<<20;
        static_assert(capacity<0xffffffff && capacity%region==0);
        std::array<std::unique_ptr<u32[]>,capacity/region> entries{};
        size_t count{};
        u32* find(u64 addr) const {
            const auto offset=addr-heap;
            if(offset>=capacity || (offset&15)) return nullptr;
            const auto& page=entries[offset/region];
            if(!page) return nullptr;
            auto p=page.get()+(offset%region)/16;
            return *p?p:nullptr;
        }
        bool insert(u64 addr,u64 bytes) {
            const auto offset=addr-heap;
            if(offset>=capacity || (offset&15) || bytes>capacity-offset) return false;
            auto& page=entries[offset/region];
            if(!page) page=std::make_unique<u32[]>(region/16);
            auto& record=page[(offset%region)/16];
            if(record) return false;
            record=u32(bytes+1); // zero-sized allocations must remain live
            ++count;
            return true;
        }
        bool matches(u64 addr,u64 bytes) const {
            auto p=find(addr);
            return p && *p-1==bytes;
        }
        void erase(u32* record) { *record=0; --count; }
        size_t size() const {return count;}
    } allocations;
    u64 mappedEnd=heap, highWater=heap, reusedBytes=0,liveBytes=0,peakLive=0,vm{},env{};
    struct Object { string kind,value,aux{},aad{}; std::shared_ptr<Playback> output{}; };
    using Ref=std::shared_ptr<Object>;
    Ref pendingException;
    std::map<u64,Ref> refs;
    std::vector<std::vector<u64>> locals{1};
    std::map<string,u64> methods;
    std::map<u64,string> methodNames;
    std::map<u64,std::pair<string,string>> fieldNames;
    std::optional<Dex> classes1,classes2;
    std::map<string,u64> registered;
    u64 application{},appLoader{};
    u64 mainLooper{};
    u64 appInfo{},apksource{},nativeDir{};
    const string pkg="com.gameloft.android.ANMP.GloftSXHM";
    std::map<string,string> directLibs;
    Bytes nativeBytes(const string& name) const;
    const string baseDir=string("/data/app/")+pkg;
    const Zip* assets{};
    std::map<string,string,std::less<>> achievementIds;
    const string obbDir=string("/storage/emulated/0/Android/obb/")+pkg;
    std::map<string,Bytes> expansions;
    const string dataDir=string("/storage/emulated/0/Android/data/")+pkg;
    const string privateDir=string("/data/data/")+pkg;
    string cwd="/";
    std::set<string> directories;
    struct Directory {std::vector<std::pair<string,u8>> entries;size_t next=0;};
    std::map<u64,Directory> openDirectories;
    using RamFile=std::shared_ptr<Buffer>;
    std::map<string,RamFile> transientFiles;
    struct NativeReader {
        Bytes data;
        u64 position=0;
        bool eof=false,stream=false;
        RamFile memory{};
        bool readable=true,writable=false,append=false,error=false;
        bool pendingWrite=false;
        Bytes contents() const {return memory?Bytes(*memory):data;}
    };
    std::map<u64,NativeReader> readers;
    string guestPath(string_view) const;
    std::optional<u64> nativeIo(const string&);
    std::map<u64,u64> filePosition;
    struct ByteView { u64 position,limit; bool little; };
    std::map<u64,ByteView> byteViews;
    std::map<u64,Words> arrays;
    std::map<string,u64> dexCalls;
    std::map<u64,std::set<string>> sets;
    struct Input { Bytes data; u64 position; u64 zip; u64 parcel{}; };
    std::map<u64,Input> inputs;
    std::set<string> cacheDirs;
    struct CachedFile { string bytes; bool readOnly=false; };
    using FileRef=std::shared_ptr<CachedFile>;
    std::map<string,FileRef> cacheFiles;
    std::map<u64,FileRef> cacheWrites;
    std::map<u64,u64> fileDescriptors;
    struct OpenFile { FileRef file; u64 position{}; };
    std::map<u32,std::shared_ptr<OpenFile>> descriptors;
    std::map<u64,u32> parcels;
    std::map<u64,u64> fdOwners;
    u32 nextFd=40;
    std::map<u64,u64> eventCounters;
    struct Watch {u32 mask;u64 data;u32 delivered=0;};
    std::map<u64,std::map<u64,Watch>> pollers;
    u64 descriptorCall(const string&,const Words&);
    std::map<u64,u64> enumerations;
    struct JsonMap {
        std::map<string,u64> values;
        std::vector<string> keys;
    };
    std::map<u64,JsonMap> jsonMaps;
    std::map<u64,std::pair<u64,size_t>> keyIterators;
    u64 jsonCall(const string&,const Words&);
    std::set<u64> openZips;
    std::set<u64> randomStreams;
    u64 streamCount{},streamBytes{};
    u64 zipCall(const string&,const Words&);
    u64 fileCall(const string&,const Words&);
    u64 nio(const string&,const Words&);
    u64 newRef(Object,bool global=false);
    u64 alias(Ref,bool global=false);
    Object& object(u64);
    u64 javaCall(unsigned slot,u64 target,u64 method,u64 data);
    u64 javaArg(unsigned form,u64 data,unsigned index);
    u64 security(const string&,u64,const std::function<u64(unsigned)>&);
    u64 jni(unsigned slot);
    const Dex* dexFor(string_view) const;
    u64 executeDex(const DexMethod&,const Words&,unsigned depth=0);
    static constexpr auto gameRoot="com/gameloft/android/ANMP/GloftSXHM/";
    // Keep Java Locale and the native device getters consistent on first
    // launch. The game manages the language selected in an existing save.
    struct DeviceLocale {
        static constexpr auto name="en_US",language="en",country="US",iso3="eng";
    };
    struct Activity {
        u64 game{},view{},renderer{},display{},manager{},gl{},config{},surface{};
        u32 width{},height{};
        std::map<u64,u32> latches;
        std::map<u64,u32> monitors;
        bool ready{},resumed{};
        string deviceReport;
        std::unique_ptr<Graphics> graphics;
        Presentation ui;
    } screen;
    std::optional<u64> displayApi(const string&,const Words&);
    std::optional<u64> activityApi(const string&,const Words&);
    u64 nativeMethod(const DexMethod&,const Words&);
    u64 invokeDex(const string&,const Words&,unsigned depth);
    u64 dexBudget=5000000;
    std::map<string,u64> dexStatics;
    std::map<string,std::map<string,string>> preferences;
    std::map<u64,std::map<string,u64>> instanceFields;
    std::vector<Ref> activityCallbacks,componentCallbacks;
    u64 resolve(string_view,bool weak=false,unsigned kind=2);
    u64 allocate(u64 size,u64 align=16);
    u64 copyString(string_view text);
    u64 dispatch(u64);
    u64 invoke(const string&);
    struct Mutex { unsigned type; unsigned depth; u64 owner=0; };
    std::unordered_map<u64,Mutex> mutexes;
    std::map<u32,u64> tlsDestructors;
    enum class Wait { Ready,Mutex,Join,Event,Condition,Sleep,Stopped,Decode };
    struct Task {
        Cpu::Registers registers;
        u64 tls=Cpu::tls,stack=0,stackSize=0,entry=0,argument=0,result=0;
        bool detached=false,started=false;
        u64 waitKey=0,deadline=0;
        Wait waiting=Wait::Ready;
        u64 cond=0;
        bool timedOut=false;
        std::map<u32,u64> values;
        u64 jniEnv=0;
        Ref exception;
        std::vector<std::vector<u64>> frames{1};
        string name;
    };
    static constexpr u64 mainId=Cpu::tls+0x200;
    std::map<u64,Task> tasks;
    u64 running=mainId,tlsBase=Cpu::tls,envTable=0;
    unsigned switched=0,created=0,exited=0;
    bool schedule(bool finished);
    u64 spawn(u64 out,u64 attr,u64 entry,u64 arg);
    u64 park(Wait,u64 key,u64 timeout=0,bool retry=true);
    void detachEnv();
    u32 nextKey=1;
    u64 threadCall(const string&);
    void constructors(Module&);
    void setupJNI();
    Module& open(string name,u64 bias,Bytes b);
public:
    Android();
    void startDirect(const Zip& apk,const ExpansionSet& files);
    ~Android();
    bool reportApis=false,playAudio=false,muteAudio=false;
    GraphicsMenu video;
    void usePcInput(PcInput& input,bool trace=false) {desktopControl.input=&input;desktopControl.trace=trace;}
    void lifecycle(u32 width,u32 height);
    void suspend();
    void resume();
    void loadProfile(const std::filesystem::path& file);
    void checkpoint();
    void useAsyncCommit() {asyncCommit=true;}
    void finishCommit() {if(writing.valid()) writing.get();}
    void frame(bool desktop=false);
    struct Ui {
        u64 state{},menu{};
        u32 sub{},reward{},tip=~0u,depth{};
        bool play{},cinema{},tutorial{},pad{},rotate{},menus{},paused{},dialog{},complete{},shopping{};
        bool operator==(const Ui&) const=default;
        bool card() const {
            return play && state==0x319045f0 && !sub && !menu && !cinema && !dialog &&
                   tutorial && depth==1 && tip==51 && reward==9;
        }
        bool world() const {
            return play && state==0x319045f0 && !sub && !menu && !cinema && !paused && !shopping &&
                   !dialog && !tutorial && rotate && (complete || reward==1);
        }
        bool pcLesson() const;
        bool pcWorld() const {
            return play && state==0x319045f0 && !sub && !menu && !cinema && !paused &&
                   !shopping && !dialog && (tutorial?pcLesson():(pad || (complete && rotate)));
        }
        // A live camera track may run before input is enabled or the
        // tutorial has finished. This gate never grants control to the user.
        bool cinematicScene() const {
            return play && state==0x319045f0 && cinema && !sub && !menu && !paused && !dialog && !tutorial && !shopping;
        }
        string describe() const {
            return format("state={:x} menu={:x} sub={} play={} cinema={} tutorial={} pad={} rotate={} menus={} paused={} dialog={} done={} reward={:x} tip={} depth={}",
                state,menu,sub,play,cinema,tutorial,pad,rotate,menus,paused,dialog,complete,reward,int(tip),depth);
        }
    };
    Ui ui() const;
    bool hasViewFeed() const {return cpu.linkedImage() && viewFeed.enabled;}
    void relativeView(bool live,int dx,int dy);
    u64 viewSamples() const {return viewFeed.samples;}
    u64 viewRuns() const {return viewFeed.runs;}
    u32 surfaceWidth() const {return screen.width;}
    u32 surfaceHeight() const {return screen.height;}
    u32 readPixel(u32 x,u32 y) {return screen.graphics->readPixel(x,y);}
    void writeSamples(std::ostream&,const std::map<u64,u32>&,string_view) const;
    void drain() {screen.graphics->finishFrame(true);}
    bool editing() const {return keyboard.open;}
    const string& editText() const {return keyboard.text;}
    void key(char c);
    void pcMapWheel(int delta);
    enum class Touch : u32 {Up=0,Down=1,Move=2};
private:
    void pointerNow(Touch,u32,u32,u32);
public:
    void pointer(Touch action,u32 x,u32 y,u32 id=0);
    int storePage() const {return store.page;}
    void cancelClick() {video.origin=video.pressed={};store.cancelled=true;store.released=false;}
    void pointer(bool down,u32 x,u32 y) {pointer(down?Touch::Down:Touch::Up,x,y);}
    bool present(void* window,u32 draws);
    u64 mergedPresents() const {return merged;}
    void onCancel(std::function<bool()> fn) {cpu.cancelled=std::move(fn);}
    u32 drawCount() const {return screen.graphics->drawCount();}
    u32 characterDrawCount() const {return screen.graphics->characterDrawCount();}
    Graphics::XeStats xeStats() const {return screen.graphics->xeStats();}
    u64 motionFrames() const {return screen.graphics->motionFrames();}
};
}

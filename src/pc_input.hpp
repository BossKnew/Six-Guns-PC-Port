#pragma once
#include "base.hpp"
#include <mutex>
#include <utility>

namespace sg {
// One producer (the window thread), one consumer (the simulation). No window
// pointers or game objects cross the boundary. Keep taps between two 40ms ticks.
class PcInput {
public:
    enum Button : u32 {
        Forward=1, Left=2, Back=4, Right=8, Fire=16, Aim=32, Reload=64,
        Roll=128, Use=256, Horse=512, Next=1024, Prev=2048, Gallop=4096,
        Grenade=8192, Map=16384, Pause=32768, Bag=65536,
        Turn=262144, Item=524288, Bash=2097152
    };
    static constexpr u32 directions=Forward|Left|Back|Right;
    static constexpr u32 menus=Map|Pause|Bag;
    struct Sample {
        u32 held{},pressed{},generation{};
        std::int64_t dx{},dy{};
        int detent{};
        bool zoom{};
        bool down(u32 b) const {return ((held|pressed)&b)!=0;}
        bool hit(u32 b) const {return (pressed&b)!=0;}
    };
    static constexpr u32 button(unsigned key) {
        switch(key) {
            case 'W':return Forward; case 'A':return Left;
            case 'S':return Back; case 'D':return Right;
            case 1:return Fire; case 2:return Aim; // VK_LBUTTON / VK_RBUTTON
            case 'R':return Reload; case 32:return Roll;
            case 'E':return Use; case 'F':return Horse;
            case 'Q':return Next; case 'G':return Grenade;
            case 16:return Gallop; case 'M':return Map;
            case 27:return Pause; case 'I':return Bag;
            case 'T':return Turn; case 'H':return Item;
            case 'V':return Bash;
            default:return 0;
        }
    }
    bool key(unsigned keyCode,bool down) {
        const auto b=button(keyCode);
        if(!b) return false;
        std::lock_guard lock(mutex);
        if(down) {
            pending.pressed|=b&~pending.held;
            pending.held|=b;
        } else pending.held&=~b;
        return true;
    }
    void wheel(int delta,bool adjustView=false) {
        std::lock_guard lock(mutex);
        if(adjustView!=zoom) scroll=0;
        zoom=adjustView;
        scroll=std::clamp(scroll+std::clamp(delta,-720,720),-720,720);
    }
    void motion(int dx,int dy) {
        std::lock_guard lock(mutex);
        // Raw Input reports distance, not stick velocity. Sum every packet
        // between ticks, including large reports and changes of direction.
        pending.dx+=dx;
        pending.dy+=dy;
    }
    Sample peek() {
        std::lock_guard lock(mutex);
        return pending;
    }
    void cursor(bool visible) {
        std::lock_guard lock(mutex);
        browsing=visible;
    }
    bool cursor() {
        std::lock_guard lock(mutex);
        return browsing;
    }
    // Keep menu events until the frame boundary, outside PlayerCtrl::Update.
    Sample sample(bool scope=false) {
        std::lock_guard lock(mutex);
        auto s=pending;
        pending.pressed&=menus;
        s.pressed&=~menus;
        pending.dx=pending.dy=0;
        // Use every full notch for a continuous zoom. No leftover scope
        // movement may turn into a weapon switch after releasing RMB.
        s.detent=(scope || zoom)?scroll/120:std::clamp(scroll/120,-1,1);
        s.zoom=zoom;
        scroll=scope && !s.down(Aim)?0:scroll-120*s.detent;
        return s;
    }
    void cancel() {
        std::lock_guard lock(mutex);
        const auto generation=pending.generation+1;
        pending={};pending.generation=generation;scroll=0;
    }
private:
    std::mutex mutex;
    Sample pending{};
    int scroll{};
    bool browsing{},zoom{};
};

// The game's looping locomotion clips discard one horizontal delta at the
// wrap. Share the preceding travel over that step too, before collisions.
struct PcStride {
    using Delta=std::array<float,2>;
    u64 clip{};
    u32 tick{},keys{},time{},loop{},count{};
    Delta heading{};
    float distance{};
    bool adjust(Delta& delta,u64 animation,u32 update,u32 directions,u32 previous,u32 now,
                u32 first,u32 end,u32 loops,bool reset);
};

// Owned by Android on the game thread. No persistent guest object is replaced.
struct PcController {
    PcInput* input{};
    PcStride stride{};
    u64 ctrl{},actor{},stick{},hw{},scratch{},listener{},textPack{};
    struct CameraReturn {
        u64 manager{},params{};
        u32 tick{};
        float fov{};
    } returning;
    int mapScroll{};
    u32 held{},generation{},minFire{},ticks{},reads{},handDraws{},accepted=~0u;
    PcInput::Sample step{};
    bool consumed{},trace{},usable{},cursor{},mountable{},riding{},scoped{},turret{},readingWalk{};
};
}

#pragma once
#include "base.hpp"

namespace sg {
enum class AntiAliasing { Off, FXAA, SMAA };
// Video preferences belong to the PC installation, independent of offline.sav.
struct DisplaySettings {
    static constexpr std::array heights{720,900,1080,1440,2160};
    static constexpr std::array filters{1,2,4,8,16};
    static constexpr std::array aaModes{AntiAliasing::Off,AntiAliasing::FXAA,AntiAliasing::SMAA};
    int height=1440,fps=60,anisotropy=16;
    bool vsync=true,fullscreen=false;
    AntiAliasing aa=AntiAliasing::SMAA;
    // Index 0 keeps the user's independent AA selection. The remaining
    // values are stable on disk and resolved to SDK enums by the renderer.
    static constexpr std::array scales{0,3,2,1}; // Off → Performance → Balanced → Quality
    int xess=0;
    bool xessFg=false;
    bool enhancedShading=true;
    bool enhancedShadows=true;
    int width() const {return height*16/9;}
    bool operator==(const DisplaySettings&) const=default;
    static DisplaySettings readFile(const std::filesystem::path&);
    bool writeFile(const std::filesystem::path&) const;
};

// All interactions run on the game thread. Coordinates refer to a 16:9
// reference frame, independent of DPI, back buffer and window dimensions.
struct GraphicsMenu {
    static constexpr u64 options=0x318ff190;
    enum class Panel {Options,Display,Graphics};
    enum class Item {None,OpenDisplay,OpenGraphics,Back,Defaults,Apply,Resolution,Vsync,Fullscreen,Limit,SR,FG,AA,Filter,Shading,Shadows};
    enum class Cue {None,Confirm,Back};
    struct Hit {
        Item item=Item::None;
        int direction=1;
        bool operator==(const Hit&) const=default;
    };
    struct Row {
        Item item;
        int y;
        string_view caption;
    };
    static constexpr Row displayRows[]={
        {Item::Resolution,380,"Resolution"},
        {Item::Vsync,580,"Vertical Sync"},
        {Item::Fullscreen,780,"Fullscreen"},
        {Item::Limit,980,"Frame Rate Limit"}
    };
    static constexpr Row graphicsRows[]={
        {Item::SR,300,"XeSS Super Resolution"},
        {Item::FG,440,"XeSS Frame Generation"},
        {Item::AA,580,"Anti-Aliasing"},
        {Item::Filter,720,"Anisotropic Filtering"},
        {Item::Shading,860,"Enhanced Shading"},
        {Item::Shadows,1000,"Enhanced Shadows"}
    };
    static constexpr string_view displayTitle="DISPLAY",graphicsTitle="GRAPHICS";
    static constexpr string_view defaults="RESTORE DEFAULTS",apply="APPLY";
    static constexpr string_view qualities[]={"Off","Quality","Balanced","Performance"};
    static_assert(std::size(qualities)==DisplaySettings::scales.size());
    static constexpr int menuLeft=900,menuRight=1660,menuTop=1040,menuBottom=1283;
    static constexpr int controlX=1650,arrowOffset=248;
    static constexpr int leftX=controlX-arrowOffset,rightX=controlX+arrowOffset;
    // Leave room for each arrow, its shadow, pressed offset and a text gutter.
    static constexpr int valueWidth=rightX-leftX-2*52;
    static constexpr bool toggle(Item item) {
        return item==Item::Vsync || item==Item::Fullscreen;
    }
    DisplaySettings current,draft;
    Panel panel=Panel::Options;
    bool applied=false;
    bool srAvailable=true,fgAvailable=true;
    bool disabled(Item item) const {
        return item==Item::None || (item==Item::FG && (!fgAvailable || draft.fps!=60)) ||
               (item==Item::SR && !srAvailable) || (item==Item::AA && draft.xess && srAvailable);
    }
    bool open() const {return panel!=Panel::Options;}
    std::span<const Row> rows() const {
        if(panel==Panel::Display) return displayRows;
        if(panel==Panel::Graphics) return graphicsRows;
        return {};
    }
    Hit pressed{};
    u32 finger=~0u;
    Hit origin{};
    Hit hit(int x,int y) const;
    string value(Item) const;
    Cue activate(Hit);
    // nullopt passes the event to the original menu. A consumed press,
    // drag or cancelled release stays silent.
    std::optional<Cue> pointer(u32 action,u32 id,int x,int y,bool available);
    void cancel();
};
}

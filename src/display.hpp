#pragma once
#include "base.hpp"

namespace sg {
enum class AntiAliasing { Off, FXAA, SMAA };
// Video preferences belong to the PC installation, independent of offline.sav.
struct DisplaySettings {
    static constexpr std::array heights{720,900,1080,1440,2160};
    static constexpr std::array filters{1,2,4,8,16};
    static constexpr std::array aaModes{AntiAliasing::Off,AntiAliasing::FXAA,AntiAliasing::SMAA};
    int height=1440,fps=60,anisotropy=1;
    bool vsync=true,fullscreen=false;
    AntiAliasing aa=AntiAliasing::Off;
    // Index 0 keeps the user's independent AA selection. The remaining
    // values are stable on disk and resolved to SDK enums by the renderer.
    static constexpr std::array scales{0,3,2,1}; // Off → Performance → Balanced → Quality
    int xess=0;
    bool xessFg=false;
    int width() const {return height*16/9;}
    bool operator==(const DisplaySettings&) const=default;
    static DisplaySettings readFile(const std::filesystem::path&);
    bool writeFile(const std::filesystem::path&) const;
};

// 2.9.9a StringMgr::LanguageEnum. Only the PC additions fall back to English.
enum class UiLanguage {English,Simplified,Traditional};
constexpr UiLanguage uiLanguage(u32 id) {
    return id==7?UiLanguage::Simplified:id==13?UiLanguage::Traditional:UiLanguage::English;
}
struct LocalizedText {
    std::wstring_view english,simplified,traditional;
    constexpr std::wstring_view operator()(UiLanguage language) const {
        return language==UiLanguage::Traditional?traditional:
               language==UiLanguage::Simplified?simplified:english;
    }
};

// All interactions run on the game thread. Coordinates refer to a 16:9
// reference frame, independent of DPI, back buffer and window dimensions.
struct GraphicsMenu {
    static constexpr u64 options=0x318ff190;
    enum class Panel {Options,Display,Graphics};
    enum class Item {None,OpenDisplay,OpenGraphics,Back,Defaults,Apply,Resolution,Vsync,Fullscreen,Limit,SR,FG,AA,Filter};
    enum class Cue {None,Confirm,Back};
    struct Hit {
        Item item=Item::None;
        int direction=1;
        bool operator==(const Hit&) const=default;
    };
    struct Row {
        Item item;
        int y;
        LocalizedText caption;
    };
    static constexpr Row displayRows[]={
        {Item::Resolution,380,{L"Resolution",L"分辨率",L"解析度"}},
        {Item::Vsync,580,{L"Vertical Sync",L"垂直同步",L"垂直同步"}},
        {Item::Fullscreen,780,{L"Fullscreen",L"全屏",L"全螢幕"}},
        {Item::Limit,980,{L"Frame Rate Limit",L"帧率限制",L"影格率上限"}}
    };
    static constexpr Row graphicsRows[]={
        {Item::SR,380,{L"XeSS Super Resolution",L"XeSS 超分",L"XeSS 超解析度"}},
        {Item::FG,580,{L"XeSS Frame Generation",L"XeSS 帧生成",L"XeSS 影格生成"}},
        {Item::AA,780,{L"Anti-Aliasing",L"抗锯齿",L"反鋸齒"}},
        {Item::Filter,980,{L"Anisotropic Filtering",L"各向异性过滤",L"非等向性過濾"}}
    };
    static constexpr LocalizedText displayTitle{L"DISPLAY",L"显示",L"顯示"};
    static constexpr LocalizedText graphicsTitle{L"GRAPHICS",L"图形",L"圖形"};
    static constexpr LocalizedText defaults{L"RESTORE DEFAULTS",L"恢复默认",L"還原預設值"};
    static constexpr LocalizedText apply{L"APPLY",L"应用",L"套用"};
    static constexpr LocalizedText originalFps{L"25 FPS (Original)",L"25 FPS（原版）",L"25 FPS（原版）"};
    static constexpr LocalizedText off{L"Off",L"关闭",L"關閉"};
    static constexpr LocalizedText qualities[]={
        off,
        {L"Quality",L"质量",L"畫質"},
        {L"Balanced",L"平衡",L"平衡"},
        {L"Performance",L"性能",L"效能"}
    };
    static_assert(std::size(qualities)==DisplaySettings::scales.size());
    static constexpr int menuLeft=900,menuRight=1660,menuTop=1040,menuBottom=1283;
    static constexpr int controlX=1650,arrowOffset=248,footerY=1292;
    static constexpr int leftX=controlX-arrowOffset,rightX=controlX+arrowOffset;
    // Leave room for each arrow, its shadow, pressed offset and a text gutter.
    static constexpr int valueWidth=rightX-leftX-2*52;
    static constexpr int resetX=848,applyX=1712;
    static constexpr bool toggle(Item item) {
        return item==Item::Vsync || item==Item::Fullscreen;
    }
    DisplaySettings current,draft;
    UiLanguage language=UiLanguage::English;
    Panel panel=Panel::Options;
    bool drawn=false,applied=false;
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
    std::wstring value(Item) const;
    Cue activate(Hit);
    // nullopt passes the event to the original menu. A consumed press,
    // drag or cancelled release stays silent.
    std::optional<Cue> pointer(u32 action,u32 id,int x,int y,bool available);
    void cancel();
};
}

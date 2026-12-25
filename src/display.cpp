#include "display.hpp"
#include <windows.h>
#include <charconv>
#include <fstream>

namespace sg {
DisplaySettings DisplaySettings::readFile(const std::filesystem::path& file) {
    DisplaySettings result;
    bool hasMode=false;
    std::ifstream in(file);
    for(string line;std::getline(in,line);) {
        auto sep=line.find('=');
        if(sep==string::npos) continue;
        const auto key=string_view(line).substr(0,sep);
        int value{};
        const auto end=line.data()+line.size();
        auto [p,err]=std::from_chars(line.data()+sep+1,end,value);
        if(err!=std::errc{} || p!=end) continue;
        if(key=="xess" && value>=0 && value<int(scales.size())) result.xess=value;
        if(key=="xess_fg") result.xessFg=value==1;
        if(key=="height" && std::ranges::find(heights,value)!=heights.end()) result.height=value;
        if(key=="fps" && (value==25 || value==60)) result.fps=value;
        if(key=="anisotropy" && std::ranges::find(filters,value)!=filters.end()) result.anisotropy=value;
        if(key=="aa" && value>=0 && value<int(aaModes.size())) {
            result.aa=aaModes[value];
            hasMode=true;
        }
        if(value!=0 && value!=1) continue;
        if(key=="vsync") result.vsync=value!=0;
        if(key=="fullscreen") result.fullscreen=value!=0;
        if(key=="fxaa" && !hasMode) result.aa=value?AntiAliasing::FXAA:AntiAliasing::Off;
    }
    if(result.fps==25) result.xessFg=false;
    return result;
}

bool DisplaySettings::writeFile(const std::filesystem::path& file) const {
    auto tmp=file;
    tmp+=L".tmp";
    std::ofstream out(tmp);
    out<<format("height={}\nfps={}\nvsync={}\nfullscreen={}\naa={}\nanisotropy={}\nxess={}\nxess_fg={}\n",
        height,fps,int(vsync),int(fullscreen),int(aa),anisotropy,xess,int(xessFg));
    out.close();
    return out.good() && MoveFileExW(tmp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
}

std::wstring GraphicsMenu::value(Item item) const {
    const auto inactive=off(language);
    if(disabled(item)) return std::wstring(item==Item::AA?L"XeSS":inactive);
    // The original Latin sprite font has a lowercase x but no multiply sign.
    const auto times=language==UiLanguage::English?L'x':L'×';
    switch(item) {
    case Item::Resolution:return format(L"{}{}{}",draft.width(),times,draft.height);
    case Item::Limit:return std::wstring(draft.fps==25?originalFps(language):L"60 FPS");
    case Item::SR:return std::wstring(qualities[draft.xess](language));
    case Item::FG:if(draft.xessFg) return format(L"2{}",times);break;
    case Item::AA:
        if(draft.aa==AntiAliasing::SMAA) return L"SMAA";
        if(draft.aa==AntiAliasing::FXAA) return L"FXAA";
        break;
    case Item::Filter:if(draft.anisotropy>1) return format(L"{}{}",draft.anisotropy,times);break;
    default:return {}; // The original switches have their own I/O symbols.
    }
    return std::wstring(inactive);
}

GraphicsMenu::Hit GraphicsMenu::hit(int x,int y) const {
    auto inside=[&](int cx,int cy,int w,int h){return std::abs(x-cx)<=w/2 && std::abs(y-cy)<=h/2;};
    if(!open()) {
        if(inside(menuLeft,menuBottom,520,132)) return {Item::OpenDisplay};
        if(inside(menuRight,menuBottom,520,132)) return {Item::OpenGraphics};
        return {};
    }
    if(inside(2246,116,184,184)) return {Item::Back};
    if(inside(resetX,footerY,520,132)) return {Item::Defaults};
    if(inside(applyX,footerY,520,132)) return {Item::Apply};
    for(const auto& row:rows()) {
        if(disabled(row.item)) continue;
        if(toggle(row.item)) {
            if(inside(controlX,row.y,366,112)) return {row.item};
        } else if(inside(controlX,row.y,2*arrowOffset+120,122)) {
            return {row.item,x<leftX+88?-1:1};
        }
    }
    return {};
}
GraphicsMenu::Cue GraphicsMenu::activate(Hit h) {
    auto step=[&](auto& value,const auto& choices) {
        auto it=std::ranges::find(choices,value);
        int index=int(it-choices.begin()),count=int(choices.size());
        value=choices[(index+count+h.direction)%count];
    };
    if(disabled(h.item)) return Cue::None;
    switch(h.item) {
    case Item::OpenDisplay:
    case Item::OpenGraphics:
        draft=current;
        panel=h.item==Item::OpenDisplay?Panel::Display:Panel::Graphics;
        return Cue::Confirm;
    case Item::Back:cancel();return Cue::Back;
    case Item::Defaults: {
        const DisplaySettings initial;
        if(panel==Panel::Display) {
            draft.height=initial.height;
            draft.vsync=initial.vsync;
            draft.fullscreen=initial.fullscreen;
            draft.fps=initial.fps;
        } else if(panel==Panel::Graphics) {
            draft.xess=0;
            draft.xessFg=false;
            draft.aa=initial.aa;
            draft.anisotropy=initial.anisotropy;
        }
        break;
    }
    case Item::Apply:
        if(draft.fps==25 || !fgAvailable) draft.xessFg=false;
        if(!srAvailable) draft.xess=0;
        current=draft;applied=true;return Cue::Confirm;
    case Item::SR:step(draft.xess,DisplaySettings::scales);break;
    case Item::FG:draft.xessFg=!draft.xessFg;break;
    case Item::Resolution:step(draft.height,DisplaySettings::heights);break;
    case Item::Limit:
        draft.fps=draft.fps==25?60:25;
        draft.xessFg=draft.fps==60 && current.xessFg;
        break;
    case Item::Filter:step(draft.anisotropy,DisplaySettings::filters);break;
    case Item::Vsync:draft.vsync=!draft.vsync;break;
    case Item::Fullscreen:draft.fullscreen=!draft.fullscreen;break;
    case Item::AA:step(draft.aa,DisplaySettings::aaModes);break;
    case Item::None:break;
    }
    return Cue::None;
}
void GraphicsMenu::cancel() {
    panel=Panel::Options;
    origin=pressed={};
}
std::optional<GraphicsMenu::Cue> GraphicsMenu::pointer(u32 action,u32 id,int x,int y,bool available) {
    const auto target=available?hit(x,y):Hit{};
    if(action==1 && available && (open() || target.item!=Item::None)) {
        if(finger==~0u) {finger=id;origin=pressed=target;}
        return Cue::None;
    }
    if(finger!=id) {
        if(open() && available) return Cue::None;
        return std::nullopt;
    }
    pressed=target==origin?origin:Hit{};
    if(action==0) {
        const auto release=pressed;
        finger=~0u;
        pressed=origin={};
        return activate(release);
    }
    return Cue::None;
}
}

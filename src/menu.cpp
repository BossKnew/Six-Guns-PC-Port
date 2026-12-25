#include "android.hpp"
#include <charconv>
#include <cmath>
#include <windows.h>

namespace sg {
namespace {
// BasicPage in the verified 2.9.9a image. The Aurora table contains roots,
// lists and their individual controls. Validate it before modifying a page.
struct Page {
    Cpu& cpu;
    u64 entries;
    u64 operator[](int index) const {return cpu.load<u64>(entries+8*index);}
    bool is(int index,u64 type) const {
        const auto p=(*this)[index];
        return p && cpu.load<u64>(p)==type;
    }
    void removeButton(int index) {
        // InterfaceObject::SetVisible, SetTouchActive, LayerButton::SetActive.
        const auto button=(*this)[index];
        cpu.store<u8>(button+0x29,0);
        cpu.store<u8>(button+0x28,0);
        cpu.store<u8>(button+0x129,0);
    }
    void moveButton(int index,float left) {
        const auto button=(*this)[index];
        const float delta=left-cpu.load<float>(button+0x3c);
        if(delta==0) return;
        auto shift=[&](u64 addr){cpu.store<float>(addr,cpu.load<float>(addr)+delta);};
        auto rect=[&](u64 addr){shift(addr);shift(addr+8);};
        // Root and list handle the initial touch. The button's current and
        // maximum areas drive the release and all nine slices of its sprite.
        rect((*this)[index-2]+0x18);
        shift((*this)[index-2]+0x3c);
        rect((*this)[index-1]+0x18);
        rect(button+0x18);rect(button+0xb4);rect(button+0xc4);
        shift(button+0x3c);
        cpu.call(0x30b45d6c,{button}); // LayerButton::GenerateAnchorPoints
    }
    // Draw another instance using the native button's normal/pressed sprites.
    // Do not leave a synthetic press or a replacement label in the game.
    void button(int index,int dx,int dy,bool down,u64 label=0) {
        const auto b=(*this)[index],text=(*this)[index==72?74:100];
        const auto style=cpu.load<u32>(b+0x94);
        const auto ptr=cpu.load<u64>(text+0x58);
        const auto visible=cpu.load<u8>(text+0x29);
        const auto left=cpu.load<float>(text+0x3c);
        if(label && index==72) cpu.store<float>(text+0x3c,left-4);
        cpu.store<u32>(b+0x94,cpu.load<u32>(b+(down?0x8c:0x88)));
        if(label) cpu.store(text+0x58,label);
        else cpu.store<u8>(text+0x29,0);
        cpu.call(0x30b5a9a4,{(*this)[index-2],u32(dx),u32(dy)});
        cpu.store(text+0x58,ptr);
        cpu.store(text+0x29,visible);
        cpu.store(text+0x3c,left);
        cpu.store(b+0x94,style);
    }
    void title(u64 label,u32 x,u32 y) {
        const auto layer=(*this)[5]; // OPTIONS
        const auto saved=cpu.load<u64>(layer+0x58);
        cpu.store(layer+0x58,label);
        cpu.call(0x30b514b8,{layer,x,y}); // LayerText::Render
        cpu.store(layer+0x58,saved);
    }
    void rowText(u64 label,int x,int y,int width,bool right,bool disabled,bool compact=false) {
        const auto layer=(*this)[14]; // Music
        const auto saved=cpu.load<u64>(layer+0x58);
        const auto align=cpu.load<u32>(layer+0x80);
        const auto edge=cpu.load<float>(layer+0x8c);
        const auto scale=cpu.load<float>(layer+0xa0);
        const auto alpha=cpu.load<float>(layer+0xa8);
        cpu.store(layer+0x58,label);
        cpu.store<u32>(layer+0x80,right?2:1);
        cpu.store<float>(layer+0x8c,cpu.load<float>(layer+0x84)+width);
        if(compact) cpu.store<float>(layer+0xa0,.74f);
        if(disabled) cpu.store<float>(layer+0xa8,alpha*2/3);
        cpu.call(0x30b514b8,{layer,u32(x-72),u32(y-64)});
        cpu.store(layer+0x58,saved);
        cpu.store(layer+0x80,align);
        cpu.store(layer+0x8c,edge);
        cpu.store(layer+0xa0,scale);
        cpu.store(layer+0xa8,alpha);
    }
    void graphic(int index,int dx,int dy,bool disabled=false) {
        const auto sprite=(*this)[index];
        // LayerGraph::SetCustomAlpha. The language selector shares these sprites.
        const float alpha=disabled?cpu.load<float>(sprite+0x68):1.f;
        if(disabled) cpu.store<float>(sprite+0x68,.38f);
        cpu.call(0x30b48dc0,{sprite,u32(dx),u32(dy)});
        if(disabled) cpu.store<float>(sprite+0x68,alpha);
    }
    void toggle(int x,int y,bool on) {
        const auto knob=(*this)[9];
        const auto saved=cpu.load<float>(knob+0x68);
        cpu.store<float>(knob+0x68,cpu.load<float>(knob+(on?0x20:0x18)));
        graphic(7,x,y);
        cpu.call(0x30d038d8,{u32(215+x),u32(53+y),78,22}); // Sprite::EnableClip
        cpu.call(0x30b50774,{knob,u32(x),u32(y)});
        cpu.call(0x30d03ad4); // Sprite::DisableClip
        graphic(10,x,y);
        cpu.store(knob+0x68,saved);
    }
};
constexpr u64 buttonType=0x318fcf10,homeType=0x319043e0;
std::optional<Page> desktopPage(Cpu& cpu,u64 menu) {
    const auto type=cpu.load<u64>(menu);
    if(type!=homeType && type!=GraphicsMenu::options) return {};
    const auto table=cpu.load<u64>(menu+8);
    if(!table || cpu.load<u64>(table)!=0x318fce10) return {};
    const auto [first,last]=cpu.load<std::array<u64,2>>(table+0x68);
    if(!first || last<first) return {};
    Page page{cpu,first};
    if(type==homeType) {
        if(last-first!=93*8 || !page.is(55,buttonType) || !page.is(58,buttonType)) return {};
        page.removeButton(55);
        page.removeButton(58);
    } else {
        if(last-first!=110*8 || !page.is(72,buttonType) || !page.is(77,buttonType) ||
           !page.is(84,buttonType) || !page.is(99,buttonType) || !page.is(100,0x318fd988) ||
           !page.is(9,0x318fd888) || !page.is(5,0x318fd988) || !page.is(14,0x318fd988)) return {};
        page.removeButton(77);
        page.removeButton(84);
    }
    return page;
}
}

void Android::playMenuCue(GraphicsMenu::Cue cue) {
    if(cue==GraphicsMenu::Cue::None) return;
    // Match the Info button in Menu_IGM_Options::UpdateUI and the back
    // button in Menu_Info::UpdateUI. Use the game's sound pack and mixer.
    const auto manager=cpu.call(0x309f84c0,{0}); // Singleton<SoundMgr>::GetInstance
    if(!manager) return;
    const char* name=cue==GraphicsMenu::Cue::Back?"sfx_ui_back":"sfx_ui_confirm";
    const auto text=copyString(name);
    const auto label=allocate(48); // pig::String followed by a zeroed TVector3D
    cpu.call(0x309c9ebc,{label,text});
    const auto handle=u32(cpu.call(0x30cfc550,{manager,label,label+32,0})); // PlaySoundLabel
    cpu.call(0x31245ca8,{label}); // pig::String::~String
    deallocate(label);
    deallocate(text);
    if(muteAudio) {
        // Benchmarks mute the output voice only. Check the actual emitter.
        const bool playing=handle!=~0u && (cpu.call(0x30cfe3a8,{manager,handle})&1);
        std::cout<<format("MENU_SFX label={} handle={} playing={}\n",name,handle,playing);
    }
}

// Update runs after RenderUI and may restore touch flags. Resolve the active
// page again in case a transition destroyed the menu that was just drawn.
void Android::finishDesktopMenu() {
    auto menu=renderedMenu;
    renderedMenu=0;
    const auto manager=cpu.load<u64>(0x319bef20);
    if(!manager) return;
    const auto index=cpu.load<u32>(manager+0x50);
    const auto [first,last]=cpu.load<std::array<u64,2>>(manager+0x38);
    if(first && last>first && index<256 && index<(last-first)/8 &&
       cpu.load<u64>(first+index*8)==menu) desktopPage(cpu,menu);
}

u64 Android::drawDesktopMenu(u64 original,u64 menu,u32 x,u32 y) {
    auto layout=desktopPage(cpu,menu);
    if(!layout) return cpu.forward(original);
    renderedMenu=menu;
    auto& page=*layout;
    if(cpu.load<u64>(menu)==homeType) {
        if(page.is(29,buttonType) && page.is(27,0x318fe190) && page.is(28,0x318fd688))
            page.moveButton(29,54.f);
        return cpu.forward(original);
    }
    // Native buttons are 116 units wide in the game's 320-unit UI.
    // Move their touch hierarchies with them, then reuse Info's gold style
    // below the divider. Both rows share the same two column centers.
    auto units=[](int pixels){return int(std::lround(pixels/4.5));};
    page.moveButton(72,float(units(video.menuLeft)-58));
    page.moveButton(99,float(units(video.menuRight)-58));
    // The original green nine-slice starts 3 UI units left of its label.
    // Correct just LayerButton's render offset, leaving the text and hit box in place.
    constexpr int greenOffset=3;
    using Item=GraphicsMenu::Item;
    const auto down=video.pressed.item;
    // LayerText uses UTF-8 guest pointers. These labels have a finite set
    // of translations and values, so reuse each one across menu frames.
    auto label=[&](std::wstring_view text) {
        if(auto it=menuLabels.find(text);it!=menuLabels.end()) return it->second;
        char bytes[128];
        const int n=WideCharToMultiByte(CP_UTF8,0,text.data(),int(text.size()),bytes,sizeof(bytes),nullptr,nullptr);
        require(n>0,"menu label encoding");
        return menuLabels.emplace(text,copyString(string_view(bytes,n))).first->second;
    };
    auto display=label(video.displayTitle(video.language)),graphics=label(video.graphicsTitle(video.language));
    const bool english=video.language==UiLanguage::English;
    const bool options=!video.open() || ui().dialog;
    u64 result=0;
    if(options) {
        const auto offset=page[72]+0x134;
        const auto saved=cpu.load<u32>(offset);
        cpu.store<u32>(offset,saved+greenOffset);
        result=cpu.call(original,{menu,x,y});
        cpu.store(offset,saved);
    }
    struct RestoreFonts {
        Cpu& cpu;
        u64 manager;
        FontTables saved{};
        ~RestoreFonts() {if(manager) cpu.store(manager+8,saved);}
    } fonts{cpu,menuFontManager};
    if(fonts.manager) {
        fonts.saved=cpu.load<FontTables>(fonts.manager+8);
        cpu.store(fonts.manager+8,*latinFonts);
    }
    if(options) {
        const int bottom=int(y)+units(video.menuBottom-video.menuTop);
        page.button(99,int(x)+units(video.menuLeft-video.menuRight),bottom,down==Item::OpenDisplay,display);
        page.button(99,int(x),bottom,down==Item::OpenGraphics,graphics);
        return result;
    }

    // The game retains ownership of the parchment, back arrow, switches,
    // selectors and footer sprites. Suppress the audio/aim page for this draw.
    cpu.call(0x30b5a9a4,{page[0],x,y});
    cpu.call(0x30b5a9a4,{page[85],x,y});
    if(english) page.title(video.panel==GraphicsMenu::Panel::Display?display:graphics,x,y);
    const auto& d=video.draft;
    for(const auto& row:video.rows()) {
        const auto item=row.item;
        int cy=row.y,cx=video.controlX;
        if(english) {
            page.rowText(label(row.caption(video.language)),units(1040-780),units(cy),units(780),true,video.disabled(item));
            if(!video.toggle(item)) {
                const bool compact=item==Item::Limit && d.fps==25;
                const int width=compact?560:video.valueWidth;
                page.rowText(label(video.value(item)),units(cx-width/2),units(cy),units(width),
                             false,video.disabled(item),compact);
            }
        }
        if(video.toggle(item)) {
            bool on=item==Item::Vsync?d.vsync:d.fullscreen;
            page.toggle(units(cx-1144),units(cy-286),on!=(down==item));
        } else {
            const int pressed=!video.disabled(item) && down==item?video.pressed.direction:0;
            page.graphic(68,units(video.leftX-905)+(pressed<0?1:0),units(cy-850),video.disabled(item));
            page.graphic(69,units(video.rightX-2262)-(pressed>0?1:0),units(cy-850),video.disabled(item));
        }
    }
    page.button(99,units(video.resetX-video.menuRight),units(video.footerY-video.menuTop),down==Item::Defaults,
                english?label(video.defaults(video.language)):0);
    page.button(72,units(video.applyX-video.menuLeft+2)+greenOffset,units(video.footerY-video.menuTop),down==Item::Apply,
                english?label(video.apply(video.language)):0);
    video.drawn=true;
    return 0;
}
#include "store.inl"
}

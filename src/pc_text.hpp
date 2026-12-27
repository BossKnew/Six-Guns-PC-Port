#pragma once
#include "cpu.hpp"
#include "pc_input.hpp"

namespace sg {
// Original 2.9.9a prefixes guard writes to the English and two Chinese
// packs. Only the last field is displayed. All PC prompts share one copy.
struct PcPrompt {
    u32 id;
    string_view english,simplified,traditional,text;
};
inline constexpr PcPrompt pcPrompts[]={
    {0x2800,"Drag the V-Pad","拖动虚拟","拖動虛擬","Use WASD to move.\nLook with the mouse."},
    {0x0000,"TOUCH THE SCREEN","触摸屏幕","點擊螢幕","CLICK TO CONTINUE"},
    {0x0001,"TOUCH THE SCREEN","触摸屏幕","點擊螢幕","CLICK TO CONTINUE"},
    {0x1800,"TOUCH THE SCREEN","触摸屏幕","點擊螢幕","CLICK TO CONTINUE"},
    {0x2801,"Tap the mini-map","点击小地","點擊迷你","Press M to open the world map."},
    {0x2803,"Touch the hand","触摸手形","點擊手掌","Press E to talk to Jonas."},
    {0x2804,"The hand icon","手形图标","手掌圖示","Press E to interact."},
    {0x2805,"Drag the screen","拖动屏幕","拖動螢幕","Aim with the mouse."},
    {0x2806,"Touch or hold","触摸或按","點擊或按","Hold left-click to attack."},
    {0x2807,"Touch or hold","触摸或按","點擊或按","Hold right-click to aim.\nLeft-click to fire."},
    {0x2808,"Touch the Horse","触摸马匹","點擊馬匹","F call/ride\nShift gallop\nS slow"},
    {0x280a,"Tap or hold","点击或按","點擊或按","WASD to steer.\nShift to gallop, S to slow."},
    {0x280b,"When your health","当你的生","當你的生",
        "Press H for quick supplies when you are low on health or ammo."},
    {0x280d,"Touch the Buy","触摸购买","點擊購買","Click Buy to add this to your saddlebag."},
    {0x280e,"Touch the Equip","触摸装备","點擊裝備","Click Equip to use your new gear."},
    {0x280f,"The map provides","地图中显","地圖中顯",
        "The map shows roads and quests. Drag with the left mouse button to pan. Scroll to zoom. Hold the left mouse button to place a marker."},
    {0x2810,"A horseshoe","马蹄铁图","馬蹄鐵圖","Press F near your horse to mount."},
    {0x2811,"A wall icon","墙壁图标","牆壁圖示",
        "Press E to take cover or leave it. You can vault over low cover."},
    {0x2812,"Tap the mini-map","点击小地","點擊迷你","Press M to open the map."},
    {0x2813,"Tap a quest","点击一处","點擊任務","Left-click a quest to start."},
    {0x2820,"First, tap","首先，点","首先，點","Press I to open the shop."},
    {0x2821,"Touch the green","触摸绿色","點擊綠色","Click the green icon to buy."},
    {0x2824,"You can upgrade","你可以升","你可以升","Click the rusty gun icon to upgrade it."},
    {0x2825,"You can upgrade","你可以升","你可以升",
        "Upgrade damage, fire rate, reload speed or magazine size.|Click the magazine upgrade."},
    {0x282a,"Release the spur","释放马刺","放開馬刺","Release Shift to recover stamina."},
    {0x282f,"You must tap","你必须点","你必須點","Approach the marker and press E to start the quest."},
    {0x2830,"Tap the hand","点击手形","點擊手掌","Press E to pick the flower."},
    {0x2831,"A live snake","活蛇是难","活蛇是不",
        "Left-click to shoot the snake. Move closer and press E to take it."},
    {0x283c,"You can travel","通过触摸","點擊此圖","Click here to travel straight to the selected quest."},
    {0x2841,"Touch the Horse","触摸马匹","點擊馬匹","Press F to dismount."},
    {0x2845,"#F10Drag","#F10拖动虚","#F10拖動虛",
        "#F10Move with WASD and look around with the mouse.\nOn foot, hold Ctrl and scroll to zoom.\nPress Space to roll or T to turn around.\nPress M for the map or Esc to pause.\n"},
    {0x2847,"#F10Tap","#F10点击并","#F10點擊並",
        "#F10Hold the left mouse button to attack. Press R to reload.\nPress Q or scroll to change weapons.\nPress G to throw a bomb or V to kick a nearby enemy.\nPress I to open the shop.\n"},
    {0x2849,"#F10Touch","#F10触摸或","#F10點擊或",
        "#F10Hold right-click to aim and left-click to fire.\nScroll to zoom with a variable scope.\nYou can aim on horseback or from cover.\n"},
    {0x284b,"#F10Tap","#F10点击掩","#F10點擊掩",
        "#F10Press E near cover to take cover or leave it.\nYou can move, shoot and aim while in cover.\n"},
    {0x284d,"Some obstacles","世界中某","世界中某",
        "Use WASD to move toward a low obstacle and climb over it.\n"},
    {0x284f,"#F10Tap","#F10点击马","#F10點擊馬",
        "#F10Press F to call your horse. Press F nearby to mount or while riding to dismount.\nUse WASD to steer. Hold Shift to gallop.\nRelease Shift to recover stamina or press S to slow down.\n"},
    {0x285f,"#F10Completing","#F10以最快","#F10獲得經",
        "#F10Press M to open the map and click a quest location.\nFollow the route to the marker and press E to interact.\nComplete quests to earn experience and coins.\n"},
    {0x2861,"#F10Touch","#F10触摸并","#F10點擊並",
        "#F10Drag the boards horizontally or vertically to clear the path.\nDrag the key into the lock with the left mouse button.\nWatch the number of moves left.\n"},
    {0x2863,"#F10Some","#F10某些任","#F10某些任",
        "#F10Press E near a plant or a dead animal to collect it.\nExplore the region to find new quests and hidden locations.\n"},
    {0x2865,"#F10Tap","#F10点击小","#F10點擊迷",
        "#F10Press M to open the map. Drag with the left mouse button to pan and scroll to zoom.\n"},
    {0x287f,"Tap the poster","点击你想","點擊你想","Left-click the poster."},
    {0x484d,"You can call","通过触摸","點擊馬匹","Press F to call your selected mount."},
    {0x484e,"Touch the horse","触摸马匹","點擊馬匹","Press F to call your horse."},
    {0x486b,"Take cover","在靠近合","點擊適當","Press E near cover to hide from enemy fire."},
    {0x6906,"Touch the Roll","触摸翻滚","按翻滾圖","Press Space to roll and dodge attacks."},
};

// Edit only the loaded 2.9.9a StringMgr copy. GetStringCopy shares the
// original offsets, so every slot must keep its size and a NUL terminator.
inline void pcText(Cpu& cpu,PcController& pc) {
    const u64 slot=cpu.load<u64>(0x319a1bd8); // Singleton<StringMgr>
    const u64 mgr=slot?cpu.load<u64>(slot):0;
    if(!mgr || cpu.load<u32>(mgr+0x30)<=5) return;
    const auto language=cpu.load<u32>(mgr+0x28);
    if(language!=0 && language!=7 && language!=13) return;
    const auto offsets=cpu.load<u64>(mgr+0x40),strings=cpu.load<u64>(mgr+0x48);
    if(!offsets || !strings) return;
    const auto pack=cpu.load<u64>(strings+5*8);
    if(!pack || pack==pc.textPack) return;
    auto replace=[&](const PcPrompt& prompt) {
        const auto id=prompt.id;
        const auto start=language==7?prompt.simplified:language==13?prompt.traditional:prompt.english;
        const auto text=prompt.text;
        const auto index=id>>11;
        if(index>=cpu.load<u32>(mgr+0x30)) return false;
        const auto table=cpu.load<u64>(offsets+8*index),data=cpu.load<u64>(strings+8*index);
        if(!table || !data) return false;
        const auto [a,b]=cpu.load<std::array<u32,2>>(table+4*(id&2047u));
        if(b<=a || b-a>4096 || b-a<=std::max(start.size(),text.size()) ||
           !cpu.equalsBytes(data+a,{reinterpret_cast<const u8*>(start.data()),start.size()})) return false;
        cpu.put(data+a,{reinterpret_cast<const u8*>(text.data()),text.size()});
        cpu.fill(data+a+text.size(),0,b-a-text.size());
        return true;
    };
    if(!replace(pcPrompts[0])) return;
    pc.textPack=pack;
    size_t count=1;
    for(const auto& row:std::span(pcPrompts).subspan(1)) count+=replace(row);
    std::cout<<format("PC English tutorial and help strings={}/{} language={}\n",
                      count,std::size(pcPrompts),language);
}
}

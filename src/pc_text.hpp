#pragma once
#include "cpu.hpp"
#include "pc_input.hpp"

namespace sg {
// Each prompt has a version-specific prefix and a replacement in UTF-8.
// English comes first. A matching prefix is required for each write, even
// after the tutorial pack has identified the language.
struct PcPrompt {
    u32 id;
    struct Copy { string_view prefix,text; };
    Copy english,simplified;
};
inline constexpr PcPrompt pcPrompts[]={
    {0x2800,{"Drag the V-Pad","Use WASD to move.\nMove the mouse to look around."},
            {"拖动虚拟方向杆","按 WASD 移动，\n移动鼠标调整视角。"}},
    {0x0000,{"TOUCH THE SCREEN","CLICK TO CONTINUE"},
            {"触摸屏幕","单击继续"}},
    {0x0001,{"TOUCH THE SCREEN","CLICK TO CONTINUE"},
            {"触摸屏幕","单击继续"}},
    {0x1800,{"TOUCH THE SCREEN","CLICK TO CONTINUE"},
            {"触摸屏幕","单击继续"}},
    {0x2801,{"Tap the mini-map","Press M to open the world map."},
            {"点击小地图","按 M 打开世界地图。"}},
    {0x2803,{"Touch the hand","Move closer and press E to talk to Jonas."},
            {"触摸手形","按 E 与赌徒乔纳斯交谈。"}},
    {0x2804,{"The hand icon","When you see a hand, press E to interact."},
            {"手形图标","靠近人物或物品，按 E 互动。"}},
    {0x2805,{"Drag the screen","Move the mouse to aim."},
            {"拖动屏幕","移动鼠标瞄准。"}},
    {0x2806,{"Touch or hold","Hold the left mouse button to attack."},
            {"触摸或","按住鼠标左键攻击。"}},
    {0x2807,{"Touch or hold","Hold right-click to aim.\nLeft-click to fire."},
            {"触摸或","按住鼠标右键瞄准，\n按左键射击。"}},
    {0x2808,{"Touch the Horse","F mount/dismount\nShift gallop, S slow"},
            {"触摸马匹","F 召马/下马\nShift 加速\nS 减速"}},
    {0x280a,{"Tap or hold","Steer with WASD. Shift speeds up, S slows."},
            {"点击或","WASD 转向，\n按住 Shift 加速，S 减速。"}},
    {0x280b,{"When your health","Press H for quick supplies when you are low on health or ammo."},
            {"当你的生命","生命值低或弹药用尽时，\n按 H 使用快捷补给。"}},
    {0x280d,{"Touch the Buy","Click Buy to add this to your saddlebag."},
            {"触摸购买","点击购买，将物品存入鞍具。"}},
    {0x280e,{"Touch the Equip","Click Equip to use your new gear."},
            {"触摸装备","点击装备，使用新装备。"}},
    {0x280f,{"The map provides","The map shows roads and quests. Drag with the left mouse button to pan. Scroll to zoom. Hold the left mouse button to place a marker."},
            {"地图中显示","地图上有任务地点和道路。按住鼠标左键拖动地图，用滚轮缩放。长按左键设置标记。"}},
    {0x2810,{"A horseshoe","Press F near your horse to mount."},
            {"马蹄铁图标","靠近坐骑后按 F 上马。"}},
    {0x2811,{"A wall icon","Press E to take cover or leave it. You can vault over low cover."},
            {"墙壁图标","按 E 进入或离开掩体。\n较低的掩体可以翻越。"}},
    {0x2812,{"Tap the mini-map","Press M to open the map."},
            {"点击小地图","按 M 打开地图。"}},
    {0x2813,{"Tap a quest","Left-click a quest to start it."},
            {"点击一处","左键点击图标，\n激活任务。"}},
    {0x2820,{"First, tap","Press I or click the shop icon to open the shop."},
            {"首先","按 I 打开商店，\n或点击商店图标。"}},
    {0x2821,{"Touch the green","Click the green icon to buy the weapon."},
            {"触摸绿色","点击绿色图标购买武器。"}},
    {0x2824,{"You can upgrade","Click the rusty gun icon to upgrade it."},
            {"你可以升级","点击锈斑枪的升级图标。"}},
    {0x2825,{"You can upgrade","Upgrade damage, fire rate, reload speed or magazine size.|Click the magazine upgrade."},
            {"你可以升级","你可以升级伤害、射速、装弹时间和弹匣容量。|点击升级弹匣容量。"}},
    {0x282a,{"Release the spur","Release Shift to recover stamina."},
            {"释放马刺","松开 Shift 恢复体力。"}},
    {0x282f,{"You must tap","Approach the marker and press E to start the quest."},
            {"你必须点击","靠近任务目标，按 E 进入任务。"}},
    {0x2830,{"Tap the hand","Press E to pick the flower."},
            {"点击手形","按 E 拾取花朵。"}},
    {0x2831,{"A live snake","Left-click to shoot the snake, then move closer and press E to pick it up."},
            {"活蛇","先用鼠标左键射杀蛇，\n再靠近按 E 拾取。"}},
    {0x283c,{"You can travel","Click here to travel straight to the selected quest."},
            {"通过触摸","用鼠标点击这里，|直接前往所选任务。"}},
    {0x2841,{"Touch the Horse","Press F to dismount."},
            {"触摸马匹","按 F 下马。"}},
    {0x2845,{"#F10Drag","#F10Move with WASD and look around with the mouse.\nOn foot, hold Ctrl and scroll to zoom.\nPress Space to roll or T to turn around.\nPress M for the map or Esc to pause.\n"},
            {"#F10拖动","#F10用 WASD 移动，移动鼠标调整视角。\n步行时用 Ctrl 加滚轮缩放视角。\n按空格翻滚，按 T 快速转身。\n按 M 打开地图，按 Esc 暂停。\n"}},
    {0x2847,{"#F10Tap","#F10Hold the left mouse button to attack. Press R to reload.\nPress Q or scroll to change weapons.\nPress G to throw a bomb or V to kick a nearby enemy.\nPress I to open the shop.\n"},
            {"#F10点击","#F10按住鼠标左键攻击，按 R 装弹。\n用 Q 或鼠标滚轮切换已装备的武器。\n按 G 投掷炸弹，贴近敌人按 V 踢击。\n按 I 打开商店。\n"}},
    {0x2849,{"#F10Touch","#F10Hold right-click to aim and left-click to fire.\nScroll to zoom with a variable scope.\nYou can aim on horseback or from cover.\n"},
            {"#F10触摸","#F10按住鼠标右键瞄准，左键开火。\n瞄准镜支持变倍时，用滚轮调节倍率。\n骑马或在掩体后也能瞄准。\n"}},
    {0x284b,{"#F10Tap","#F10Press E near cover to take cover or leave it.\nYou can move, shoot and aim while in cover.\n"},
            {"#F10点击","#F10靠近掩体后按 E 进入或离开。\n躲在掩体后也可以移动、射击和瞄准。\n"}},
    {0x284d,{"Some obstacles","Use WASD to move toward a low obstacle and climb over it.\n"},
            {"世界中","靠近可攀爬的障碍物，使用 WASD 朝它移动。\n"}},
    {0x284f,{"#F10Tap","#F10Press F to call your horse. Press F nearby to mount or while riding to dismount.\nUse WASD to steer. Hold Shift to gallop.\nRelease Shift to recover stamina or press S to slow down.\n"},
            {"#F10点击","#F10按 F 召马，靠近时按 F 上马，骑行时按 F 下马。\n用 WASD 控制方向，按住 Shift 加速。\n松开 Shift 恢复体力，按 S 减速。\n"}},
    {0x285f,{"#F10Completing","#F10Press M to open the map and click a quest location.\nFollow the route to the marker and press E to interact.\nComplete quests to earn experience and coins.\n"},
            {"#F10以最快","#F10按 M 进入世界地图，用鼠标选择任务地点。\n沿路线前往任务标记，靠近目标按 E 互动。\n完成任务可获得经验值和金币。\n"}},
    {0x2861,{"#F10Touch","#F10Drag the boards horizontally or vertically to clear the path.\nDrag the key into the lock with the left mouse button.\nWatch the number of moves left.\n"},
            {"#F10触摸","#F10用鼠标左键拖动钥匙，插入锁孔打开宝箱。\n木板可横向或纵向拖动。\n注意剩余的移动次数。\n"}},
    {0x2863,{"#F10Some","#F10Press E near a plant or a dead animal to collect it.\nExplore the region to find new quests and hidden locations.\n"},
            {"#F10某些","#F10靠近动物尸体或植物，按 E 收集。\n探索各地，寻找新任务和隐藏地点。\n"}},
    {0x2865,{"#F10Tap","#F10Press M to open the map. Drag with the left mouse button to pan and scroll to zoom.\n"},
            {"#F10点击","#F10按 M 打开地图，按住左键拖动，用滚轮缩放。\n"}},
    {0x287f,{"Tap the poster","Left-click the poster to shoot."},
            {"点击你想","左键射击海报。"}},
    {0x484d,{"You can call","Press F to call your selected mount."},
            {"通过触摸马匹","按 F 召唤指定坐骑。"}},
    {0x484e,{"Touch the horse","Press F to call your horse."},
            {"触摸马匹图标","按 F 召唤坐骑。"}},
    {0x486b,{"Take cover","Press E near cover to hide from enemy fire."},
            {"在靠近合适","靠近掩体后按 E 隐蔽，躲避子弹。"}},
    {0x6906,{"Touch the Roll","Press Space to roll and dodge attacks."},
            {"触摸翻滚","按空格翻滚，躲避攻击。"}},
};

// Edit only the loaded 2.9.9a StringMgr copy. GetStringCopy shares the
// original offsets, so every slot must keep its size and a NUL terminator.
inline void pcText(Cpu& cpu,PcController& pc) {
    const u64 slot=cpu.load<u64>(0x319a1bd8); // Singleton<StringMgr>
    const u64 mgr=slot?cpu.load<u64>(slot):0;
    if(!mgr || cpu.load<u32>(mgr+0x30)<=5) return;
    const auto offsets=cpu.load<u64>(mgr+0x40),strings=cpu.load<u64>(mgr+0x48);
    if(!offsets || !strings) return;
    const auto pack=cpu.load<u64>(strings+5*8);
    if(!pack || pack==pc.textPack) return;
    pc.textPack=pack;
    auto replace=[&](u32 id,string_view start,string_view text) {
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
    // The first prompt is specific to this pack. Other languages use the
    // original strings, including languages with English video menus.
    const auto& first=pcPrompts[0];
    const bool english=replace(first.id,first.english.prefix,first.english.text);
    if(!english && !replace(first.id,first.simplified.prefix,first.simplified.text)) return;

    size_t count=1;
    for(const auto& row:std::span(pcPrompts).subspan(1)) {
        const auto& copy=english?row.english:row.simplified;
        count+=replace(row.id,copy.prefix,copy.text);
    }
    std::cout<<format("PC {} tutorial and help strings={}/{}\n",
                      english?"English":"Chinese",count,std::size(pcPrompts));
}
}

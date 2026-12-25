#include "android.hpp"
#include "pc_text.hpp"
#include <bit>
#include <cmath>

namespace sg {
namespace {
using K=PcInput;
using Axes=std::array<float,2>;
constexpr u64 localCtrl=0x30a1ffd4,gamePlay=0x319bef08,defaultHw=0x319cb1d0;
constexpr u64 fireAction=0x30a3b064,aimAction=0x30a3b1e0;
constexpr u64 pressed=0x30a42cac,released=0x30a4243c;
constexpr u32 brake=1u<<28;
constexpr u64 mapMenu=0x318ff108;
constexpr u32 objectPrompt=10,horsePrompt=12;

// AAPCS64 passes the first float in s0. Keep the enclosing game's live
// register intact when invoking a controller method mid-update.
void callWithFloat(Cpu& cpu,u64 method,u64 object,float value) {
    const auto old=cpu.reg(UC_ARM64_REG_S0);
    cpu.set(UC_ARM64_REG_S0,std::bit_cast<u32>(value));
    cpu.call(method,{object});
    cpu.set(UC_ARM64_REG_S0,old);
}

// UpdateInteraction has already selected and projected the target. The mobile
// renderer clips it to touch area 159, which excludes even the saloon door
// at the default camera angle. Draw the same SpriteMgr frame in the visible
// viewport, without changing the projection or registering a touch.
u64 drawInteractionHand(Cpu& cpu,PcController& pc) {
    const auto [x,y]=cpu.load<Axes>(pc.ctrl+0x39c);
    const auto [width,height]=cpu.load<std::array<u32,2>>(0x319a3054);
    const float scale=cpu.load<float>(cpu.load<u64>(0x3199c530));
    if(!(x>=0 && y>=0 && x<width*scale && y<height*scale)) return 0;
    const auto sprites=cpu.call(0x309f8590,{0});
    const auto sprite=sprites?cpu.call(0x309f85a0,{sprites,1}):0;
    if(!sprite) return 0;
    // ASprite::PaintFrame(frame, x, y, 0, 0, 0), as in RenderInteractionButton.
    cpu.set(UC_ARM64_REG_X0,sprite);
    cpu.set(UC_ARM64_REG_X1,objectPrompt);
    cpu.set(UC_ARM64_REG_X2,0);
    cpu.set(UC_ARM64_REG_X3,0);
    cpu.set(UC_ARM64_REG_X4,0);
    cpu.set(UC_ARM64_REG_S0,std::bit_cast<u32>(x));
    cpu.set(UC_ARM64_REG_S1,std::bit_cast<u32>(y));
    ++pc.handDraws;
    return cpu.forward(cpu.load<u64>(cpu.load<u64>(sprite)+0x20));
}

struct Lesson {
    u32 id,keys;
};
// These lesson IDs accept gameplay input. Menu_Tutorial still draws the
// lesson and handles the transition. Other pages keep the free pointer.
constexpr Lesson lessons[]={
    {0,K::directions}, {1,K::Roll}, {3,K::Use}, {4,K::Fire},
    {5,0}, // mouse motion
    {6,K::Aim}, {8,K::Horse}, {9,K::Gallop}, {10,K::Item},
    {18,K::Horse}, {20,K::Use}, {22,K::Map}, {33,K::Bag},
    {42,0}, // release Shift
    {46,K::Use}, {47,K::Use}, {48,K::Fire}
};
const Lesson* lesson(u32 tip) {
    for(auto& l:lessons) if(l.id==tip) return &l;
    return nullptr;
}
bool scriptedButton(u32 tip) {
    // These actions belong to Menu_Tutorial itself. Leave the controller
    // idle so it won't also summon a horse or open the same menu.
    return tip==8 || tip==10 || tip==22 || tip==33;
}
bool accepts(const Lesson& l,const K::Sample& input) {
    if(l.id==5) return input.dx || input.dy;
    if(l.id==42) return !input.down(K::Gallop);
    return input.down(l.keys);
}
}

bool Android::Ui::pcLesson() const {return tutorial && depth && lesson(tip);}

void Android::pcMapWheel(int delta) {
    auto& pc=desktopControl;
    const auto s=ui();
    if(!pc.input || !s.play || s.menu!=mapMenu || s.dialog || s.shopping ||
       s.tutorial || s.cinema || editing() || video.open()) {pc.mapScroll=0;return;}
    const auto menus=cpu.load<u64>(0x319bef20);
    const auto menu=cpu.load<u64>(cpu.load<u64>(menus+0x38)+8*cpu.load<u32>(menus+0x50));
    // Menu_IGM_Map::HasPopup and BasicPage::GetInterfaceObj(1).
    const auto page=cpu.load<u64>(menu+8);
    if(!page || cpu.call(0x30b9b3b4,{page})<2) {pc.mapScroll=0;return;}
    const auto layer=cpu.call(0x30b40ddc,{page,1});
    // This menu renders its map manually, with the automatic page draw
    // flag off even when the map fills the screen.
    if(cpu.load<u8>(menu+0x40) || !layer || cpu.load<u64>(layer)!=0x318fd788) {pc.mapScroll=0;return;}
    pc.mapScroll+=std::clamp(delta,-720,720);
    const int clicks=pc.mapScroll/120;
    pc.mapScroll%=120;
    if(!clicks) return;
    const auto scale=cpu.load<float>(layer+0x54);
    if(!(scale>0 && std::isfinite(scale)) || cpu.load<float>(layer+0x58)!=0) return;
    // Match FocusPlayer's fitted scale, which varies with the level art.
    const auto height=cpu.load<float>(layer+0x78),viewport=cpu.load<float>(layer+0x50);
    if(!(height>0 && viewport>0)) return;
    const float fit=scale*(viewport/height);
    if(!(fit>0 && fit<=4)) return;
    const float next=std::clamp(scale*std::pow(1.2f,float(clicks)),fit,4.f*fit);
    if(next!=scale) {
        callWithFloat(cpu,0x30b4fb34,layer,next);
        cpu.call(0x30b4e330,{layer}); // UpdateMapObjects
    }
    if(pc.trace) std::cout<<format("PC map wheel={} scale={:.4f}->{:.4f}\n",clicks,scale,next);
}

bool PcStride::adjust(Delta& delta,u64 animation,u32 update,u32 directions,u32 previous,u32 now,
                      u32 first,u32 end,u32 loops,bool reset) {
    constexpr u32 step=40;
    // Leave starts and short taps alone. A maximum of 12 samples keeps
    // the adjustment local to the end of a stride, even on long clips.
    if(!directions || !animation || end<=first || now>=end || previous>=end ||
       (end-first)/step<6) {
        *this={};
        return false;
    }
    const u32 window=std::min(12u,(end-first)/step-1);
    const bool continuous=count && clip==animation && update==tick+1 && keys==directions && previous==time;
    if(reset) {
        const bool wrap=continuous && count==window && loops==loop+1 && now<previous &&
                        end-previous+now-first==step && delta[0]==0 && delta[1]==0;
        if(wrap) delta={heading[0]*distance,heading[1]*distance};
        *this={};
        return wrap;
    }
    const auto remaining=(end-now-1)/step+1;
    const float length=std::hypot(delta[0],delta[1]);
    if(remaining==window) *this={};
    else if(!continuous || loops!=loop || count+remaining!=window) {
        *this={};
        return false;
    }
    if(now-previous!=step || !(length>0 && std::isfinite(length))) {
        *this={};
        return false;
    }
    // Only carry a length. Steering continues to use this tick's direction.
    clip=animation;tick=update;keys=directions;time=now;loop=loops;
    heading={delta[0]/length,delta[1]/length};
    ++count;
    distance+=length/(window+1);
    for(auto& component:delta) component*=float(window)/(window+1);
    return true;
}

// Menu changes can release the controller. Dispatch these outside its update,
// then resolve it again next tick. Never dereference a previous scene's player.
void Android::pcFrame() {
    auto& pc=desktopControl;
    const auto s=ui();
    if(s.menu!=mapMenu || s.dialog || s.tutorial) pc.mapScroll=0;
    if(s.state && !s.cinema) pcText(cpu,pc);
    const bool enabled=s.pcWorld() && !editing() && !video.open();
    const auto input=pc.input->peek();
    pc.cursor=pc.input->cursor();
    if(!enabled || input.generation!=pc.generation) {
        if(pc.held) pcRelease();
        pc.step={};pc.minFire=0;pc.stride={};
        pc.generation=input.generation;
        if(!enabled) {
            if(pc.usable) pc.input->cancel();
            pc.usable=false;
            pc.ctrl=pc.actor=pc.stick=pc.hw=0;
            pc.returning={};pc.scoped=pc.turret=false;
            pc.riding=pc.mountable=false;pc.accepted=~0u;
            return;
        }
    }
    pc.usable=true;
    if(pc.accepted!=s.tip) pc.accepted=~0u;
    if(s.pcLesson()) {
        if(auto l=lesson(s.tip);l && accepts(*l,input)) pc.accepted=s.tip;
    } else if(input.hit(K::menus)) {
        if(pc.held) pcRelease();
        pc.input->cancel();pc.step={};pc.minFire=0;
        if(!pc.listener) {
            pc.listener=allocate(64);cpu.fill(pc.listener,0,64);
            cpu.call(0x30ccd100,{pc.listener}); // DefaultButtonListener, unregistered
        }
        if(input.hit(K::Pause)) cpu.call(0x30cce26c,{pc.listener});
        else if(input.hit(K::Bag)) cpu.call(0x30ccdf88,{pc.listener});
        else cpu.call(0x30ccde78,{pc.listener});
    }
}

void Android::pcRelease() {
    auto& pc=desktopControl;
    const auto held=std::exchange(pc.held,0u);
    if(!held || !pc.ctrl || !cpu.load<u64>(gamePlay) ||
       cpu.call(localCtrl,{~0u})!=pc.ctrl || cpu.load<u64>(pc.ctrl+0x10)!=pc.actor ||
       !cpu.load<u64>(pc.ctrl+0x3c8)) return;
    cpu.store<u32>(pc.scratch+192,2);
    if(held&K::Fire) cpu.call(fireAction,{pc.ctrl,pc.scratch+192});
    if(held&K::Aim) cpu.call(aimAction,{pc.ctrl,pc.scratch+192});
    if(const auto mgr=cpu.call(0x30b30238,{~0u})) {
        if(held&K::Gallop) cpu.call(released,{mgr,10});
        if(held&brake) cpu.call(released,{mgr,11});
        if(held&K::Use) cpu.call(released,{mgr,7});
        if(held&K::Turn) cpu.call(released,{mgr,26});
        if(held&K::Bash) cpu.call(released,{mgr,20});
    }
}

void Android::pcTick(u64 ctrl) {
    auto& pc=desktopControl;
    const auto s=ui();
    if(!pc.usable || !s.pcWorld() || !ctrl || cpu.call(localCtrl,{~0u})!=ctrl) return;
    const auto actor=cpu.load<u64>(ctrl+0x10),stick=cpu.load<u64>(ctrl+0xc8),hw=cpu.load<u64>(defaultHw);
    if(!actor || !stick || !hw || cpu.load<u64>(stick+0x78)!=hw || cpu.load<u16>(hw) ||
       !cpu.load<u64>(ctrl+0x3c8)) return;
    const auto table=cpu.load<u64>(stick);
    if(!table || cpu.load<u64>(table+0x28)!=0x30b318b0 || cpu.load<u64>(table+0x20)!=0x30b31bf8) return;
    if(!pc.scratch) {pc.scratch=allocate(256);cpu.fill(pc.scratch,0,256);}
    if(pc.ctrl!=ctrl || pc.actor!=actor) {pc.held=pc.minFire=0;pc.stride={};pc.returning={};}
    pc.ctrl=ctrl;pc.actor=actor;pc.stick=stick;pc.hw=hw;
    ++pc.ticks;
    if(pc.returning.manager && (pc.ticks-pc.returning.tick>12 ||
       cpu.load<u64>(ctrl+0x100)!=pc.returning.manager || cpu.load<u32>(pc.returning.manager+0x70)<2))
        pc.returning={};
    pc.consumed=false;
    pc.scoped=cpu.load<u8>(ctrl+0x3c2)!=0;
    pc.turret=cpu.load<u64>(ctrl+0x1d8)!=0;
    pc.step=pc.input->sample(pc.scoped);
    if(pc.step.generation!=pc.generation || (cpu.load<u8>(ctrl+0x64) && !pc.scoped && !pc.turret)) {
        if(pc.held) pcRelease();
        pc.step={};pc.minFire=0;
        return;
    }
    pc.riding=bool(cpu.call(0x30a439e4,{actor})&1);
    const auto context=cpu.load<u32>(ctrl+0x398);
    pc.mountable=!pc.riding && context==horsePrompt;
    if(pc.trace && pc.step.pressed)
        std::cout<<format("PC tick={} buttons={:x} ctrl={:x} riding={} context={} lesson={}\n",
            pc.ticks,pc.step.pressed,ctrl,pc.riding,context,int(s.tip));
    if(auto l=lesson(s.tip);l && accepts(*l,pc.step)) pc.accepted=s.tip;
    if(s.pcLesson() && scriptedButton(s.tip)) {
        if(pc.held) pcRelease();
        pc.step={};
    } else {
        // The game resets only locomotion while scoped. Keep mouse look,
        // trigger and release edges live. Neither mode changes weapons.
        if(pc.scoped || pc.turret) {
            const auto allowed=pc.turret?K::Fire:K::Fire|K::Aim|K::Reload;
            pc.step.pressed&=allowed;
            pc.step.held&=allowed;
        }
        pcActions(pc.step);
    }
}

void Android::pcActions(PcInput::Sample input) {
    auto& pc=desktopControl;
    const auto ctrl=pc.ctrl,actor=pc.actor,attack=actor+0x1b8,msg=pc.scratch+192;
    const auto mgr=cpu.call(0x30b30238,{~0u});
    if(!mgr) return;
    auto edge=[&](u32 mask,bool down,u64 fn,unsigned action=0) {
        if(down==bool(pc.held&mask)) return;
        if(fn) {
            cpu.store<u32>(msg,down?0u:2u);
            const auto result=cpu.call(fn,{ctrl,msg});
            if(down && !(result&1)) return;
        } else cpu.call(down?pressed:released,{mgr,action});
        pc.held^=mask;
    };
    const bool canFire=input.down(K::Fire) || pc.minFire;
    const bool fire=canFire && (pc.turret ||
        ((cpu.call(0x30a2ff50,{ctrl})&1) && (cpu.call(0x30a42488,{ctrl})&1)));
    // A click shorter than the draw animation would otherwise produce no shot.
    // Cancellation bypasses this minimum entirely.
    if(pc.turret) pc.minFire=0;
    else if(fire && input.hit(K::Fire)) pc.minFire=4;
    if(pc.minFire) --pc.minFire;
    edge(K::Aim,input.down(K::Aim) && ((pc.held&K::Aim) || (cpu.call(0x30a364b0,{ctrl})&1)),aimAction);
    edge(K::Fire,fire,fireAction);
    edge(K::Gallop,pc.riding && input.down(K::Gallop),0,10);
    edge(brake,pc.riding && input.down(K::Back) && !input.down(K::Forward),0,11);
    edge(K::Turn,!pc.riding && input.hit(K::Turn),0,26);
    // The kick is the context-sensitive bash (action 20), separate from
    // the generic hardware A button which also rolls or mounts a horse.
    // UpdateInteraction sets +0x3a9 after testing the target, cover,
    // vehicle and tutorial restrictions. UpdateControls checks it as well.
    edge(K::Bash,input.down(K::Bash) && !pc.riding && !(pc.held&K::Aim) &&
         cpu.load<u8>(ctrl+0x149) && cpu.load<u8>(ctrl+0x3a9),0,20);
    // Action 7 also means dodge on empty ground. Only send it when the
    // player can enter/leave cover. Objects and mounts have their own API.
    edge(K::Use,!pc.riding && input.down(K::Use) &&
         (cpu.call(0x30a42cb8,{actor}) || (cpu.call(0x309fc60c,{actor})&1)),0,7);
    if(pc.turret) {
        // The right-stick branch rotates a free camera and skips the
        // turret. Supply angular travel directly to the original barrel.
        const auto turret=cpu.load<u64>(ctrl+0x1d8);
        if(turret && (input.dx || input.dy)) {
            cpu.store<Axes>(pc.scratch,{float(input.dx)*.0526f,float(input.dy)*.048f});
            cpu.call(0x30addac0,{turret,pc.scratch});
            pc.consumed=true;
            ++pc.reads;
        }
        return;
    }
    if(input.detent) {
        const bool aiming=(pc.held&K::Aim) || pc.scoped;
        const auto weapon=aiming?cpu.call(0x309f9454,{attack}):0;
        const auto range=weapon?cpu.load<Axes>(weapon+0x4f4):Axes{};
        if(range[0]>0 && range[1]>range[0]) {
            if(cpu.load<u64>(ctrl+0x118) || cpu.load<u8>(ctrl+0x172))
                callWithFloat(cpu,0x30a37dec,ctrl,input.detent*(range[1]-range[0])/8.f);
        } else if(input.zoom) {
            const auto mgrCamera=cpu.load<u64>(ctrl+0x100);
            if(!aiming && !pc.riding && mgrCamera && cpu.load<u32>(mgrCamera+0x70))
                callWithFloat(cpu,0x30a379dc,ctrl,input.detent*.1f);
        } else if(!pc.scoped) input.pressed|=input.detent>0?K::Prev:K::Next;
    }
    if(input.hit(K::Horse)) {
        if(!pc.mountable) {
            // The original action calls the horse on foot and dismounts when riding.
            const auto result=cpu.call(0x30a3bca8,{ctrl})&1;
            if(pc.trace) std::cout<<format("PC horse={} riding={}\n",result,pc.riding);
            return;
        }
        auto mount=cpu.call(0x30a30410,{ctrl,1})&1;
        const auto context=cpu.load<u32>(ctrl+0x398);
        // UpdateDriving has already checked control, cover, vehicle range
        // and horse permissions when it publishes context 12. It additionally
        // clips the button to the touch HUD even for a hardware request.
        // Recheck the nearby vehicle before accepting F without that rectangle.
        if(!mount && context==horsePrompt) {
            const auto position=cpu.call(0x309f9878,{actor});
            cpu.move(pc.scratch,position,12);
            if(const auto vehicle=cpu.call(0x30a4d688,{actor+0xa48,pc.scratch})) {
                cpu.store<u8>(ctrl+0x3a8,1);
                cpu.call(0x30a36b30,{ctrl,vehicle,1,0});
                mount=1;
            }
        }
        if(pc.trace) std::cout<<format("PC mount={} context={}\n",mount,context);
        return;
    }
    if(input.hit(K::Use) && !pc.riding) {
        // Use only the interaction branch of _A_ButtonAction. Leave riding
        // to F and never fall through to a bash or a roll on empty ground.
        auto used=cpu.call(0x30a37218,{ctrl,1})&1;
        const auto context=cpu.load<u32>(ctrl+0x398);
        // As with mounting, the original projects a validated object onto
        // the HUD. If the button was clipped, use the very same primary
        // interaction slot (UpdateInteraction + 0x4d8) on the current target.
        if(!used && context==objectPrompt) {
            if(const auto object=cpu.call(0x30a42ca4,{actor})) {
                const auto interact=cpu.load<u64>(cpu.load<u64>(object)+0x10);
                cpu.store<u8>(ctrl+0x3a8,1);
                cpu.call(interact,{object});
                used=1;
            }
        }
        if(pc.trace) std::cout<<format("PC interact={} context={}\n",used,context);
        return;
    }
    if(input.hit(K::Roll) && !pc.riding && !(cpu.call(0x309fc60c,{actor})&1)) {
        // Same eligibility and animation clock as the controller's roll
        // branch. Event 2, reason 4 goes through the player's own queue.
        const auto play=cpu.load<u64>(gamePlay);
        const auto gui=cpu.call(0x30a4296c,{ctrl});
        const auto icon=gui?cpu.call(0x30b3eee8,{gui,38,7}):0;
        const bool enabled=!(cpu.call(0x309dc2c0,{play})&1) || (cpu.call(0x30a42418,{play})&1);
        if(pc.trace) std::cout<<format("PC roll enabled={} context={:x}\n",enabled,icon);
        if(enabled && u32(icon)==0xab) {
            const auto model=cpu.call(cpu.load<u64>(cpu.load<u64>(actor)+0x158),{actor});
            if(model) {
                const auto time=cpu.call(0x309fa36c,{model});
                cpu.call(0x30a579c4,{attack});
                cpu.call(0x30a362e0,{ctrl,2,time,4});
            }
        }
        return;
    }
    if(input.hit(K::Reload|K::Next|K::Prev|K::Grenade) &&
       cpu.call(0x309f9454,{attack}) && !(cpu.call(0x309fa2d8,{attack})&1)) {
        if(input.hit(K::Next|K::Prev)) {
            if(cpu.call(0x30a412d0,{cpu.load<u64>(gamePlay)})&1)
                cpu.call(input.hit(K::Prev)?0x30b38e00:0x30b38d0c,{ctrl+0x20});
        } else if(input.hit(K::Reload)) {
            if(cpu.call(0x30a58900,{attack})&1) cpu.call(0x30a3b804,{ctrl});
        } else if(input.hit(K::Grenade) && (cpu.call(0x30a2ff50,{ctrl})&1)) {
            const auto list=cpu.call(0x30a4317c,{attack});
            const auto idx=u32(cpu.call(0x30a43184,{ctrl+0x180}));
            const auto [first,end]=cpu.load<std::array<u64,2>>(list);
            if(first && end>first && idx<(end-first)/4 && cpu.call(0x30a16330,{attack,cpu.load<u32>(first+4*idx)})) {
                cpu.store<u32>(msg,0);
                cpu.call(0x30a3b0e0,{ctrl,msg});
            }
        }
    }
}

u64 Android::pcDispatch(string_view name,u64 original) {
    auto& pc=desktopControl;
    if(!pc.input || running!=mainId) return cpu.forward(original);
    if(name=="native.pc.BlendFov") {
        // CameraMgr::Update blends S8 towards the next controller's FOV.
        // AimingEnd resets the scope's shared CameraParams before that
        // blend. Start the final blend at the view the player actually saw,
        // including a partial zoom. Leave the game's weight (S9) untouched.
        const auto& back=pc.returning;
        const auto manager=cpu.reg(UC_ARM64_REG_X19);
        if(back.manager && manager==back.manager && back.fov>0 && back.fov<3.141593f &&
           cpu.reg(UC_ARM64_REG_X23)+1==cpu.load<u32>(manager+0x70) &&
           cpu.load<u64>(cpu.arg(0)+8)==back.params)
            cpu.set(UC_ARM64_REG_S0+8,std::bit_cast<u32>(back.fov));
        return cpu.forward(original);
    }
    if(name=="native.pc.ExitCamera" || name=="native.pc.CancelCamera" || name=="native.pc.WorldCamera") {
        // Player::OnExitAiming already started a 300ms blend. Both
        // CancelAiming and UpdateControls can request that same camera
        // again. Stacking two blends squares the outgoing camera's weight.
        const auto owner=cpu.reg(UC_ARM64_REG_X19),manager=cpu.arg(0),params=cpu.arg(1);
        const bool exit=name=="native.pc.ExitCamera";
        if(!pc.usable || !pc.ctrl || owner!=(exit?pc.actor:pc.ctrl) || !manager || !params || cpu.arg(2)!=300 ||
           cpu.load<u64>(pc.ctrl+0x100)!=manager) return cpu.forward(original);
        if(exit) {
            const auto scene=cpu.load<u64>(manager+0xc8);
            pc.returning={manager,params,pc.ticks,scene?cpu.load<float>(scene+0x284):0.f};
        } else if(pc.returning.manager==manager && pc.ticks-pc.returning.tick<=1) {
            const auto depth=cpu.load<u32>(manager+0x70);
            const auto top=depth>=2 && depth<=9?cpu.load<u64>(manager+0x78+8*(depth-1)):0;
            if(top && cpu.load<u64>(top+8)==pc.returning.params) {
                const bool retarget=pc.returning.params!=params;
                if(pc.trace) std::cout<<format("PC aim single return tick={} source={} retarget={}\n",pc.ticks,name,retarget);
                if(!retarget) return 0;
                // After standing still, OnExitAiming can restore an idle
                // camera while the controller requests the walking camera.
                // SetCamera(0, inherit=true) replaces just the destination.
                // The outgoing controller still owns the full blend timer.
                pc.returning.params=params;
                cpu.set(UC_ARM64_REG_X2,0);
                cpu.set(UC_ARM64_REG_X4,1);
            }
        }
        return cpu.forward(original);
    }
    if(name.starts_with("native.pc.Hud")) {
        if(name=="native.pc.HudUse") {
            if(!pc.ctrl || cpu.arg(0)!=pc.ctrl || pc.riding || pc.scoped || pc.turret) return 0;
            const auto context=cpu.load<u32>(pc.ctrl+0x398);
            if(context==objectPrompt) return drawInteractionHand(cpu,pc);
            // Cover uses the fixed slot with no projected target.
            return context==~0u ? cpu.forward(original) : 0;
        }
        if(name=="native.pc.HudCover") {
            // GUI item 38 normally shows roll (0xab), even next to an
            // object. Only show its enter/leave cover frames on PC.
            const auto icon=cpu.call(0x30b3eee8,{cpu.arg(0),38,7});
            return icon==0x56 || icon==0x57 ? cpu.forward(original) : 0;
        }
        // The summon lesson draws an arrow over the HUD's horse icon.
        // The icon itself is outside Menu_Tutorial.
        if(name=="native.pc.HudHorse" && ui().tip==8) return cpu.forward(original);
        // Keep the optional power-up tray available with a visible cursor.
        if(pc.cursor && (name=="native.pc.HudBoost" || name=="native.pc.HudVip"))
            return cpu.forward(original);
        return 0;
    }
    if(name=="native.pc.Tick") {
        pcTick(cpu.arg(0));
        return cpu.forward(original);
    }
    if(name=="native.pc.Stride") {
        if(!pc.actor || cpu.reg(UC_ARM64_REG_X19)!=pc.actor) return cpu.forward(original);
        // Only the local player's ordinary walk/run states. The argument
        // is a scaled temporary, never the model, transform or velocity.
        const auto keys=pc.step.held&K::directions;
        const auto state=cpu.load<u64>(pc.actor+0x4d0),model=cpu.load<u64>(pc.actor+0x130);
        const auto flags=state?cpu.load<u32>(state+0xf4):0;
        const auto ctrl=model?cpu.load<u64>(model+0xe0):0,dummy=model?cpu.load<u64>(model+0xf0):0;
        if(pc.usable && !pc.riding && keys && (flags==0x20 || flags==0x40) && ctrl && dummy &&
           cpu.load<u8>(ctrl+0x24) && cpu.load<float>(ctrl+0xc)==1.f && cpu.load<float>(pc.actor+0xa90)>0) {
            auto delta=cpu.load<Axes>(cpu.arg(1));
            const auto first=std::max(cpu.load<u32>(ctrl+0x10),cpu.load<u32>(ctrl+0x18));
            const auto end=std::min(cpu.load<u32>(ctrl+0x14),cpu.load<u32>(ctrl+0x1c));
            const bool reset=cpu.load<u32>(dummy+0x3c)==~0u;
            if(pc.stride.adjust(delta,cpu.load<u64>(model+0x100),pc.ticks,keys,cpu.load<u32>(ctrl+4),
                                cpu.load<u32>(ctrl),first,end,cpu.load<u32>(ctrl+0x20),reset))
                cpu.store(cpu.arg(1),delta);
        } else pc.stride={};
        return cpu.forward(original);
    }
    if(name=="native.pc.Lesson") {
        const auto s=ui();
        if(s.pcWorld() && s.pcLesson() && pc.usable && cpu.reg(UC_ARM64_REG_X24)==s.tip) {
            const auto input=pc.input->peek();
            if(auto l=lesson(s.tip);l && (pc.accepted==s.tip || accepts(*l,input))) {
                // w23 is Menu_Tutorial::UpdateUI's accepted-action flag here.
                // Continue through its normal branch, including call horse,
                // open map and pop lesson. No screen coordinates or skip-save.
                cpu.set(UC_ARM64_REG_X23,1);
                pc.accepted=~0u;
                if(scriptedButton(s.tip)) pc.input->cancel();
                if(pc.trace) std::cout<<format("PC lesson={} key={:x}\n",s.tip,l->keys);
            }
        }
        return cpu.forward(original);
    }
    if(name.starts_with("native.pc.Walk")) {
        if(!pc.readingWalk || cpu.reg(UC_ARM64_REG_X19)!=pc.stick || cpu.arg(0)!=pc.hw)
            return cpu.forward(original);
        if(name=="native.pc.WalkAxes") {
            const int x=int(pc.step.down(K::Right))-int(pc.step.down(K::Left));
            const int y=int(pc.step.down(K::Forward))-int(pc.step.down(K::Back));
            const float scale=.25f/(x && y?std::sqrt(2.f):1.f);
            cpu.store<Axes>(pc.scratch+0x6c,{scale*x,scale*y});
            return pc.scratch;
        }
        return 1;
    }
    if(!pc.ctrl || !pc.usable || cpu.reg(UC_ARM64_REG_X19)!=pc.ctrl) return cpu.forward(original);
    const auto lr=cpu.reg(UC_ARM64_REG_LR),object=cpu.arg(0);
    if(pc.consumed && (name=="native.pc.MouseX" || name=="native.pc.MouseY")) {
        // These two Clamp<float> calls cap a stick at +/-30 units per tick.
        // Preserve the game's FOV, aiming and mount scaling in s9. Yaw can
        // wrap. Pitch cannot travel farther than the full -45 to +30 degree
        // arc, even on a single very large report. Discard excess at the stop.
        float delta=cpu.load<float>(object);
        const auto gain=std::abs(std::bit_cast<float>(u32(cpu.reg(UC_ARM64_REG_S0+9))));
        if(gain>0) {
            if(name=="native.pc.MouseY") delta=std::clamp(delta,-75.f/gain,75.f/gain);
            else delta=std::remainder(delta,360.f/gain);
        }
        cpu.set(UC_ARM64_REG_S0,std::bit_cast<u32>(delta));
        return object;
    }
    if(pc.consumed && name=="native.pc.MouseRotation") {
        // SetRotation(q,1) commits q now and clears its interpolation target.
        // Never change the camera's blend on frames without mouse input.
        cpu.set(UC_ARM64_REG_S0,std::bit_cast<u32>(1.f));
        return cpu.forward(original);
    }
    if(object==pc.stick && ((lr==0x30a2de34 && name=="native.pc.Stick") ||
                            (lr==0x30a2d304 && name=="native.pc.Move"))) {
        // Only this player's synchronous direction calculation sees WASD.
        // Do not set the device's connected flags or overwrite its axes.
        if(pc.readingWalk || cpu.load<u16>(pc.hw)) return cpu.forward(original);
        struct Reading {bool& flag;~Reading(){flag=false;}} reading{pc.readingWalk};
        pc.readingWalk=true;
        return cpu.call(original,{object});
    }
    if(object==pc.hw && !pc.consumed && (pc.step.dx || pc.step.dy)) {
        if((lr==0x30a308c0 || lr==0x30a308dc) && name=="native.pc.Connected") return 1;
        if(lr==0x30a3091c && name=="native.pc.Axes") {
            pc.consumed=true;
            ++pc.reads;
            // Keep the measured slow-pan sensitivity. The previous stick
            // filter advanced 1 - (1 - .30)^2 of a step during sustained input.
            constexpr float gain=.51f;
            cpu.store<Axes>(pc.scratch+0x94,{float(pc.step.dx)*(.02456f*gain),
                                            -float(pc.step.dy)*(.0225f*gain)});
            return pc.scratch;
        }
    }
    return cpu.forward(original);
}
}

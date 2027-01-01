#include "host.hpp"
#include "performance.hpp"
#include "android.hpp"
#include "resource.h"
#include <windows.h>
#include <windowsx.h>
#include <atomic>
#include <chrono>
#include <fstream>
#include <future>
#include <mutex>
#include <sstream>
#include <thread>

namespace sg {
namespace {
using Path=std::filesystem::path;
using Touch=Android::Touch;
constexpr int defaultWidth=2560,defaultHeight=1440;
constexpr UINT finished=WM_APP+1,firstPresent=WM_APP+2;
constexpr auto title=L"Six-Guns: Gang Showdown";
constexpr UINT displayChanged=WM_APP+4;
constexpr auto surface=L"SixGuns.Display";
constexpr auto frameClass=L"SixGuns.Desktop";

struct Event {Touch action;u32 x,y;char key=0;bool cancelled=false;int wheel=0;};
struct Area {int x,y,w,h;};

// Keep recent renderer messages in memory for a failure so normal play
// only writes session.log by default.
class RenderTail final:public std::streambuf {
    static constexpr size_t capacity=128*1024;
    std::vector<char> tail=std::vector<char>(capacity);
    std::mutex guard;
    size_t cursor{},used{};
    std::streamsize xsputn(const char* data,std::streamsize count) override {
        if(count<=0) return 0;
        std::lock_guard lock(guard);
        const auto n=std::min(capacity,size_t(count));
        data+=size_t(count)-n;
        const auto first=std::min(n,capacity-cursor);
        std::memcpy(tail.data()+cursor,data,first);
        std::memcpy(tail.data(),data+first,n-first);
        cursor=(cursor+n)%capacity;
        used=std::min(capacity,used+n);
        return count;
    }
    int_type overflow(int_type c) override {
        if(traits_type::eq_int_type(c,traits_type::eof())) return traits_type::not_eof(c);
        const auto ch=traits_type::to_char_type(c);
        xsputn(&ch,1);
        return c;
    }
public:
    void writeTo(std::ostream& out) const {
        if(used==capacity) out.write(tail.data()+cursor,capacity-cursor);
        out.write(tail.data(),cursor);
    }
};

Area fit(int w,int h) {
    const int scale=std::max(1,std::min(w/16,h/9));
    return {(w-16*scale)/2,(h-9*scale)/2,16*scale,9*scale};
}
// The D3D target and the child HWND both use physical pixels (PMv2).
// Subtract window chrome before fitting. Do not enlarge low-resolution modes.
Area windowed(RECT work,int width,int height,int chromeW,int chromeH) {
    const auto size=fit(std::min(width,int(work.right-work.left)-chromeW),
                        std::min(height,int(work.bottom-work.top)-chromeH));
    const auto w=size.w+chromeW,h=size.h+chromeH;
    return {work.left+(work.right-work.left-w)/2,work.top+(work.bottom-work.top-h)/2,w,h};
}
constexpr DWORD windowStyle=WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN;
Area windowed(RECT work,int width,int height,UINT dpi) {
    RECT r{};
    require(AdjustWindowRectExForDpi(&r,windowStyle,FALSE,0,dpi)!=FALSE,"window decoration metrics");
    return windowed(work,width,height,r.right-r.left,r.bottom-r.top);
}
Event mapPoint(Touch t,int x,int y,int w,int h,int width,int height) {
    const auto scale=[](int p,int size,int target) {
        size=std::max(size,1);
        return u32(std::clamp(p,0,size-1)*int64_t(target)/size);
    };
    return {t,scale(x,w,width),scale(y,h,height)};
}

// Never drop the release of a press we accepted. Moves can be merged while a
// long guest callback is in flight. A short click spans two guest callbacks.
class Mouse {
    std::deque<Event> queue;
    std::mutex mutex;
    bool pressed=false;
    Event last{};
public:
    void type(char c) {
        std::lock_guard guard(mutex);
        if(queue.size()<61) queue.push_back({Touch::Up,0,0,c});
    }
    void wheel(int delta) {
        std::lock_guard guard(mutex);
        if(!pressed && queue.size()<61) queue.push_back({Touch::Up,0,0,0,false,delta});
    }
    bool put(Event e) {
        std::lock_guard guard(mutex);
        if(e.action==Touch::Down) {
            if(pressed || queue.size()>61) return false;
            pressed=true;
        } else if(!pressed) return false;
        else if(e.action==Touch::Up) pressed=false;
        if(e.action==Touch::Move && last.x==e.x && last.y==e.y) return true;
        if(e.action==Touch::Move && !queue.empty() && queue.back().action==Touch::Move)
            queue.back()=e;
        else queue.push_back(e);
        last=e;
        return true;
    }
    void cancel() {
        std::lock_guard guard(mutex);
        if(pressed) queue.push_back({Touch::Up,last.x,last.y,0,true});
        pressed=false;
    }
    bool pending() {
        std::lock_guard guard(mutex);return pressed || !queue.empty();
    }
    std::optional<Event> pop() {
        std::lock_guard guard(mutex);
        if(queue.empty()) return {};
        auto e=queue.front();
        queue.pop_front();
        return e;
    }
};

Path executable() {
    std::wstring file(32768,0);
    auto length=GetModuleFileNameW(nullptr,file.data(),DWORD(file.size()));
    require(length && length<file.size(),"executable path");
    file.resize(length);
    return Path(file).parent_path();
}
// Prefer the high-performance class for the serial emulation thread only.
// Preserve user-selected CPU sets. Do not change process priority, affinity,
// the system power plan, or placement of audio/texture workers.
static void selectGameCores(std::ostream& log) {
    const auto mode=hostOption("SG_CORES");
    if(mode=="auto") {log<<"PLACEMENT Windows default\n";return;}
    THREAD_POWER_THROTTLING_STATE qos{THREAD_POWER_THROTTLING_CURRENT_VERSION,
                                      THREAD_POWER_THROTTLING_EXECUTION_SPEED,0};
    auto enabled=SetThreadInformation(GetCurrentThread(),ThreadPowerThrottling,&qos,sizeof(qos));
    log<<"PLACEMENT execution_speed_throttling_off="<<bool(enabled)<<'\n';
    DWORD used=0;
    if(!GetProcessDefaultCpuSets(GetCurrentProcess(),nullptr,0,&used) || used) {
        log<<"PLACEMENT preserve process sets\n";return;
    }
    if(!GetThreadSelectedCpuSets(GetCurrentThread(),nullptr,0,&used) || used) {
        log<<"PLACEMENT preserve thread sets\n";return;
    }
    DWORD bytes=0;
    GetSystemCpuSetInformation(nullptr,0,&bytes,GetCurrentProcess(),0);
    if(!bytes || bytes>1024*1024) return;
    Buffer storage(bytes);
    if(!GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(storage.data()),
                                   bytes,&bytes,GetCurrentProcess(),0)) return;
    std::map<unsigned,std::vector<ULONG>> classes;
    std::map<unsigned,string> cores;
    for(size_t i=0;i<bytes;) {
        auto p=reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(storage.data()+i);
        if(bytes-i<sizeof(*p) || p->Size<sizeof(*p) || p->Size>bytes-i) return;
        if(p->Type==CpuSetInformation) {
            auto c=p->CpuSet;
            if(!c.Allocated || c.AllocatedToTargetProcess) {
                classes[c.EfficiencyClass].push_back(c.Id);
                cores[c.EfficiencyClass]+=format(" {}.{}",c.Group,c.LogicalProcessorIndex);
            }
        }
        i+=p->Size;
    }
    if(classes.size()<2) {log<<"PLACEMENT single class\n";return;}
    const auto& [speed,ids]=*classes.rbegin();
    auto ok=SetThreadSelectedCpuSets(GetCurrentThread(),ids.data(),ULONG(ids.size()));
    log<<format("PLACEMENT classes={} preferred={} applied={} logical={}\n",
                classes.size(),speed,bool(ok),cores.at(speed));
}
// Wall intervals between actual DXGI presents. Keep load transitions and
// single hitches, reset after minimization so desktop idle is not a frame.
struct FrameWindow {
    std::array<double,300> ms{};
    double previous{};
    unsigned next{},count{};
    void push(double now) {
        if(previous>0 && now>previous) {
            ms[next]=(now-previous)*1000;
            next=(next+1)%ms.size();
            if(count<ms.size()) ++count;
        }
        previous=now;
    }
    struct Tail {double low,p99,worst;unsigned missed;};
    Tail stats() const {
        if(!count) return {};
        auto sorted=ms;
        std::sort(sorted.begin(),sorted.begin()+count);
        auto k=(count+99)/100;
        double total=0;
        for(unsigned i=count-k;i<count;++i) total+=sorted[i];
        auto late=std::count_if(sorted.begin(),sorted.begin()+count,[](double t){return t>1000./30;});
        return {1000*k/total,sorted[(count*99+99)/100-1],sorted[count-1],unsigned(late)};
    }
};

struct Desktop {
    GameFiles files;
    StartupArt startup;
    std::atomic<bool> inWorld{},locked{};
    ULONGLONG startTime{};
    // The game's input surface stays fixed while D3D changes resolution.
    int width=defaultWidth,height=defaultHeight;
    DisplaySettings initial;
    int outputHeight=defaultHeight;
    std::atomic<int> clientHeight{};
    std::atomic<int> shortcutFullscreen{-1};
    HWND top{},view{};
    Mouse mouse;
    PcInput controls;
    std::atomic<bool> shopLesson=false;
    bool manual=false,alt=false,registered=false;
    // All cursor APIs belong to the window thread. Never clip a background
    // window. No system cursor visibility counter changes.
    void unlock() {
        if(locked.exchange(false)) {
            controls.cancel();
            ClipCursor(nullptr);
            SetCursor(LoadCursorW(nullptr,IDC_ARROW));
            mouse.cancel();
        }
    }
    void syncCursor() {
        controls.cursor(manual || alt);
        if(!view || !registered || !inWorld || shopLesson || manual || alt ||
           !ready || editing || exiting || minimized || failed || GetForegroundWindow()!=top ||
           GetFocus()!=top || !IsWindowVisible(view) || GetCapture()!=nullptr) {
            unlock();return;
        }
        RECT r{};
        if(!GetClientRect(view,&r) || r.right<=1 || r.bottom<=1) {unlock();return;}
        MapWindowPoints(view,nullptr,reinterpret_cast<POINT*>(&r),2);
        RECT visible{},desk{GetSystemMetrics(SM_XVIRTUALSCREEN),GetSystemMetrics(SM_YVIRTUALSCREEN),0,0};
        desk.right=desk.left+GetSystemMetrics(SM_CXVIRTUALSCREEN);
        desk.bottom=desk.top+GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if(!IntersectRect(&visible,&desk,&r) || !ClipCursor(&visible)) {unlock();return;}
        if(!locked.exchange(true))
            SetCursorPos((visible.left+visible.right)/2,(visible.top+visible.bottom)/2);
        SetCursor(nullptr);
    }
    void relative(LPARAM l) {
        if(!locked || GetForegroundWindow()!=top) return;
        RAWINPUT raw{};
        UINT bytes=sizeof(raw);
        if(GetRawInputData(reinterpret_cast<HRAWINPUT>(l),RID_INPUT,&raw,&bytes,sizeof(RAWINPUTHEADER))==UINT(-1) ||
           raw.header.dwType!=RIM_TYPEMOUSE || (raw.data.mouse.usFlags&MOUSE_MOVE_ABSOLUTE)) return;
        controls.motion(raw.data.mouse.lLastX,raw.data.mouse.lLastY);
    }
    std::atomic<bool> exiting{},minimized{},ready{},failed{};
    std::atomic<unsigned> frames{},displayed{};
    bool borderless=false,done=false;
    WINDOWPLACEMENT placement{sizeof(WINDOWPLACEMENT)};
    Path session;
    std::ofstream log;
    std::thread render;
    std::atomic<bool> editing{};
    void logTarget(const DisplaySettings& d) {
        const char* mode=d.aa==AntiAliasing::SMAA?"SMAA-1x":d.aa==AntiAliasing::FXAA?"FXAA":"off";
        log<<format("TARGET width={} height={} fps={} vsync={} fullscreen={} aa={} anisotropy={} xess={} xess_fg={} shading={} shadows={}\n",
                    d.width(),d.height,d.fps,int(d.vsync),int(d.fullscreen),mode,d.anisotropy,d.xess,int(d.xessFg),int(d.enhancedShading),int(d.enhancedShadows))<<std::flush;
    }

    void run(std::ofstream& trace) {
        using namespace std::chrono;
        const auto start=steady_clock::now();
        auto seconds=[&] {return duration<double>(steady_clock::now()-start).count();};
        selectGameCores(log);
        const auto home=executable();
        const auto name=format(L"Local\\SixGunsPC-{}",std::hash<std::wstring>{}(home.wstring()));
        std::unique_ptr<void,decltype(&CloseHandle)> lock(CreateMutexW(nullptr,FALSE,name.c_str()),CloseHandle);
        const auto status=GetLastError();
        require(lock && status!=ERROR_ALREADY_EXISTS,"game profile already open");
        Zip apk(files.apkBytes());
        const auto expansions=files.expansions();
        log<<"INPUT "<<(files.hasBundledApk()?"bundled_apk=1 ":"standalone apk=1 ")<<(files.hasBundledObb()?"bundled_obb=2":"external_obb=2")<<" read_only=true\n";
        logTarget(initial);
        Perf::verbose=false;
        Android host;
        host.onCancel([&]{return exiting.load();});
        host.startDirect(apk,expansions);
        auto profile=home/L"offline.sav";
        const auto audio=hostOption("SG_AUDIO");
        host.playAudio=audio!="off";
        host.muteAudio=audio=="mute";
        log<<"SOUND output="<<(!host.playAudio?"paced":host.muteAudio?"muted":"normal")<<'\n'<<std::flush;
        host.loadProfile(profile);
        host.useAsyncCommit();
        host.lifecycle(width,height);
        host.usePcInput(controls);
        host.video.current=initial;
        unsigned shown=0;
        auto sample=seconds();
        auto counters=host.xeStats();
        auto logXe=[&](double now) {
            const auto& d=host.video.current;
            if(!d.xess && !d.xessFg) return;
            const auto current=host.xeStats();
            log<<format("XESS input={}x{} sr_available={} fg_available={} sr_frames={} fg_requests={} generated={} output_fps={:.1f}\n",
                current.inputWidth,current.inputHeight,current.srAvailable,current.fgAvailable,current.sr-counters.sr,
                current.fg-counters.fg,current.generated-counters.generated,
                (shown+current.generated-counters.generated)/(now-sample));
            counters=current;
        };
        auto applyDisplay=[&] {
            const auto& d=host.video.current;
            PostMessageW(top,displayChanged,d.height,d.fullscreen);
            const auto prefs=home/L"graphics.ini";
            if(!d.writeFile(prefs)) log<<"DISPLAY could not save graphics.ini\n";
            logTarget(d);
            counters=host.xeStats();
            host.video.applied=false;
            sample=seconds();shown=0;
        };
        FrameWindow pacing;
        int loggedHeight=0,loggedTarget=0;
        bool inMenu=false;
        while(!exiting) {
            if(minimized) {
                pacing={};
                std::this_thread::sleep_for(milliseconds(40));
                sample=seconds();shown=0;
                continue;
            }
            const double startWork=seconds();
            Perf::fenceNs=Perf::swapNs=Perf::peerNs=0;
            Perf::render={};
            auto threadTime=[] {
                FILETIME a{},b{},k{},u{};
                GetThreadTimes(GetCurrentThread(),&a,&b,&k,&u);
                return std::bit_cast<u64>(k)+std::bit_cast<u64>(u);
            };
            const auto cpuBegin=threadTime();
            if(const auto mode=shortcutFullscreen.exchange(-1);mode>=0) {
                host.video.current.fullscreen=mode!=0;
                host.video.draft.fullscreen=mode!=0;
                host.video.applied=true;
            }
            // Process keys in the same FIFO as mouse input. In particular, a
            // key typed just after a click must not overtake that click.
            while(true) {
                auto inputEvent=mouse.pop();
                if(!inputEvent) break;
                auto [action,x,y,key,cancelled,wheel]=*inputEvent;
                if(wheel) {host.pcMapWheel(wheel);continue;}
                if(cancelled) host.cancelClick();
                if(key) {host.key(key);continue;}
                if(action==Touch::Down && host.editing()) host.key('\r');
                host.pointer(action,x,y);
                log<<format("MOUSE t={:.3f} frame={} action={} x={} y={}\n",seconds(),frames.load(),u32(action),x,y)<<std::flush;
                break;
            }
            const auto before=host.drawCount();
            const double entered=seconds();
            host.frame(true);
            const double updated=seconds();
            editing=host.editing();
            if(host.video.applied) {
                applyDisplay();
                pacing={};
            }
            const auto state=host.ui();
            const bool world=state.pcWorld() && !editing && !host.video.open();
            const bool shopping=world && state.tutorial && state.tip==33;
            const bool cursorChange=shopLesson.exchange(shopping)!=shopping;
            if(inWorld.exchange(world)!=world || cursorChange) {
                log<<format("VIEW frame={} world={} {}\n",frames.load(),world,state.describe())<<std::flush;
                if(!world) {controls.cancel();mouse.cancel();}
                PostMessageW(top,WM_APP+3,0,0);
            }
            const double pending=seconds();
            host.checkpoint();
            const double saved=seconds();
            ++frames;
            if(exiting) break;
            if(!inMenu && host.characterDrawCount()) {
                log<<format("CHARACTER t={:.3f} frame={}\n",seconds(),frames.load())<<std::flush;
                inMenu=true;
            }
            if(host.drawCount()!=before && host.present(view,host.drawCount()-before)) {
                const int shownHeight=clientHeight.load(),target=host.video.current.height;
                if(shownHeight && (shownHeight!=loggedHeight || target!=loggedTarget)) {
                    log<<format("DISPLAY render={}x{} display={}x{} one_to_one={}\n",
                        target*16/9,target,shownHeight*16/9,shownHeight,target==shownHeight);
                    loggedHeight=shownHeight;loggedTarget=target;
                }
                auto at=seconds();
                if(pacing.previous && at-pacing.previous>=.080)
                    log<<format("HITCH t={:.3f} frame={} ms={:.2f} draws={} gap_ms={:.2f} input_ms={:.2f} update_ms={:.2f} ui_ms={:.2f} save_ms={:.2f} display_ms={:.2f} cpu_ms={:.2f} fence_ms={:.2f} swap_ms={:.2f} peer_ms={:.2f}{}\n",
                        at,frames.load(),1000*(at-pacing.previous),host.drawCount()-before,
                        1000*(startWork-pacing.previous),1000*(entered-startWork),1000*(updated-entered),
                        1000*(pending-updated),1000*(saved-pending),1000*(at-saved),
                        (threadTime()-cpuBegin)*1e-4,Perf::fenceNs*1e-6,Perf::swapNs*1e-6,Perf::peerNs*1e-6,Perf::render.fields())<<std::flush;
                pacing.push(at);
                ++displayed;
                ++shown;
                if(!ready.exchange(true)) {
                    log<<format("PRESENT t={:.3f} frame={} size={}x{}\n",seconds(),frames.load(),
                               host.video.current.width(),host.video.current.height)<<std::flush;
                    PostMessageW(top,firstPresent,0,0);
                }
            }
            const auto now=seconds();
            if(now-sample>=2) {
                if(trace.is_open()) {
                    trace.flush();
                    if(trace.tellp()>=16*1024*1024) trace.close();
                }
                if(pacing.count>=100) {
                    const auto tail=pacing.stats();
                    log<<format("PACING t={:.2f} n={} low1={:.2f} p99_ms={:.2f} worst_ms={:.2f} missed30={}\n",
                        now,pacing.count,tail.low,tail.p99,tail.worst,tail.missed);
                }
                logXe(now);
                log<<format("STATS t={:.2f} frames={} presents={} draws={} fps={:.1f} motion_frames={}\n",
                            now,frames.load(),displayed.load(),host.drawCount(),shown/(now-sample),host.motionFrames())<<std::flush;
                sample=now;shown=0;
            }
        }
        host.finishCommit();
        std::cout<<"PROFILE commits completed\n";
    }

    void worker() {
        const auto option=hostOption("SG_RENDER_TRACE");
        std::ofstream trace;
        if(option=="1") trace.open(session/L"renderer.log");
        RenderTail tail;
        const bool detailed=trace.is_open();
        std::streambuf* output=&tail;
        if(detailed) output=trace.rdbuf();
        auto* prior=std::cout.rdbuf(output);
        const auto old=std::cout.flags();
        std::cout<<std::nounitbuf;
        try {run(trace);}
        catch(const std::exception& ex) {
            if(!exiting) {
                failed=true;
                log<<"STOP "<<ex.what()<<std::endl;
            }
        }
        std::cout.rdbuf(prior);
        std::cout.flags(old);
        if(failed && !detailed) {
            std::ofstream diagnostic(session/L"renderer.log",std::ios::binary);
            tail.writeTo(diagnostic);
        }
        log<<"END frames="<<frames<<" presents="<<displayed<<std::endl;
        PostMessageW(top,finished,0,0);
    }

    void resize() {
        RECT r{};
        GetClientRect(top,&r);
        const auto a=fit(r.right,r.bottom);
        if(view && SetWindowPos(view,nullptr,a.x,a.y,a.w,a.h,SWP_NOZORDER|SWP_NOACTIVATE))
            clientHeight=a.h;
    }
    void fullscreen() {
        if(!borderless) {
            MONITORINFO monitor{sizeof(MONITORINFO)};
            if(!GetWindowPlacement(top,&placement) || !GetMonitorInfoW(MonitorFromWindow(top,MONITOR_DEFAULTTONEAREST),&monitor)) return;
            const auto r=monitor.rcMonitor;
            SetWindowLongPtrW(top,GWL_STYLE,WS_POPUP|WS_VISIBLE|WS_CLIPCHILDREN);
            SetWindowPos(top,HWND_TOP,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_FRAMECHANGED);
        } else {
            SetWindowLongPtrW(top,GWL_STYLE,WS_OVERLAPPEDWINDOW|WS_VISIBLE|WS_CLIPCHILDREN);
            SetWindowPlacement(top,&placement);
            SetWindowPos(top,nullptr,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_FRAMECHANGED);
        }
        borderless=!borderless;
    }
    void actualSize(bool allowFullscreen=true) {
        const int targetWidth=outputHeight*16/9;
        // F10 is idempotent on an already pixel-matched fullscreen monitor.
        if(allowFullscreen && borderless && clientHeight==outputHeight) return;
        if(borderless) fullscreen();
        if(IsZoomed(top)) ShowWindow(top,SW_RESTORE);
        MONITORINFO monitor{sizeof(MONITORINFO)};
        if(!GetMonitorInfoW(MonitorFromWindow(top,MONITOR_DEFAULTTONEAREST),&monitor)) return;
        auto r=windowed(monitor.rcWork,targetWidth,outputHeight,GetDpiForWindow(top));
        SetWindowPos(top,nullptr,r.x,r.y,r.w,r.h,SWP_NOZORDER|SWP_NOACTIVATE);
        auto full=fit(monitor.rcMonitor.right-monitor.rcMonitor.left,monitor.rcMonitor.bottom-monitor.rcMonitor.top);
        RECT client{};
        GetClientRect(view,&client);
        // A native-size monitor lacks room for a title bar at 1:1.
        if(allowFullscreen && (client.right!=targetWidth || client.bottom!=outputHeight) &&
           full.w==targetWidth && full.h==outputHeight)
            fullscreen();
        if(allowFullscreen) shortcutFullscreen=int(borderless);
        refresh();
    }
    void release(bool cancelMovement=true) {
        if(cancelMovement) {controls.cancel();alt=false;unlock();}
        mouse.cancel();
        if(GetCapture()==view) ReleaseCapture();
    }
    void refresh() {
        if(!ready || failed) InvalidateRect(top,nullptr,FALSE);
    }

    void paint() {
        PAINTSTRUCT ps{};
        auto dc=BeginPaint(top,&ps);
        RECT r{};
        GetClientRect(top,&r);
        if(!failed && !startup.pixels.empty()) {
            const auto a=fit(r.right,r.bottom);
            startup.frame(unsigned((GetTickCount64()-startTime)/120));
            BITMAPINFO info{};
            auto& h=info.bmiHeader;
            h.biSize=sizeof(h);
            h.biWidth=StartupArt::width;
            h.biHeight=-StartupArt::height;
            h.biPlanes=1;
            h.biBitCount=32;
            h.biCompression=BI_RGB;
            SetStretchBltMode(dc,HALFTONE);
            SetBrushOrgEx(dc,0,0,nullptr);
            StretchDIBits(dc,a.x,a.y,a.w,a.h,0,0,h.biWidth,-h.biHeight,
                          startup.pixels.data(),&info,DIB_RGB_COLORS,SRCCOPY);
            ExcludeClipRect(dc,a.x,a.y,a.x+a.w,a.y+a.h);
        }
        if(!failed) FillRect(dc,&r,static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        else {
            const auto bg=CreateSolidBrush(RGB(22,19,18));
            FillRect(dc,&r,bg);
            DeleteObject(bg);
            const auto dpi=GetDpiForWindow(top);
            const int cy=r.bottom/2;
            auto line=[&](const std::wstring& caption,int points,int y,int weight,COLORREF rgb) {
                auto font=CreateFontW(-MulDiv(points,dpi,72),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                    OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,
                    L"Segoe UI");
                auto old=SelectObject(dc,font);
                SetBkMode(dc,TRANSPARENT);
                SetTextColor(dc,rgb);
                auto bounds=r;
                bounds.top=cy+MulDiv(y,dpi,96);
                DrawTextW(dc,caption.c_str(),-1,&bounds,DT_CENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
                SelectObject(dc,old);
                DeleteObject(font);
            };
            line(L"Six-Guns",28,-82,FW_BOLD,RGB(241,198,125));
            line(L"The game stopped. See the session log for details.",13,2,FW_NORMAL,RGB(246,238,221));
            line((session/L"session.log").wstring(),10,47,FW_NORMAL,RGB(187,171,154));
        }
        EndPaint(top,&ps);
    }

    void onWheel(WPARAM w) {
        if(!ready || failed || editing || exiting) return;
        const int delta=GET_WHEEL_DELTA_WPARAM(w);
        if(locked && inWorld) controls.wheel(delta,(GET_KEYSTATE_WPARAM(w)&MK_CONTROL)!=0);
        else if(!inWorld) mouse.wheel(delta);
    }
    LRESULT message(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
        if(hwnd==view) {
            switch(msg) {
                case WM_MOUSEWHEEL:
                    onWheel(w);
                    return 0;
                case WM_RBUTTONDOWN:case WM_RBUTTONUP:
                case WM_LBUTTONDOWN:case WM_MOUSEMOVE:case WM_LBUTTONUP: {
                    if(!ready || failed || exiting) return 0;
                    if(locked) {
                        if(inWorld && msg!=WM_MOUSEMOVE)
                            controls.key(msg==WM_LBUTTONDOWN || msg==WM_LBUTTONUP?VK_LBUTTON:VK_RBUTTON,
                                         msg==WM_LBUTTONDOWN || msg==WM_RBUTTONDOWN);
                        return 0;
                    }
                    if(msg==WM_RBUTTONDOWN || msg==WM_RBUTTONUP) return 0;
                    if(msg==WM_MOUSEMOVE && !(w&MK_LBUTTON)) return 0;
                    RECT r{};
                    GetClientRect(view,&r);
                    auto e=mapPoint(msg==WM_LBUTTONDOWN?Touch::Down:msg==WM_LBUTTONUP?Touch::Up:Touch::Move,
                                    GET_X_LPARAM(l),GET_Y_LPARAM(l),r.right,r.bottom,width,height);
                    if(mouse.put(e)) {
                        if(msg==WM_LBUTTONDOWN) {SetFocus(top);SetCapture(view);}
                        if(msg==WM_LBUTTONUP) release(false);
                    }
                    return 0;
                }
                case WM_SETCURSOR:
                    if(locked) {SetCursor(nullptr);return TRUE;}
                    break;
                case WM_CAPTURECHANGED:
                    mouse.cancel();PostMessageW(top,WM_APP+3,0,0);return 0;
                case WM_CANCELMODE:release();return 0;
                case WM_ERASEBKGND:return 1;
            }
            return DefWindowProcW(hwnd,msg,w,l);
        }
        switch(msg) {
            case WM_APP+3:syncCursor();return 0;
            case displayChanged: {
                const bool resized=int(w)!=outputHeight;
                outputHeight=int(w);
                if(borderless!=bool(l)) fullscreen();
                if(!borderless && resized) actualSize(false);
                return 0;
            }
            case WM_INPUT:relative(l);break;
            case WM_MOUSEWHEEL:
                onWheel(w);
                return 0;
            case WM_SETFOCUS:PostMessageW(top,WM_APP+3,0,0);break;
            case WM_MOVE:if(locked) syncCursor();break;
            case WM_ENTERSIZEMOVE:release();break;
            case WM_EXITSIZEMOVE:syncCursor();break;
            case WM_GETMINMAXINFO:
                reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize={512,330};return 0;
            case WM_DPICHANGED: {
                auto rect=*reinterpret_cast<RECT*>(l);
                // PMv2's suggested rectangle scales the entire window. Keep
                // physical pixels unchanged for an existing 1:1 client when
                // moving between monitors. Respect manual resize choices.
                MONITORINFO monitor{sizeof(MONITORINFO)};
                if(view && GetMonitorInfoW(MonitorFromRect(&rect,MONITOR_DEFAULTTONEAREST),&monitor)) {
                    if(borderless) rect=monitor.rcMonitor;
                    else if(!IsZoomed(top) && clientHeight==outputHeight) {
                        const auto& work=monitor.rcWork;
                        const auto a=windowed(work,outputHeight*16/9,outputHeight,LOWORD(w));
                        if(a.w<=work.right-work.left && a.h<=work.bottom-work.top) {
                            rect.left=std::clamp(rect.left,work.left,work.right-a.w);
                            rect.top=std::clamp(rect.top,work.top,work.bottom-a.h);
                            rect.right=rect.left+a.w;rect.bottom=rect.top+a.h;
                        }
                    }
                }
                SetWindowPos(hwnd,nullptr,rect.left,rect.top,rect.right-rect.left,rect.bottom-rect.top,SWP_NOZORDER|SWP_NOACTIVATE);
                return 0;
            }
            case WM_SIZE:
                minimized=w==SIZE_MINIMIZED;
                if(minimized) release();
                else {resize();if(locked) syncCursor();}
                return 0;
            case WM_KILLFOCUS:case WM_CANCELMODE:release();break;
            case WM_ACTIVATEAPP:if(!w) release();break;
            case WM_KEYUP:
                if(w==VK_MENU) {alt=false;syncCursor();return 0;}
                if(controls.key(unsigned(w),false)) return 0;
                break;
            case WM_SYSKEYDOWN:
                if(w==VK_MENU) {alt=true;syncCursor();return 0;}
                if(w==VK_F10) {if(!(l&(1<<30))) actualSize();return 0;}
                break;
            case WM_SYSKEYUP:
                if(w==VK_MENU) {alt=false;syncCursor();return 0;}
                if(w==VK_F10) return 0;
                break;
            case WM_KEYDOWN:
                if(!editing && ready && !exiting && !(l&(1<<30))) {
                    if(w==VK_F9) {manual=!manual;syncCursor();return 0;}
                    if(inWorld && !alt && (locked || (PcInput::button(unsigned(w))&PcInput::menus))
                       && controls.key(unsigned(w),true)) return 0;
                }
                if(w==VK_F10) {if(!(l&(1<<30))) actualSize();return 0;}
                if(w==VK_F11 && !(l&(1<<30))) {fullscreen();shortcutFullscreen=int(borderless);return 0;}
                break;
            case WM_CHAR: {
                auto ch=w;
                if(ch>=0xff10 && ch<=0xff19) ch='0'+(ch-0xff10);
                if(ready && (editing || !inWorld) && ((ch>=32 && ch<127) || ch==8 || ch==13 || ch==27))
                    mouse.type(char(ch));
                return 0;
            }
            case WM_ERASEBKGND:return 1;
            case WM_PAINT:paint();return 0;
            case firstPresent:
                if(!exiting) {ShowWindow(view,SW_SHOWNOACTIVATE);refresh();}
                startup={};
                SetTimer(top,1,500,nullptr);
                return 0;
            case WM_TIMER:if(!locked && !GetCapture()) syncCursor();refresh();return 0;
            case WM_CLOSE:
                if(done) DestroyWindow(hwnd);
                else {release();exiting=true;refresh();}
                return 0;
            case finished:
                release();done=true;
                if(exiting || !failed) DestroyWindow(hwnd);
                else {ShowWindow(view,SW_HIDE);refresh();}
                return 0;
            case WM_DESTROY:unlock();PostQuitMessage(0);return 0;
        }
        return DefWindowProcW(hwnd,msg,w,l);
    }

    static LRESULT CALLBACK windowProc(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
        auto* app=reinterpret_cast<Desktop*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if(msg==WM_NCCREATE) {
            auto* params=reinterpret_cast<CREATESTRUCTW*>(l);
            app=static_cast<Desktop*>(params->lpCreateParams);
            SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(app));
            if(params->style&WS_CHILD) app->view=hwnd;
            else app->top=hwnd;
        }
        return app?app->message(hwnd,msg,w,l):DefWindowProcW(hwnd,msg,w,l);
    }
    int show() {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        const auto instance=GetModuleHandleW(nullptr);
        const auto loadIcon=[instance](int xMetric,int yMetric) {
            return static_cast<HICON>(LoadImageW(instance,MAKEINTRESOURCEW(IDI_SIXGUNS),IMAGE_ICON,
                GetSystemMetrics(xMetric),GetSystemMetrics(yMetric),LR_SHARED));
        };
        WNDCLASSEXW wc{};
        wc.cbSize=sizeof(wc);
        wc.lpfnWndProc=windowProc;
        wc.hInstance=instance;
        wc.hIcon=loadIcon(SM_CXICON,SM_CYICON);
        wc.hIconSm=loadIcon(SM_CXSMICON,SM_CYSMICON);
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        wc.lpszClassName=frameClass;
        require(RegisterClassExW(&wc)!=0,"desktop class");
        wc.lpszClassName=surface;
        require(RegisterClassExW(&wc)!=0,"surface class");
        RECT work{};
        require(SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0)!=FALSE,"monitor work area");
        outputHeight=initial.height;
        const auto area=windowed(work,initial.width(),initial.height,GetDpiForSystem());
        session=executable()/L"sessions"/format(L"run-{}-{}",GetTickCount64(),GetCurrentProcessId());
        require(std::filesystem::create_directories(session),"session directory");
        log.open(session/L"session.log");
        require(log.good(),"session log");
        startup.load(files.expansions().main);
        startTime=GetTickCount64();
        require(CreateWindowExW(0,frameClass,title,windowStyle,area.x,area.y,
            area.w,area.h,nullptr,nullptr,instance,this)!=nullptr,"game window");
        require(CreateWindowExW(0,surface,L"",WS_CHILD,0,0,area.w,area.h,top,nullptr,instance,this)!=nullptr,"display");
        resize();
        RAWINPUTDEVICE device{1,2,0,top};
        registered=RegisterRawInputDevices(&device,1,sizeof(device))!=FALSE;
        log<<"INPUT raw_mouse="<<registered<<'\n';
        ShowWindow(top,SW_SHOWNORMAL);
        if(initial.fullscreen) fullscreen();
        RECT shown{};
        GetClientRect(view,&shown);
        log<<format("WINDOW monitor={}x{} work={}x{} dpi={} render={}x{} display={}x{} one_to_one={}\n",
            GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN),work.right-work.left,work.bottom-work.top,
            GetDpiForWindow(top),initial.width(),initial.height,shown.right,shown.bottom,
            shown.right==initial.width() && shown.bottom==initial.height)<<std::flush;
        refresh();
        UpdateWindow(top);
        SetTimer(top,1,120,nullptr);
        render=std::thread(&Desktop::worker,this);
        MSG event{};
        while(GetMessageW(&event,nullptr,0,0)>0) {
            TranslateMessage(&event);
            DispatchMessageW(&event);
        }
        exiting=true;
        render.join();
        return failed?3:0;
    }
};
} // namespace

int desktop(bool verifyFiles,int overrideHeight) try {
    Desktop app;
    app.files=GameFiles::open(executable()/L"GameFiles");
    if(verifyFiles) return 0;
    app.initial=DisplaySettings::readFile(executable()/L"graphics.ini");
    if(overrideHeight) app.initial.height=overrideHeight;
    if(app.initial.height==1080) {app.width=1920;app.height=1080;}
    return app.show();
} catch(const std::exception& ex) {
    if(verifyFiles) return 2;
    MessageBoxA(nullptr,ex.what(),"Six-Guns",MB_ICONERROR);
    return 1;
}
} // namespace sg

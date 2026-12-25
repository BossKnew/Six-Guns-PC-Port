// Intel XeSS 3.0.2 for the Windows D3D12 host. All SDK contexts and
// swap-chain operations live on the render thread, never in the guest.
namespace xe {
struct Library {
    HMODULE module{};
    ~Library() {if(module) FreeLibrary(module);}
    static std::filesystem::path path(const wchar_t* dll) {
        wchar_t name[32768];
        auto n=GetModuleFileNameW(nullptr,name,DWORD(std::size(name)));
        if(!n || n==std::size(name)) return {};
        return std::filesystem::path(name).parent_path()/dll;
    }
    bool load(const wchar_t* dll) {
        if(!module) module=LoadLibraryExW(path(dll).c_str(),nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_APPLICATION_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!module) std::cout<<format("XESS load failed win32={}\n",GetLastError());
        return module!=nullptr;
    }
    template<typename Fn> bool bind(Fn& fn,const char* name) const {
        fn=std::bit_cast<Fn>(GetProcAddress(module,name));
        if(!fn) std::cout<<format("XESS missing entry {}\n",name);
        return fn!=nullptr;
    }
};
#define XE_SR_API(X) X(xessD3D12CreateContext) X(xessD3D12Init) X(xessD3D12Execute) \
    X(xessForceLegacyScaleFactors) X(xessGetOptimalInputResolution) X(xessDestroyContext) X(xessSetLoggingCallback)
#define XE_LL_API(X) X(xellD3D12CreateContext) X(xellDestroyContext) X(xellSetSleepMode) \
    X(xellSleep) X(xellAddMarkerData)
#define XE_FG_API(X) X(xefgSwapChainD3D12CreateContext) X(xefgSwapChainSetLatencyReduction) \
    X(xefgSwapChainD3D12InitFromSwapChainDesc) X(xefgSwapChainD3D12GetSwapChainPtr) \
    X(xefgSwapChainDestroy) X(xefgSwapChainD3D12TagFrameResource) X(xefgSwapChainTagFrameConstants) \
    X(xefgSwapChainSetPresentId) X(xefgSwapChainSetEnabled) X(xefgSwapChainGetLastPresentStatus) \
    X(xefgSwapChainSetNumInterpolatedFrames) X(xefgSwapChainSetLoggingCallback)
struct Runtime {
    Library srLib,llLib,fgLib;
#define XE_MEMBER(name) decltype(&::name) name{};
    XE_SR_API(XE_MEMBER)
    XE_LL_API(XE_MEMBER)
    XE_FG_API(XE_MEMBER)
#undef XE_MEMBER
    using Clock=std::chrono::steady_clock;
    xess_context_handle_t sr{};
    xell_context_handle_t ll{};
    xefg_swapchain_handle_t fg{};
    bool canSR=false,canFG=false,enabled=false,started=false,rendering=false;
    unsigned frameId=0;
    u64 executed=0,requested=0,generated=0,rejected=0;
    Clock::time_point interval{};
    u32 intervalFrames=0,intervalPresents=0;
    xess_2d_t input{};
    xefg_swapchain_frame_constant_data_t constants{};
    void detect(ID3D12Device* device) {
        D3D12_FEATURE_DATA_SHADER_MODEL sm{D3D_SHADER_MODEL_6_4};
        if(FAILED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL,&sm,sizeof(sm))) ||
           sm.HighestShaderModel<D3D_SHADER_MODEL_6_4) return;
        auto file=[](const wchar_t* dll) {return GetFileAttributesW(Library::path(dll).c_str())!=INVALID_FILE_ATTRIBUTES;};
        canSR=file(L"libxess.dll");
        canFG=file(L"libxess_fg.dll") && file(L"libxell.dll");
    }
    static bool ok(int result,const char* operation) {
        if(result) std::cout<<format("XESS {} result={}\n",operation,result);
        return result>=0;
    }
    void destroySR() {
        if(sr) ok(xessDestroyContext(sr),"destroy SR");
        sr=nullptr;
    }
    bool initSR(ID3D12Device* device,unsigned w,unsigned h,int mode) {
        if(!canSR || !srLib.load(L"libxess.dll")) return false;
#define XE_BIND(name) if(!srLib.bind(name,#name)) return false;
        XE_SR_API(XE_BIND)
#undef XE_BIND
        if(!ok(xessD3D12CreateContext(device,&sr),"create SR") || !sr) return false;
        xessSetLoggingCallback(sr,XESS_LOGGING_LEVEL_WARNING,
            [](const char* msg,xess_logging_level_t) {std::cout<<format("XESS SR {}\n",msg);});
        // Keep Intel's named presets and request 2.0x / 1.7x / 1.5x for
        // Performance / Balanced / Quality before init and the size query.
        if(!ok(xessForceLegacyScaleFactors(sr,true),"set SR scale factors")) return false;
        static constexpr xess_quality_settings_t quality[]={
            XESS_QUALITY_SETTING_QUALITY,XESS_QUALITY_SETTING_BALANCED,XESS_QUALITY_SETTING_PERFORMANCE};
        static_assert(std::size(quality)+1==DisplaySettings::scales.size());
        xess_d3d12_init_params_t params{};
        params.outputResolution={w,h};
        params.qualitySetting=quality[mode-1]; // 0 bypasses SR entirely.
        params.initFlags=XESS_INIT_FLAG_INVERTED_DEPTH|XESS_INIT_FLAG_LDR_INPUT_COLOR;
        if(!ok(xessD3D12Init(sr,&params),"init SR")) return false;
        xess_2d_t low{},high{};
        if(!ok(xessGetOptimalInputResolution(sr,&params.outputResolution,params.qualitySetting,
                                              &input,&low,&high),"input resolution") || !input.x || !input.y) return false;
        std::cout<<format("XESS SR mode={} input={}x{} output={}x{} reverse_z=1\n",mode,input.x,input.y,w,h);
        return true;
    }
    void destroyFG() {
        if(fg) ok(xefgSwapChainDestroy(fg),"destroy FG");
        if(ll) ok(xellDestroyContext(ll),"destroy XeLL");
        ll=nullptr;fg=nullptr;
        enabled=started=rendering=false;
        intervalFrames=intervalPresents=0;
    }
    bool initFG(ID3D12Device* device,ID3D12CommandQueue* queue,IDXGIFactory2* factory,HWND window,
                const DXGI_SWAP_CHAIN_DESC1& desc,ComPtr<IDXGISwapChain3>& chain) {
        if(!canFG || !llLib.load(L"libxell.dll") || !fgLib.load(L"libxess_fg.dll")) return false;
#define XE_BIND(name) if(!llLib.bind(name,#name)) return false;
        XE_LL_API(XE_BIND)
#undef XE_BIND
#define XE_BIND(name) if(!fgLib.bind(name,#name)) return false;
        XE_FG_API(XE_BIND)
#undef XE_BIND
        if(!ok(xellD3D12CreateContext(device,&ll),"create XeLL") || !ll ||
           !ok(xefgSwapChainD3D12CreateContext(device,&fg),"create FG") || !fg) return false;
        xefgSwapChainSetLoggingCallback(fg,XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING,
            [](const char* msg,xefg_swapchain_logging_level_t,void*) {std::cout<<format("XESS FG {}\n",msg);},nullptr);
        if(!ok(xefgSwapChainSetLatencyReduction(fg,ll),"connect XeLL")) return false;
        xefg_swapchain_d3d12_init_params_t params{};
        params.maxInterpolatedFrames=1;
        params.initFlags=XEFG_SWAPCHAIN_INIT_FLAG_INVERTED_DEPTH;
        params.uiMode=XEFG_SWAPCHAIN_UI_MODE_BACKBUFFER_HUDLESS;
        if(!ok(xefgSwapChainD3D12InitFromSwapChainDesc(fg,window,&desc,nullptr,queue,factory,&params),"init FG") ||
           !ok(xefgSwapChainD3D12GetSwapChainPtr(fg,IID_PPV_ARGS(&chain)),"FG swap chain") || !chain) return false;
        xell_sleep_params_t sleep{};
        sleep.bLowLatencyMode=1;
        if(!ok(xellSetSleepMode(ll,&sleep),"XeLL sleep mode") ||
           !ok(xefgSwapChainSetNumInterpolatedFrames(fg,1),"FG multiplier") ||
           !ok(xefgSwapChainSetEnabled(fg,false),"FG standby")) return false;
        std::cout<<format("XESS FG proxy={}x{} factor=2 XeLL=1 hudless=1\n",desc.Width,desc.Height);
        return true;
    }
    bool toggle(bool on) {
        if(enabled==on) return true;
        if(!ok(xefgSwapChainSetEnabled(fg,on),"FG enable")) return false;
        enabled=on;
        intervalFrames=intervalPresents=0;
        return true;
    }
    void marker(xell_latency_marker_type_t type) {
        if(started && !ok(xellAddMarkerData(ll,frameId,type),"XeLL marker")) canFG=false;
    }
    void start(bool eligible) {
        started=rendering=false;
        if(!fg || !canFG || !eligible) return;
        ++frameId;
        if(!toggle(true) || !ok(xellSleep(ll,frameId),"XeLL sleep")) {canFG=false;return;}
        started=true;
        marker(XELL_SIMULATION_START);
    }
    void startRender() {
        if(started && !rendering) {
            marker(XELL_SIMULATION_END);
            marker(XELL_RENDERSUBMIT_START);
            rendering=true;
        }
    }
    bool tag(ID3D12Resource* hudless,ID3D12Resource* velocity,ID3D12Resource* depth) {
        auto resource=[&](xefg_swapchain_resource_type_t type,ID3D12Resource* texture) {
            const auto desc=texture->GetDesc();
            xefg_swapchain_d3d12_resource_data_t r{};
            r.type=type;
            r.validity=XEFG_SWAPCHAIN_RV_UNTIL_NEXT_PRESENT;
            r.resourceSize={u32(desc.Width),desc.Height};
            r.pResource=texture;
            r.incomingState=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            return ok(xefgSwapChainD3D12TagFrameResource(fg,nullptr,frameId,&r),"tag resource");
        };
        return resource(XEFG_SWAPCHAIN_RES_HUDLESS_COLOR,hudless) &&
               resource(XEFG_SWAPCHAIN_RES_MOTION_VECTOR,velocity) &&
               resource(XEFG_SWAPCHAIN_RES_DEPTH,depth) &&
               ok(xefgSwapChainTagFrameConstants(fg,frameId,&constants),"tag constants") &&
               ok(xefgSwapChainSetPresentId(fg,frameId),"present ID");
    }
    void beforePresent(bool ready,ID3D12Resource* hudless,ID3D12Resource* velocity,ID3D12Resource* depth) {
        if(!fg) return;
        startRender();
        if(started && ready && canFG && !tag(hudless,velocity,depth)) canFG=false;
        if(!started || !ready || !canFG) toggle(false);
        marker(XELL_RENDERSUBMIT_END);
        marker(XELL_PRESENT_START);
    }
    void afterPresent() {
        if(!fg) return;
        marker(XELL_PRESENT_END);
        started=false;
        if(!enabled) return;
        ++requested;
        xefg_swapchain_present_status_t status{};
        auto result=xefgSwapChainGetLastPresentStatus(fg,&status);
        if(result<0 || status.frameGenResult<0 || !status.isFrameGenEnabled || status.framesPresented!=2) {
            ++rejected;
            if(rejected<=6 || rejected%120==0)
                std::cout<<format("XESS FG id={} status={} result={} enabled={} presents={}\n",
                    frameId,int(result),int(status.frameGenResult),status.isFrameGenEnabled,status.framesPresented);
        } else ++generated;
        auto now=Clock::now();
        if(!intervalFrames) interval=now;
        else intervalPresents+=status.framesPresented;
        if(++intervalFrames>=121) {
            const auto seconds=std::chrono::duration<double>(now-interval).count();
            std::cout<<format("XESS FG input_fps={:.2f} sdk_presents_fps={:.2f} generated={} requests={}\n",
                (intervalFrames-1)/seconds,intervalPresents/seconds,generated,requested);
            intervalFrames=intervalPresents=0;
        }
    }
    ~Runtime() {
        destroyFG();destroySR();
        if(executed || requested) std::cout<<format("XESS SR_frames={} FG_requests={} generated={} skipped={}\n",
                                                   executed,requested,generated,rejected);
    }
};
#undef XE_SR_API
#undef XE_LL_API
#undef XE_FG_API
} // namespace xe

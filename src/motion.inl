// Geometry snapshots for independent D3D12 rendering between game updates.
namespace motion {
// A key frame can span more than one command list. Retain its exact GPU
// resources and descriptors, including deleted GL objects, until both the
// scene and all replays referencing it have retired on the direct queue.
struct Page {
    ComPtr<ID3D12Resource> upload;
    ComPtr<ID3D12DescriptorHeap> descriptors;
    std::vector<ComPtr<IUnknown>> keep;
};
using Matrix=std::array<float,16>;
struct Shape {
    u32 program{},texture{},vertices{},indices{},count{},stride{};
    u64 position{},start{};
    bool operator==(const Shape&) const=default;
    u8 bucket() const {
        return u8(((program*31+texture)*31+vertices)*31+indices+count);
    }
};
struct Draw {
    u32 components{};
    ID3D12RootSignature* root{};
    ID3D12PipelineState* pipeline{};
    ID3D12PipelineState* hdrPipeline{};
    ID3D12DescriptorHeap* heap{};
    ID3D12DescriptorHeap* samplers{};
    D3D12_GPU_DESCRIPTOR_HANDLE table{},samplerTable{};
    D3D12_VIEWPORT viewport{};
    D3D12_RECT bounds{};
    D3D_PRIMITIVE_TOPOLOGY topology{};
    D3D12_INDEX_BUFFER_VIEW ib{};
    std::vector<D3D12_VERTEX_BUFFER_VIEW> vb;
    u64 vs{},ps{};
    u32 count{},first{};
    Shape shape{};
    bool character{},used{},depthTest{},writesDepth{};
    u8 positionSize{};
    int matrix=-1,position=-1;
    int lightPos=-1,cameraPos=-1;
    Buffer constants;
    Matrix transform{};
    std::vector<float> points;
    int match=-1;
    bool worldStream() const {return !shape.vertices && components>=3 && !points.empty();}
};
struct Clear {
    size_t before{};
    std::array<float,4> color{};
    D3D12_RECT box{};
    float depth{};
    bool rgb{},z{};
};
struct Scene {
    u32 tick{};
    bool invalid=false,deferred=false,singleFrame=false;
    std::vector<Draw> draws;
    std::vector<Clear> clears;
    std::vector<std::shared_ptr<Page>> pages;
    size_t nativeEnd=SIZE_MAX;
    size_t worldEnd() const {
        size_t i=draws.size();
        while(i && draws[i-1].matrix<0 && !draws[i-1].depthTest) --i;
        return i;
    }
    size_t vertices{};
    u64 blendBytes{};
    // Match the same mesh and material, never draw ordinal alone. Instanced
    // scenery shares a VBO so choose the nearest projected origin as well.
    size_t pair(Scene& old,bool trace=false) {
        size_t matched=0;
        blendBytes=0;
        // Preserve the original tie order inside each bucket. Shapes still
        // need a full equality and distance check, including on collisions.
        std::array<int,256> head;
        head.fill(-1);
        std::vector<int> next(old.draws.size());
        for(size_t i=old.draws.size();i--;) {
            auto& a=old.draws[i];
            a.used=false;
            auto& first=head[a.shape.bucket()];
            next[i]=first;first=int(i);
        }
        for(auto& d:draws) {
            d.match=-1;
            if(d.matrix<0) continue;
            if(!d.shape.vertices && d.positionSize && d.points.empty()) continue;
            float best=std::numeric_limits<float>::max();
            for(int i=head[d.shape.bucket()];i>=0;i=next[i]) {
                auto& a=old.draws[i];
                if(a.used || a.matrix!=d.matrix || a.shape!=d.shape || a.constants.size()!=d.constants.size() ||
                   a.topology!=d.topology || a.first!=d.first || a.ib.Format!=d.ib.Format ||
                   a.components!=d.components || a.points.size()!=d.points.size()) continue;
                float distance=0,delta=0,scale=0,radius=0;
                for(size_t j=0;j<16;++j) {
                    float difference=d.transform[j]-a.transform[j];
                    if(j>=12) {
                        distance+=difference*difference;
                        radius=std::max(radius,std::abs(a.transform[j]));
                    }
                    else {
                        delta+=difference*difference;
                        scale+=a.transform[j]*a.transform[j];
                    }
                }
                // The world origin crosses the eye plane during a pan, even
                // while nearby scenery is visible. Use its full clip vector.
                const float limit=12.f+radius*.7f;
                if(!(delta<=scale*.36f && distance<=limit*limit)) continue;
                // NPCs, mounts and distant LODs often use a different shader
                // from the player. Their client streams still hold absolute
                // world positions. Sorting changes on a pan, so matrix and
                // material alone can swap whole bodies or individual limbs.
                float displacement=0;
                if(!d.points.empty()) {
                    const size_t n=d.points.size()/d.components;
                    for(size_t k=0;k<5;++k) {
                        const size_t first=(n-1)*k/4*d.components;
                        for(size_t j=first;j<first+3;++j) {
                            const float diff=d.points[j]-a.points[j];
                            displacement+=diff*diff;
                        }
                    }
                    if(!(displacement<=5*1.5f*1.5f)) {
                        if(trace && d.worldStream() && d.shape.indices)
                            std::cout<<format("MOTION reject tick={} program={} ib={} rms={:.2f}\n",
                                              tick,d.shape.program,d.shape.indices,std::sqrt(displacement/5));
                        continue;
                    }
                }
                // Distant world origins contribute a large *common* camera
                // delta. Don't let float rounding erase sub-metre differences.
                const float score=d.worldStream()?displacement:distance+delta+displacement;
                if(score<best) {best=score;d.match=int(i);}
                if(!score) break;
            }
            if(d.match>=0) {
                old.draws[d.match].used=true;
                blendBytes+=up(d.constants.size(),256)+up(d.points.size()*sizeof(float),256);
                ++matched;
            }
        }
        return matched;
    }
};
// Present(1) may return several frames in a burst. Sample evenly spaced
// positions on the display timeline, with a small phase correction to the
// real game clock. Never extrapolate or feed this clock back to simulation.
struct DisplayClock {
    float period=1000.f/60,offset=0;
    u32 last{};
    bool primed=false;
    float sample(u32 tick,u32 age,bool havePair) {
        const auto steps=tick-last;
        // OnUpdate samples its clock AFTER drawing. At entry the newest
        // pose therefore belongs to the previous callback. Target that
        // callback's start, or we'd hit the end of the pair every few frames.
        const float measured=float(age)-period;
        const float predicted=offset+period-40.f*float(steps);
        // The CPU may run several short frames after an expensive update.
        // A late wall-clock reading must never rewind an already drawn pose.
        const bool canFinishPair=primed && havePair && steps==1;
        if(!primed || steps>1) offset=measured;
        else offset=predicted+std::clamp((measured-predicted)*.05f,-period*.25f,period*.25f);
        last=tick;primed=true;
        // A long draw can advance the game just before the intended sample.
        // Finish the outgoing pair once. The next sample advances by at
        // least 3/4 of a period, so we can retire that pair immediately.
        offset=std::clamp(offset,canFinishPair?-.75f*period:0.f,40.f);
        return (offset<0?40.f+offset:offset)/40.f;
    }
};
struct Stream {
    DisplayClock display;
    HMONITOR monitor=nullptr;
    unsigned untilCheck=0;
    void refresh(HWND window,int cap,bool vsync) {
        if(untilCheck) {--untilCheck;return;}
        untilCheck=239;
        auto next=MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST);
        MONITORINFOEXW info{};
        info.cbSize=sizeof(info);
        DEVMODEW mode{};
        mode.dmSize=sizeof(mode);
        if(GetMonitorInfoW(next,&info) && EnumDisplaySettingsW(info.szDevice,ENUM_CURRENT_SETTINGS,&mode)
            && mode.dmDisplayFrequency>=24 && mode.dmDisplayFrequency<=1000) {
            const float period=1000.f/float(vsync?std::min(cap,int(mode.dmDisplayFrequency)):cap);
            if(next!=monitor || period!=display.period) {
                monitor=next;display.period=period;display.primed=false;
                std::cout<<format("DISPLAY refresh={} motion={}\n",mode.dmDisplayFrequency,enabled);
            }
        }
    }
    struct Sample {ComPtr<ID3D12Resource> image;u64 serial{};bool vectors=false;};
    std::array<Sample,4> ring;
    std::vector<u32> previous;
    size_t readbacks{};
    std::shared_ptr<Scene> past,latest,capture;
    std::vector<std::shared_ptr<Page>> pool;
    float alpha{};
    u32 sampleTick{};
    u64 frames{},poses{},paired{},skinned{},dropped{};
    bool enabled=true,trace=false,cinematic=false;
    Stream() {
        const auto option=hostOption("SG_MOTION");
        enabled=option!="off";
        trace=option=="trace";
    }
    void reset() {past.reset();latest.reset();capture.reset();pool.clear();display.primed=false;}
    std::shared_ptr<Page> page() {
        for(auto& p:pool) if(p.use_count()==1) return p;
        auto p=std::make_shared<Page>();
        if(pool.size()<6) pool.push_back(p);
        return p;
    }
};
inline void lerp(float* result,const float* a,const float* b,size_t n,float t) {
    for(size_t i=0;i<n;++i) result[i]=a[i]+(b[i]-a[i])*t;
}
} // namespace motion

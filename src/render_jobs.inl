// Jobs only see immutable descriptors, retained blobs and the thread-safe
// D3D12 device. Never queue a reference to a GL name, table or guest page.
class RenderJobs {
    using Program=glsl::Program;
    using Key=Program::Key;
    struct Layout {
        ComPtr<ID3DBlob> vs,ps;
        ComPtr<ID3D12RootSignature> root;
        std::array<u32,16> semantics{};
        u32 count{};
    };
    ComPtr<ID3D12Device> device;
    std::array<ComPtr<ID3D12RootSignature>,17> roots;
    ComPtr<ID3D12RootSignature> computeRoot;
    ComPtr<ID3D12PipelineState> computeState;
    std::atomic<bool> computeReady{};
    bool buildEtc(ComPtr<ID3D12RootSignature>& signature,ComPtr<ID3D12PipelineState>& state,bool log);
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::function<void()>> work;
    bool closing=false,prewarm=false,trace=false;
    std::vector<std::thread> pool;
    std::atomic<u64> workerNs{},failed{};
    u64 scheduled{},hits{},misses{},late{},foregroundNs{};
    // Reserve blank resources by exact layout, never by GLES name. Many
    // compressed images are deleted without a single sample. A vacant slot
    // can serve any matching image, and a used slot never returns to stock.
    struct Blank {
        ComPtr<ID3D12Resource> resource;
        std::atomic<bool> ready{};
    };
    using ImageKey=std::array<u32,5>;
    std::map<ImageKey,std::deque<std::shared_ptr<Blank>>> stock;
    u64 reserved{},peak{},prepared{},taken{},direct{};
    static ImageKey imageKey(const D3D12_RESOURCE_DESC& d) {
        return {u32(d.Width),d.Height,u32(d.Flags),u32(d.Format),d.MipLevels};
    }
    static HRESULT allocate(ID3D12Device* gpu,const D3D12_RESOURCE_DESC& desc,ID3D12Resource** out) {
        D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
        return gpu->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,nullptr,IID_PPV_ARGS(out));
    }
    void trim() {
        // Only under memory pressure. Drain outstanding allocations before
        // releasing the reservation, including failed speculative requests.
        for(auto& [_,slots]:stock) for(auto& slot:slots)
            slot->ready.wait(false,std::memory_order_acquire);
        stock.clear();reserved=0;
    }

    void run() {
        for(;;) {
            std::unique_lock guard(mutex);
            wake.wait(guard,[&]{return closing || !work.empty();});
            if(closing) return;
            auto fn=std::move(work.front());
            work.pop_front();
            guard.unlock();
            const auto start=Perf::Clock::now();
            try {fn();} catch(...) {++failed;} // A miss uses the checked synchronous path.
            workerNs+=Perf::elapsed(start);
        }
    }
    bool enqueue(std::function<void()> fn) {
        std::lock_guard guard(mutex);
        if(work.size()>=192 || pool.empty()) return false;
        work.push_back(std::move(fn));
        wake.notify_one();
        return true;
    }
    static Layout layout(const Program& p,const glsl::Stage& vertex,ID3D12RootSignature* root) {
        Layout result{vertex.bytecode,p.pixelCode,root};
        for(const auto& [_,index]:vertex.attributes) result.semantics.at(result.count++)=index;
        return result;
    }
    Program::Pipeline build(const Layout& shader,const Key& k) const {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
        d.pRootSignature=shader.root.Get();
        d.VS={shader.vs->GetBufferPointer(),shader.vs->GetBufferSize()};
        d.PS={shader.ps->GetBufferPointer(),shader.ps->GetBufferSize()};
        d.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE(k[0]);
        d.BlendState.RenderTarget[0]={k[1],FALSE,D3D12_BLEND(k[2]),D3D12_BLEND(k[3]),D3D12_BLEND_OP_ADD,
            D3D12_BLEND(k[4]),D3D12_BLEND(k[5]),D3D12_BLEND_OP_ADD,D3D12_LOGIC_OP_NOOP,k[6]};
        d.SampleMask=UINT_MAX;
        d.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID;
        d.RasterizerState.CullMode=D3D12_CULL_MODE(k[7]);
        d.RasterizerState.FrontCounterClockwise=k[8];
        d.RasterizerState.DepthClipEnable=TRUE;
        d.DSVFormat=DXGI_FORMAT(k[9]);
        d.DepthStencilState={k[10],D3D12_DEPTH_WRITE_MASK(k[11]),D3D12_COMPARISON_FUNC(k[12]),k[13]};
        d.DepthStencilState.FrontFace=d.DepthStencilState.BackFace={
            D3D12_STENCIL_OP_KEEP,D3D12_STENCIL_OP_KEEP,D3D12_STENCIL_OP_KEEP,D3D12_COMPARISON_FUNC_ALWAYS};
        d.NumRenderTargets=1;
        d.RTVFormats[0]=DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count=1;
        std::array<D3D12_INPUT_ELEMENT_DESC,16> elements{};
        for(u32 i=0;i<shader.count;++i)
            elements[i]={"ATTR",shader.semantics[i],DXGI_FORMAT(k[14+i]),i,0,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0};
        d.InputLayout={elements.data(),shader.count};
        Program::Pipeline result;
        checked(device->CreateGraphicsPipelineState(&d,IID_PPV_ARGS(&result)),"graphics pipeline");
        return result;
    }
    void stop() {
        {std::lock_guard guard(mutex);closing=true;work.clear();}
        wake.notify_all();
        for(auto& t:pool) t.join();
        pool.clear();
    }
public:
    bool textures=false;
    u64 packed{};
    ~RenderJobs() {stop();}
    void releaseFonts(std::vector<ComPtr<ID3D12Resource>>& finished) {
        // This runs after the batch fence. With no worker or a full queue,
        // destruction of the unqueued closure safely releases on this thread.
        enqueue([resources=std::exchange(finished,{})]() mutable {resources.clear();});
    }
    void start(ID3D12Device* gpu) {
        device=gpu;
        const auto mode=hostOption("SG_PSO_JOBS");
        trace=mode=="trace";
        prewarm=mode!="off" && !trace;
        textures=hostOption("SG_TEXTURE_JOBS")!="off";
        const auto cores=std::thread::hardware_concurrency();
        if(cores>=4 && (prewarm || textures)) {
            try {
                for(unsigned i=0;i<std::min(4u,cores/4);++i) pool.emplace_back([this]{run();});
            } catch(const std::system_error&) {stop();}
        }
    }
    void finish() {
        auto threads=pool.size();
        stop();
        if(hits || misses || scheduled || packed) std::cout<<format(
            "RENDER_JOBS threads={} scheduled={} pso_hits={} pso_misses={} late={} failed={} pso_ms={:.3f} worker_ms={:.3f} packed={}\n",
            threads,scheduled,hits,misses,late,failed.load(),foregroundNs*1e-6,workerNs.load()*1e-6,packed);
        if(prepared || direct) std::cout<<format(
            "TEXTURE_JOBS scheduled={} hits={} direct={} spare_peak={} packed={}\n",prepared,taken,direct,peak,packed);
    }
    void warmEtc() {
        if(textures) enqueue([this] {
            if(buildEtc(computeRoot,computeState,false)) computeReady.store(true,std::memory_order_release);
        });
    }
    bool etc(ComPtr<ID3D12RootSignature>& signature,ComPtr<ID3D12PipelineState>& state) {
        if(!computeReady.load(std::memory_order_acquire)) return buildEtc(signature,state,true);
        signature=std::move(computeRoot);
        state=std::move(computeState);
        return true;
    }
    void prime(const D3D12_RESOURCE_DESC& desc,u64 size,u64 available,u64 budget) {
        if(!textures || pool.empty() || !size || size>(24ull<<20) ||
           reserved+size>std::min<u64>({available,budget/8,96ull<<20})) return;
        const auto key=imageKey(desc);
        if(!stock.contains(key) && stock.size()>=32) return;
        auto& slots=stock[key];
        if(slots.size()>=96 || (slots.size()+1)*size>(24ull<<20)) return;
        auto slot=std::make_shared<Blank>();
        if(!enqueue([this,slot,desc] {
            if(FAILED(allocate(device.Get(),desc,&slot->resource))) ++failed;
            slot->ready.store(true,std::memory_order_release);
            slot->ready.notify_one();
        })) return;
        slots.push_back(std::move(slot));
        reserved+=size;peak=std::max(peak,reserved);
        ++prepared;
    }
    void acquire(const D3D12_RESOURCE_DESC& desc,u64 size,u64 available,ComPtr<ID3D12Resource>& image) {
        if(auto it=stock.find(imageKey(desc));it!=stock.end()) {
            auto& slots=it->second;
            auto ready=std::find_if(slots.begin(),slots.end(),[](auto& slot){
                return slot->ready.load(std::memory_order_acquire);
            });
            if(ready!=slots.end()) {
                image=std::move((*ready)->resource);
                slots.erase(ready);reserved-=size;
                if(image) {++taken;return;}
            }
        }
        if(reserved>available-size) trim();
        ++direct;
        auto hr=allocate(device.Get(),desc,&image);
        if(FAILED(hr) && reserved) {
            trim();
            hr=allocate(device.Get(),desc,&image);
        }
        checked(hr,"GLES texture");
    }
    // All programs with the same sampler count share one root signature.
    ID3D12RootSignature* root(u32 count) {
        auto& value=roots.at(count);
        if(value) return value.Get();
        Perf::Timer timing(&Perf::render.pipeline);
        Perf::Timer cost(&foregroundNs);
        D3D12_ROOT_PARAMETER params[5]{};
        for(UINT i=0;i<2;++i) {
            params[i].ParameterType=D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[i].Descriptor={i,0};
            params[i].ShaderVisibility=i?D3D12_SHADER_VISIBILITY_PIXEL:D3D12_SHADER_VISIBILITY_VERTEX;
        }
        params[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[2].Constants={2,0,1};
        params[2].ShaderVisibility=D3D12_SHADER_VISIBILITY_VERTEX;
        D3D12_DESCRIPTOR_RANGE ranges[2]={{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,count,0,0,0},
                                           {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER,count,0,0,0}};
        for(UINT i=0;i<2;++i) {
            params[3+i].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[3+i].DescriptorTable={1,&ranges[i]};
            params[3+i].ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_ROOT_SIGNATURE_DESC rs{count?5u:3u,params};
        rs.Flags=D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ComPtr<ID3DBlob> data;
        checked(D3D12SerializeRootSignature(&rs,D3D_ROOT_SIGNATURE_VERSION_1,&data,nullptr),"serialize root signature");
        checked(device->CreateRootSignature(0,data->GetBufferPointer(),data->GetBufferSize(),IID_PPV_ARGS(&value)),"root signature");
        return value.Get();
    }
    void link(Program& p,const glsl::Stage& v) {
        auto* signature=root(p.textureCount);
        if(!prewarm && !trace) return;
        // A CRC only selects speculative work. Every build uses the linked
        // program's actual shaders. Only an exact state key can consume it.
        const auto id=crc32_z(0,static_cast<const u8*>(v.bytecode->GetBufferPointer()),v.bytecode->GetBufferSize());
        p.hint=crc32_z(id,static_cast<const u8*>(p.pixelCode->GetBufferPointer()),p.pixelCode->GetBufferSize());
        if(!prewarm || pool.empty()) return;
        static constexpr struct Hint {u32 pair;u8 inputs,samplers;Key key;} hints[]={
#include "pipeline_hints.inl"
        };
        const auto shader=layout(p,v,signature);
        for(const auto& h:hints) {
            if(h.pair!=p.hint || h.inputs!=shader.count || h.samplers!=p.textureCount) continue;
            if(p.warming.size()>=32) break;
            auto job=std::make_shared<Program::Pending>();
            if(!enqueue([this,job,shader,key=h.key] {
                job->value=build(shader,key);
                job->ready.store(true,std::memory_order_release);
            })) break;
            p.warming.emplace(h.key,std::move(job));
            ++scheduled;
        }
    }
    Program::Pipeline resolve(Program& p,const glsl::Stage& v,const Key& key) {
        Perf::Timer timer(&Perf::render.pipeline);
        Perf::Timer cost(&foregroundNs);
        if(auto node=p.warming.extract(key);node) {
            auto& job=*node.mapped();
            if(job.ready.load(std::memory_order_acquire)) {
                ++hits;
                return std::move(job.value);
            }
            ++late;
        }
        if(trace) {
            std::cout<<format("PSO_HINT {:08x} {} {}",p.hint,v.attributes.size(),p.textureCount);
            for(size_t i=0;i<14+v.attributes.size();++i) std::cout<<" "<<u32(key[i]);
            std::cout<<"\n";
        }
        ++misses;
        return build(layout(p,v,root(p.textureCount)),key);
    }
};

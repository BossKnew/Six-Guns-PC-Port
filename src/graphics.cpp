#include "graphics.hpp"
#include "performance.hpp"
#include "archive.hpp"
#include "typeface.hpp"
#include "cpu.hpp"
#include <windows.h>
#include <wrl/client.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <bit>
#include <fstream>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <cmath>
#include <chrono>
#include <d3dcompiler.h>
#include <d3d12shader.h>
#include <set>
#include <limits>
#include <utility>
#include <wincodec.h>
#include <zlib.h>
#include <xess/xess_d3d12.h>
#include <xell/xell_d3d12.h>
#include <xess_fg/xefg_swapchain_d3d12.h>

namespace sg {
using Microsoft::WRL::ComPtr;

static void checked(HRESULT hr,string_view operation) {
    if(FAILED(hr)) throw std::runtime_error(format("{} failed {:#x}",operation,u32(hr)));
}

#include "glsl.inl"
#include "shader_jobs.inl"
#include "render_jobs.inl"
#include "motion.inl"
#include "frame_jobs.inl"
#include "frame_limit.inl"
#include "xess_runtime.inl"
#include "xess_targets.inl"

struct Graphics::State {
    Bytes mainArchive;
    ComPtr<IDXGIFactory6> factory;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    // Every in-flight list owns all GPU-visible transient memory until its
    // fence retires, including resources removed from the mutable GL tables.
    static constexpr u32 descriptorCapacity=4096;
    struct Batch {
        std::shared_ptr<motion::Page> frozen;
        std::shared_ptr<motion::Scene> replay;
        motion::Pass pass;
        bool prepend=false;
        bool sampled=false;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12Resource> upload;
        ComPtr<ID3D12DescriptorHeap> descriptors;
        ComPtr<ID3D12QueryHeap> timestamps;
        ComPtr<ID3D12Resource> timing;
        bool timed=false;
        std::vector<ComPtr<IUnknown>> keep;
        // Font copy sources are needed only until this list's fence, never
        // by pose replays. Large heap releases can otherwise block begin().
        std::vector<ComPtr<ID3D12Resource>> fontRetire;
        u64 pending=0,cursor=0,extra=0;
        u32 entries=0,ops=0;
    };
    // A key pose uses a separate list to freeze its upload data. Give that
    // list its own room without adding another DXGI back buffer.
    std::array<Batch,3> batches;
    motion::Stream motion;
    motion::FrameJobs frames;
    // A frame with no new game draw already has a full clear at the head
    // of its replay. Let the CPU update while the previous list retires.
    bool deferClear=false;
    std::optional<motion::Clear> pendingClear;
    void replayScene(bool count);
    void flushDeferred();
    void rememberClear(bool rgb,bool z,const D3D12_RECT& rect) {
        if(auto& scene=motion.capture;scene && !framebuffer && (rgb || z))
            scene->clears.push_back({scene->draws.size(),clearColor,rect,clearDepth,rgb,z});
    }
    HANDLE completion{};
    bool recording=false,verifiedClear=false;
    ComPtr<ID3D12GraphicsCommandList> commands;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12DescriptorHeap> rtv,dsv;
    ComPtr<ID3D12Resource> color,depth,result;
    xe::Runtime xe;
    xe::Targets temporal;
    u64 temporalScene{};
    bool temporalActive() const {
        return (xe.sr && xe.canSR) || (settings.xessFg && settings.fps==60 && xe.canFG && xe.fg);
    }
    void releaseChain();
    bool renderTemporal();
    bool filterDone=false,geometry=false;
    bool spatialAA() const {return !xe.sr && settings.aa!=AntiAliasing::Off;}
    u64 aaScenes=0,aaUi=0;
    void displayPass(const GraphicsMenu& menu,bool filter);
    ComPtr<IDXGISwapChain3> swapChain;
    std::array<ComPtr<ID3D12Resource>,2> back;
    DisplaySettings settings;
    FrameLimit limiter;
    UINT chainFlags=0;
    u32 logicalHeight{};
    float scale() const {return float(height)/float(logicalHeight);}
    u64 serial=0,frequency=0;
    string renderer;
    u32 width{},height{};
    D3D12_DEPTH_STENCIL_DESC depthState{FALSE,D3D12_DEPTH_WRITE_MASK_ALL,D3D12_COMPARISON_FUNC_LESS};
    D3D12_RENDER_TARGET_BLEND_DESC blend{FALSE,FALSE,D3D12_BLEND_ONE,D3D12_BLEND_ZERO,D3D12_BLEND_OP_ADD,
        D3D12_BLEND_ONE,D3D12_BLEND_ZERO,D3D12_BLEND_OP_ADD,D3D12_LOGIC_OP_NOOP,D3D12_COLOR_WRITE_ENABLE_ALL};
    D3D12_CULL_MODE cullMode=D3D12_CULL_MODE_BACK;
    bool cullEnabled=false,ccw=true,scissorEnabled=false,dither=true;
    u32 pack=4,unpack=4;
    D3D12_VIEWPORT viewport{};
    D3D12_RECT scissor{};
    float clearDepth=1;
    float lineWidth=1;
    std::array<bool,D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> attributes{};
    struct Generic {std::array<float,4> current{0,0,0,1}; bool logged=false,colorLogged=false;};
    std::array<Generic,D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> generic{};
    std::array<float,4> clearColor{};
    u32 clearStencil=0;
    u32 activeUnit=0;
    struct Unit {u32 texture2D=0,cube=0;};
    std::array<Unit,D3D12_COMMONSHADER_SAMPLER_SLOT_COUNT> units{};
    u32 arrayBuffer=0,indexBuffer=0,program=0,framebuffer=0,renderbuffer=0;
    struct BufferPage {ComPtr<ID3D12Resource> resource;u64 cursor=0;};
    struct BufferObject {
        Buffer shadow;
        std::shared_ptr<BufferPage> storage;
        u64 size=0,offset=0;
        u32 usage=0;
        struct IndexRange {u64 offset=0,vertices=0;u32 length=0,type=0;} indices;
        void invalidate() {storage.reset();offset=0;indices={};}
    };
    // Append only. An edited buffer gets a different range even if it still
    // fits. A command batch retains the whole resource up to its fence.
    struct BufferPool {
        static constexpr u64 pageBytes=512ull<<10;
        static constexpr size_t maxPages=128;
        std::shared_ptr<BufferPage> current;
        std::vector<std::weak_ptr<BufferPage>> pages;
        u64 uploads{},packed{},created{},dedicated{},bytes{},indexHits{};
        bool enabled=hostOption("SG_UPLOAD_POOL")!="off";
    } pool;
    u64 bufferAddress(BufferObject& buffer) {
        if(!buffer.storage) {
            auto allocate=[&](u64 size) {
                D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_UPLOAD;
                auto layout=result->GetDesc();
                layout.Width=size;
                auto page=std::make_shared<BufferPage>();
                checked(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&layout,
                    D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&page->resource)),"GLES buffer upload");
                return page;
            };
            // Bound fragmented live pages. Dedicated resources cover large
            // objects and remain available if many sparse pages are pinned.
            if(pool.enabled && buffer.size<=BufferPool::pageBytes/2) {
                if(pool.current && pool.current->cursor+buffer.size>BufferPool::pageBytes)
                    pool.current.reset();
                if(!pool.current) {
                    std::erase_if(pool.pages,[](const auto& page){return page.expired();});
                    if(pool.pages.size()<BufferPool::maxPages) {
                        pool.current=allocate(BufferPool::pageBytes);
                        pool.pages.emplace_back(pool.current);
                        ++pool.created;
                    }
                }
                if(pool.current) {
                    buffer.storage=pool.current;
                    buffer.offset=pool.current->cursor;
                    pool.current->cursor=up(buffer.offset+buffer.size,256);
                    ++pool.packed;
                }
            }
            if(!buffer.storage) {buffer.storage=allocate(buffer.size);++pool.dedicated;}
            D3D12_RANGE none{0,0},written{buffer.offset,buffer.offset+buffer.size};
            void* dst=nullptr;
            auto& resource=buffer.storage->resource;
            checked(resource->Map(0,&none,&dst),"map GLES buffer");
            std::memcpy(static_cast<u8*>(dst)+buffer.offset,buffer.shadow.data(),buffer.size);
            resource->Unmap(0,&written);
            ++pool.uploads;pool.bytes+=buffer.size;
            batch().extra+=buffer.size;
        }
        auto* resource=buffer.storage->resource.Get();
        hold(resource);
        return resource->GetGPUVirtualAddress()+buffer.offset;
    }
    std::map<u32,BufferObject> buffers;
    u32 nextBuffer=1;
    u64 bufferBytes=0;
    struct Texture {
        bool opaque=false;
        bool mask=false;
        u8 fontSlot=0; // one-based index, independent of texture name reuse
        u32 target=0,minFilter=0x2702,magFilter=0x2601,wrapS=0x2901,wrapT=0x2901;
        ComPtr<ID3D12Resource> storage;
        u64 size=0;
        u32 w=0,h=0;
        std::array<Buffer,14> etc;
        u64 encoded=0;
        u32 levels=0,format=0;
    };
    std::map<u32,Texture> textures;
    Texture default2D;
    Texture labels;
    // Independent of GLES texture names, which come and go with each panel.
    // Only one atlas per size/face is live. A resize builds the replacement
    // on a worker while existing draws keep sampling the previous page.
    struct FontImage {
        Buffer pixels;
        ComPtr<ID3D12Resource> image,staging;
        u64 bytes=0;
        double buildMs=0;
        void stage(ID3D12Device*,const D3D12_RESOURCE_DESC&);
    };
    struct FontPage {
        std::future<FontImage> pending;
        Buffer codes,pixels;
        ComPtr<ID3D12Resource> resident;
        u64 bytes=0;
        int scale=0,building=0;
    };
    std::array<FontPage,4> fontPages;
    struct GlyphRun {
        Buffer positions;
        std::array<float,8> transform{};
        unsigned still=0;
    };
    std::vector<GlyphRun> glyphRuns;
    size_t nextRun=0;
    void alignGlyphs(Buffer&,const std::array<float,8>&);
    u64 aligned=0;
    bool fontsPending=false;
    int fontScale() const;
    void requestFont(size_t slot);
    void finishFont(size_t slot);
    void updateFonts();
    void bindFont(Texture&,size_t slot);
    bool replaceFont(Texture&,Bytes,const Cpu&);
    DisplaySettings labelSettings;
    bool labelSrAvailable=false,labelFgAvailable=false;
    GraphicsMenu::Panel labelPanel=GraphicsMenu::Panel::Options;
    UiLanguage labelLanguage=UiLanguage::English;
    ComPtr<ID3D12Resource> filtered;
    ComPtr<ID3D12RootSignature> displayRoot;
    ComPtr<ID3D12PipelineState> displayPipeline;
    void prepareDisplay();
    struct Smaa {
        ComPtr<ID3D12RootSignature> root;
        std::array<ComPtr<ID3D12PipelineState>,3> pipeline;
        Texture area,search;
        ComPtr<ID3D12DescriptorHeap> rtv;
        // Edges, blend weights and the current spatial result.
        std::array<ComPtr<ID3D12Resource>,3> surfaces;
        u64 spatial{};
    } smaa;
    void prepareSmaa();
    void drawSmaa();
    u32 nextTexture=1;
    u64 textureBytes=0,packedBytes=0,textureBudget=512ull<<20,texturePeak=0;
    bool checkedEtc=false;
    bool loggedFilter=false;
    struct Target {u32 texture=0,depth=0,stencil=0;};
    struct Renderbuffer {
        u32 w=0,h=0;
        DXGI_FORMAT format=DXGI_FORMAT_UNKNOWN;
        ComPtr<ID3D12Resource> storage;
    };
    struct View {
        u32 w,h,texture;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv{},dsv{};
        DXGI_FORMAT format=DXGI_FORMAT_UNKNOWN;
        bool depth=false,stencil=false;
    };
    std::map<u32,Target> targets;
    std::map<u32,Renderbuffer> renderbuffers;
    ComPtr<ID3D12DescriptorHeap> targetRtv,targetDsv;
    u32 nextTarget=1,nextDepth=1;
    u64 depthBytes=0;
    u32 targetStatus() const;
    View view();
    D3D12_RECT clip(const View&) const;
    void transition(const View&,bool begin);
    void clear(u32);
    std::optional<u64> targetCommand(Cpu&,string_view);
    void materialize(Texture&);
    D3D12_RESOURCE_DESC textureDesc(const Texture&);
    bool validatedUpload=false;
    using Shader=glsl::Stage;
    using Program=glsl::Program;
    struct Input {u32 buffer=0,size=0,type=0,stride=0;bool normalized=false;u64 offset=0;};
    std::map<u32,Program> programs;
    std::array<Input,D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> inputs{};
    u32 pipelineBuilds=0;
    u32 draws=0,characterDraws=0;
    u32 directDraws=0,fullDraws=0,fullCharacters=0;
    std::map<u32,Shader> shaders;
    ShaderJobs shaderJobs;
    RenderJobs jobs;
    // Tables are append-only. Old heaps stay pinned through batch.keep and
    // motion snapshots even if this cache rotates or GL parameters change.
    using SamplerKey=std::array<u32,16>;
    ComPtr<ID3D12DescriptorHeap> samplerHeap;
    std::map<SamplerKey,D3D12_GPU_DESCRIPTOR_HANDLE> samplerTables;
    u32 samplerOffset{};
    D3D12_GPU_DESCRIPTOR_HANDLE samplerTable(const SamplerKey& key,u32 count) {
        if(auto it=samplerTables.find(key);it!=samplerTables.end()) return it->second;
        constexpr u32 limit=D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE;
        if(!samplerHeap || samplerOffset+count>limit) {
            D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,limit,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
            checked(device->CreateDescriptorHeap(&desc,IID_PPV_ARGS(&samplerHeap)),"sampler descriptors");
            samplerOffset=0;samplerTables.clear();
        }
        const auto stride=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
        auto dst=samplerHeap->GetCPUDescriptorHandleForHeapStart();
        auto table=samplerHeap->GetGPUDescriptorHandleForHeapStart();
        dst.ptr+=SIZE_T(samplerOffset)*stride;
        table.ptr+=UINT64(samplerOffset)*stride;
        for(u32 i=0;i<count;++i) {
            D3D12_SAMPLER_DESC d{};
            d.Filter=D3D12_FILTER(key[i]&255);
            d.AddressU=D3D12_TEXTURE_ADDRESS_MODE((key[i]>>8)&255);
            d.AddressV=D3D12_TEXTURE_ADDRESS_MODE((key[i]>>16)&255);
            d.AddressW=D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            d.MaxLOD=float(key[i]>>24);
            if(d.MaxLOD>0 && xe.sr && xe.input.x) d.MipLODBias=std::log2(float(xe.input.x)/width);
            d.MaxAnisotropy=d.Filter==D3D12_FILTER_ANISOTROPIC?settings.anisotropy:1;
            if(d.MaxAnisotropy>1 && !loggedFilter) {
                std::cout<<"DISPLAY anisotropic sampler="<<d.MaxAnisotropy<<'\n';
                loggedFilter=true;
            }
            d.ComparisonFunc=D3D12_COMPARISON_FUNC_ALWAYS;
            device->CreateSampler(&d,dst);
            dst.ptr+=stride;
        }
        samplerOffset+=count;
        samplerTables.emplace(key,table);
        return table;
    }
    u32 nextObject=1;
    void upload(Texture&,u32 x,u32 y,u32 w,u32 h,Bytes pixels,u64 stride,u32 level=0);

    bool etcAttempted=false,etcEnabled=false,etcVerified=false;
    u64 etcDispatches{},etcInput{},etcOutput{};
    ComPtr<ID3D12RootSignature> etcRoot;
    ComPtr<ID3D12PipelineState> etcPipeline;
    bool prepareEtc();
    void decodeLevel(Texture&,Bytes,u32 w,u32 h,u32 level);
    void ensureDescriptors() {
        auto& textureHeap=batch().descriptors;
        D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
        heapDesc.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heapDesc.NumDescriptors=descriptorCapacity;
        heapDesc.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if(!textureHeap) checked(device->CreateDescriptorHeap(&heapDesc,IID_PPV_ARGS(&textureHeap)),"texture descriptors");
    }
    // Constant buffers require 256-byte alignment, placed texture footprints
    // require 512. Rotate full pages into the same fence/pose retention list.
    struct Space {ID3D12Resource* resource;u64 offset;};
    Space reserveUpload(u64 size,u64 alignment) {
        auto& b=batch();
        constexpr u64 capacity=8ull<<20;
        auto offset=up(b.cursor,alignment);
        if(!b.upload || offset+size>capacity) {
            ComPtr<ID3D12Resource> page;
            D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_UPLOAD;
            auto bufferDesc=result->GetDesc();
            bufferDesc.Width=std::max(capacity,size);
            checked(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&bufferDesc,
                    D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&page)),"client buffer");
            if(size>capacity) {
                hold(page.Get());b.extra+=size;
                return {page.Get(),0};
            }
            if(b.upload) {hold(b.upload.Get());b.extra+=capacity;}
            b.upload=std::move(page);
            offset=0;
        }
        b.cursor=offset+size;
        return {b.upload.Get(),offset};
    }
    u64 stage(Bytes bytes) {
        require(!bytes.empty() && bytes.size()<=16ull<<20,"client buffer size");
        auto [resource,offset]=reserveUpload(bytes.size(),D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
        void* dst=nullptr;
        D3D12_RANGE none{0,0},written{offset,offset+bytes.size()};
        checked(resource->Map(0,&none,&dst),"map client buffer");
        std::memcpy(static_cast<u8*>(dst)+offset,bytes.data(),bytes.size());
        resource->Unmap(0,&written);
        return resource->GetGPUVirtualAddress()+offset;
    }

    void initDevice() {
        checked(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)),"CreateDXGIFactory2");
        ComPtr<IDXGIAdapter1> adapter;
        DXGI_ADAPTER_DESC1 desc{};
        for(UINT i=0;;++i) {
            HRESULT hr=factory->EnumAdapterByGpuPreference(i,DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                           IID_PPV_ARGS(&adapter));
            if(hr==DXGI_ERROR_NOT_FOUND) break;
            checked(hr,"EnumAdapterByGpuPreference");
            checked(adapter->GetDesc1(&desc),"adapter description");
            if(desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            if(SUCCEEDED(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)))) break;
        }
        bool warp=!device;
        if(warp) {
            etcAttempted=true;
            checked(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)),"EnumWarpAdapter");
            checked(adapter->GetDesc1(&desc),"WARP description");
            checked(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)),"D3D12 WARP");
        }
        // The first post-consent atlas already exceeds the original menu
        // probe's 256 MiB. Bound resident RGBA textures against DXGI's budget.
        ComPtr<IDXGIAdapter3> memory;
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if(SUCCEEDED(adapter.As(&memory)) &&
           SUCCEEDED(memory->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info)) && info.Budget)
            textureBudget=std::clamp<u64>(info.Budget/4,256ull<<20,2048ull<<20);
        std::cout<<format("GPU local_budget={} texture_limit={}\n",info.Budget,textureBudget);
        char name[512]{};
        require(WideCharToMultiByte(CP_UTF8,0,desc.Description,-1,name,sizeof(name),nullptr,nullptr)>0,"adapter name");
        renderer=string("D3D12 ")+name;
        std::cout<<format("D3D12 adapter={} mode={} vendor={:#x} device={:#x}\n",
            name,warp?"WARP":"hardware",desc.VendorId,desc.DeviceId);
    }

    void createView(bool depthOnly) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type=D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC res{};
        res.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        res.Width=width;res.Height=height;res.DepthOrArraySize=1;res.MipLevels=1;res.SampleDesc.Count=1;
        res.Format=depthOnly?DXGI_FORMAT_D32_FLOAT:DXGI_FORMAT_R8G8B8A8_UNORM;
        res.Flags=depthOnly?D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL:D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        auto& resource=depthOnly?depth:color;
        auto state=depthOnly?D3D12_RESOURCE_STATE_DEPTH_WRITE:D3D12_RESOURCE_STATE_RENDER_TARGET;
        checked(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&res,state,nullptr,
            IID_PPV_ARGS(&resource)),"create render target");
        D3D12_DESCRIPTOR_HEAP_DESC views{};
        views.NumDescriptors=1;
        views.Type=depthOnly?D3D12_DESCRIPTOR_HEAP_TYPE_DSV:D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        auto& table=depthOnly?dsv:rtv;
        checked(device->CreateDescriptorHeap(&views,IID_PPV_ARGS(&table)),"view heap");
        auto handle=table->GetCPUDescriptorHandleForHeapStart();
        if(depthOnly) device->CreateDepthStencilView(resource.Get(),nullptr,handle);
        else device->CreateRenderTargetView(resource.Get(),nullptr,handle);
    }

    Batch& batch() {return batches[serial%batches.size()];}

    void wait(u64 value) {
        if(!value) return;
        auto done=fence->GetCompletedValue();
        if(done<value) {
            Perf::Timer stall(&Perf::fenceNs);
            Perf::Timer blocked(Perf::active?&Perf::active->waitNs:nullptr);
            checked(fence->SetEventOnCompletion(value,completion),"arm fence");
            require(WaitForSingleObject(completion,15000)==WAIT_OBJECT_0,"D3D12 fence timeout");
            done=fence->GetCompletedValue();
        }
        require(done>=value && done!=UINT64_MAX,"D3D12 fence failure/device removed");
    }
    ~State() {
        if(etcAttempted) std::cout<<format("D3D12 compute verified={} levels={} input={} rgba={}\n",
                                          etcVerified,etcDispatches,etcInput,etcOutput);
        try {
            // The proxy can enqueue work after the ordinary batch fence.
            if(xe.fg && queue && fence && SUCCEEDED(queue->Signal(fence.Get(),serial+1))) ++serial;
            wait(serial);
        } catch(...) {}
        for(auto& buffer:back) buffer.Reset();
        swapChain.Reset();
        xe.destroyFG();
        xe.destroySR();
        if(completion) CloseHandle(completion);
    }
    // Profile the direct queue without waiting in the middle of a frame.
    // Record each pair in its own slot and read only after the normal fence.
    void startTiming(Batch& b) {
        if(!Perf::active) return;
        if(!b.timestamps) {
            if(!frequency) checked(queue->GetTimestampFrequency(&frequency),"GPU timer frequency");
            require(frequency!=0,"GPU clock unavailable");
            D3D12_QUERY_HEAP_DESC queries{D3D12_QUERY_HEAP_TYPE_TIMESTAMP,2,0};
            checked(device->CreateQueryHeap(&queries,IID_PPV_ARGS(&b.timestamps)),"GPU timer heap");
            D3D12_HEAP_PROPERTIES readback{};
            readback.Type=D3D12_HEAP_TYPE_READBACK;
            auto layout=result->GetDesc();
            checked(device->CreateCommittedResource(&readback,D3D12_HEAP_FLAG_NONE,&layout,
                    D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&b.timing)),"GPU timer readback");
        }
        commands->EndQuery(b.timestamps.Get(),D3D12_QUERY_TYPE_TIMESTAMP,0);
        b.timed=true;
    }
    void collectTiming(Batch& b) {
        if(!b.timed) return;
        b.timed=false;
        if(!Perf::active) return;
        D3D12_RANGE read{0,2*sizeof(u64)},none{0,0};
        void* ptr=nullptr;
        checked(b.timing->Map(0,&read,&ptr),"read GPU timestamps");
        u64 ticks[2];
        std::memcpy(ticks,ptr,sizeof(ticks));
        b.timing->Unmap(0,&none);
        require(ticks[1]>=ticks[0],"invalid GPU timestamps");
        Perf::active->gpuNs+=u64(double(ticks[1]-ticks[0])*1e9/double(frequency));
    }
    void submit(bool sync=true) {
        if(recording) {
            auto* perf=Perf::active;
            if(perf) ++perf->submits;
            Perf::Timer flushing(perf?&perf->submitNs:nullptr);
            auto& b=batch();
            if(b.timed) {
                commands->EndQuery(b.timestamps.Get(),D3D12_QUERY_TYPE_TIMESTAMP,1);
                commands->ResolveQueryData(b.timestamps.Get(),D3D12_QUERY_TYPE_TIMESTAMP,0,2,b.timing.Get(),0);
            }
            checked(commands->Close(),"close command list");
            ID3D12CommandList* lists[]={b.pass.list.Get(),commands.Get()};
            queue->ExecuteCommandLists(b.prepend?2:1,lists+(b.prepend?0:1));
            checked(queue->Signal(fence.Get(),serial+1),"signal GPU work");
            batch().pending=serial+1;
            if(b.sampled && motion.capture && !motion.capture->invalid) {
                auto page=motion.page();
                page->keep.clear();
                b.keep.swap(page->keep);
                b.upload.Swap(page->upload);
                b.descriptors.Swap(page->descriptors);
                b.frozen=page;
                motion.capture->pages.push_back(std::move(page));
            }
            ++serial;
            recording=false;
        }
        if(sync) {
            wait(serial);
            for(auto& b:batches) collectTiming(b);
        }
    }
    void begin(u32 descriptors=0) {
        require(descriptors<=descriptorCapacity,"descriptor limit");
        if(recording && (batch().entries+descriptors>descriptorCapacity ||
           batch().extra>=32ull<<20 || batch().ops>=1024)) submit(false);
        auto& b=batch();
        if(!recording) {
            // A batch owns its descriptors, upload pages and recorded poses
            // until the queue reaches the fence value assigned by submit().
            wait(b.pending);
            collectTiming(b);
            b.keep.clear();
            if(!b.fontRetire.empty()) jobs.releaseFonts(b.fontRetire);
            b.frozen.reset();b.replay.reset();b.sampled=false;b.prepend=false;
            b.cursor=b.extra=0;
            b.entries=b.ops=0;
            checked(b.allocator->Reset(),"batch allocator");
            checked(commands->Reset(b.allocator.Get(),nullptr),"batch list");
            recording=true;
            startTiming(b);
        }
        if(pendingClear) {
            // An unexpected guest draw or readback must still see the clear.
            commands->ClearRenderTargetView(rtv->GetCPUDescriptorHandleForHeapStart(),
                                             pendingClear->color.data(),0,nullptr);
            commands->ClearDepthStencilView(dsv->GetCPUDescriptorHandleForHeapStart(),
                                             D3D12_CLEAR_FLAG_DEPTH,pendingClear->depth,0,0,nullptr);
            pendingClear.reset();
        }
        ++b.ops;
    }
    // Record a readback on the current batch and restore the source state.
    // Screenshots and pixel queries submit immediately. The motion probe
    // keeps its destination alive across four frames before mapping it.
    void copyToReadback(ID3D12Resource* source,D3D12_RESOURCE_STATES state,
                        ID3D12Resource* output,D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout,
                        const D3D12_BOX* box=nullptr) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition={source,0,state,D3D12_RESOURCE_STATE_COPY_SOURCE};
        commands->ResourceBarrier(1,&barrier);
        D3D12_TEXTURE_COPY_LOCATION dst{},src{};
        dst.pResource=output;
        dst.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint=layout;
        src.pResource=source;
        src.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        commands->CopyTextureRegion(&dst,0,0,0,&src,box);
        std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter);
        commands->ResourceBarrier(1,&barrier);
    }
    void hold(IUnknown* object) {batch().keep.emplace_back(object);}
};

void Graphics::State::upload(Texture& texture,u32 x,u32 y,u32 w,u32 h,Bytes pixels,u64 stride,u32 level) {
    Perf::Timer transfer(&Perf::render.upload);
    const u32 rowBytes=texture.mask?w:w*4;
    const u32 pitch=u32(up(rowBytes,D3D12_TEXTURE_DATA_PITCH_ALIGNMENT));
    const u64 total=u64(pitch)*h;
    require(h && w && stride>=rowBytes && pixels.size()==stride*(h-1)+rowBytes,"texture input bounds");
    auto staging=[&](bool readback) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type=readback?D3D12_HEAP_TYPE_READBACK:D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;desc.Width=total;desc.Height=1;
        desc.DepthOrArraySize=1;desc.MipLevels=1;desc.SampleDesc.Count=1;desc.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> buffer;
        auto state=readback?D3D12_RESOURCE_STATE_COPY_DEST:D3D12_RESOURCE_STATE_GENERIC_READ;
        checked(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,state,nullptr,
                                                IID_PPV_ARGS(&buffer)),"texture transfer buffer");
        return buffer;
    };
    begin();
    ComPtr<ID3D12Resource> dedicated;
    Space space{};
    if(jobs.textures && total<=(8ull<<20)) {
        space=reserveUpload(total,D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
        ++jobs.packed;
    } else {
        dedicated=staging(false);
        hold(dedicated.Get());
        batch().extra+=total;
        space={dedicated.Get(),0};
    }
    auto checkBuffer=validatedUpload?ComPtr<ID3D12Resource>{}:staging(true);
    void* ptr=nullptr;
    D3D12_RANGE none{0,0},all{0,total},written{space.offset,space.offset+total};
    checked(space.resource->Map(0,&none,&ptr),"texture upload map");
    for(u32 row=0;row<h;++row)
        std::memcpy(static_cast<u8*>(ptr)+space.offset+u64(pitch)*row,pixels.data()+stride*row,rowBytes);
    space.resource->Unmap(0,&written);
    hold(texture.storage.Get());
    auto transition=[&](D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition={texture.storage.Get(),level,before,after};
        commands->ResourceBarrier(1,&barrier);
    };
    D3D12_TEXTURE_COPY_LOCATION linear{},image{};
    linear.pResource=space.resource;linear.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    linear.PlacedFootprint.Offset=space.offset;
    linear.PlacedFootprint.Footprint={texture.mask?DXGI_FORMAT_R8_UNORM:DXGI_FORMAT_R8G8B8A8_UNORM,w,h,1,pitch};
    image.SubresourceIndex=level;
    image.pResource=texture.storage.Get();image.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    transition(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_COPY_DEST);
    commands->CopyTextureRegion(&image,x,y,0,&linear,nullptr);
    if(checkBuffer) {
        transition(D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_BOX box{x,y,0,x+w,y+h,1};
        linear.pResource=checkBuffer.Get();
        linear.PlacedFootprint.Offset=0;
        commands->CopyTextureRegion(&linear,0,0,0,&image,&box);
        transition(D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    } else transition(D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if(checkBuffer) {
        submit();
        checked(checkBuffer->Map(0,&all,&ptr),"texture verification map");
        bool equal=true;
        for(u32 row=0;row<h;++row)
            equal&=std::memcmp(static_cast<u8*>(ptr)+u64(pitch)*row,pixels.data()+stride*row,rowBytes)==0;
        checkBuffer->Unmap(0,&none);
        require(equal,"texture upload readback mismatch");
        validatedUpload=true;
        std::cout<<format("{} RGBA8 transfer={}x{} bytes={} readback=verified\n",
            texture.target?"GLES":"TEST",w,h,u64(rowBytes)*h);
    }
}

Graphics::Graphics(u32 width,u32 height):gpu(std::make_unique<State>()) {
    require(width && height && width<=8192 && height<=8192,"unsupported render resolution");
    auto& s=*gpu;
    s.width=width;s.height=height;
    s.logicalHeight=height;
    s.settings.height=int(height);
    s.viewport={0,0,float(width),float(height),0,1};
    s.scissor={0,0,LONG(width),LONG(height)};
    s.initDevice();
    s.xe.detect(s.device.Get());
    s.jobs.start(s.device.Get());
    D3D12_COMMAND_QUEUE_DESC queue{};
    queue.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;
    checked(s.device->CreateCommandQueue(&queue,IID_PPV_ARGS(&s.queue)),"direct queue");
    s.completion=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    require(s.completion!=nullptr,"fence event");
    for(auto& b:s.batches)
        checked(s.device->CreateCommandAllocator(queue.Type,IID_PPV_ARGS(&b.allocator)),"allocator");
    checked(s.device->CreateCommandList(0,queue.Type,s.batch().allocator.Get(),nullptr,IID_PPV_ARGS(&s.commands)),"command list");
    checked(s.commands->Close(),"initial close");
    checked(s.device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&s.fence)),"fence");
    s.createView(false);
    s.createView(true);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type=D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width=D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;buffer.Height=1;buffer.DepthOrArraySize=1;
    buffer.MipLevels=1;buffer.SampleDesc.Count=1;buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    checked(s.device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr,IID_PPV_ARGS(&s.result)),"pixel readback");
}
void Graphics::prepareMaterials(Bytes main,bool wait) {
    gpu->mainArchive=main;
    if(!wait && !gpu->etcAttempted) gpu->jobs.warmEtc();
    gpu->shaderJobs.start(main,wait);
}
Graphics::~Graphics() {
    gpu->frames.report();
    std::cout<<format("DISPLAY spatial scenes={} native_ui={} aligned_runs={}\n",gpu->aaScenes,gpu->aaUi,gpu->aligned);
    const auto& aa=gpu->smaa;
    if(aa.spatial) std::cout<<format("SMAA 1x frames={}\n",aa.spatial);
    const auto& m=gpu->motion;
    if(m.poses) std::cout<<format("MOTION poses={} frames={} matched={} skinned={} dropped={}\n",
        m.poses,m.frames,m.paired,m.skinned,m.dropped);
    gpu->shaderJobs.finish();
    gpu->jobs.finish();
    const auto& pool=gpu->pool;
    if(pool.uploads) std::cout<<format("UPLOAD_POOL enabled={} uploads={} packed={} pages={} dedicated={} bytes={} index_hits={}\n",
        pool.enabled,pool.uploads,pool.packed,pool.created,pool.dedicated,pool.bytes,pool.indexHits);
    if(gpu->directDraws) std::cout<<format("D3D12 viewport={}x{} direct={} full={} characters={} full_characters={}\n",
        gpu->width,gpu->height,gpu->directDraws,gpu->fullDraws,gpu->characterDraws,gpu->fullCharacters);
    if(gpu->texturePeak) std::cout<<"GPU texture_peak="<<gpu->texturePeak<<'\n';
    if(gpu->draws) std::cout<<format("D3D12 draws={} pipeline_builds={} reuse={}\n",
        gpu->draws,gpu->pipelineBuilds,gpu->draws-std::min(gpu->draws,gpu->pipelineBuilds));
}

#include "targets.inl"
#include "xess_render.inl"
#include "motion_render.inl"
#include "shaders.inl"
u32 Graphics::drawCount() const {return gpu->draws;}
u32 Graphics::characterDrawCount() const {return gpu->characterDraws;}

void Graphics::configure(const DisplaySettings& settings,u64 scene,GraphicsMenu* menu) {
    auto& s=*gpu;
    s.filterDone=s.geometry=false;
    if(s.nextRun) s.glyphRuns.resize(s.nextRun);
    s.nextRun=0;
    auto& aa=s.smaa;
    auto& xe=s.xe;
    if(menu) {
        menu->srAvailable=xe.canSR;
        menu->fgAvailable=xe.canFG;
    }
    if(!s.temporal.drawn) s.temporal.reset();
    s.temporal.drawn=s.temporal.ready=false;
    if(settings!=s.settings || scene!=s.temporalScene) {
        s.temporal.reset();
        s.temporalScene=scene;
    }
    const bool failed=(xe.sr && !xe.canSR) || (xe.fg && !xe.canFG);
    if(settings==s.settings && !failed) {
        if(s.fontsPending) s.updateFonts();
        return;
    }
    require(settings.xess>=0 && settings.xess<int(DisplaySettings::scales.size()) &&
            (settings.fps==25 || settings.fps==60) &&
            std::ranges::find(settings.aaModes,settings.aa)!=settings.aaModes.end() &&
            std::ranges::find(settings.heights,settings.height)!=settings.heights.end() &&
            std::ranges::find(settings.filters,settings.anisotropy)!=settings.filters.end(),"display settings");
    s.motion.reset();
    s.motion.untilCheck=0;
    s.limiter.reset();
    const bool resize=s.height!=u32(settings.height);
    const bool changeSR=resize || s.settings.xess!=settings.xess || (xe.sr && !xe.canSR);
    const bool wantFG=settings.xessFg && settings.fps==60 && xe.canFG;
    if((bool(xe.fg)!=wantFG || (xe.fg && resize)) && s.swapChain) s.releaseChain();
    if(changeSR || s.settings.xessFg!=settings.xessFg || failed) {
        s.submit(true);
        s.temporal.release();
        if(changeSR) {
            xe.destroySR();
            if(settings.xess && xe.canSR && !xe.initSR(s.device.Get(),settings.width(),settings.height,settings.xess)) {
                xe.destroySR();
                xe.canSR=false;
                std::cout<<"XESS SR unavailable, using native resolution\n";
            }
        }
    }
    if(changeSR || s.settings.anisotropy!=settings.anisotropy) s.samplerTables.clear();
    // Keep the game's surface coordinates and offscreen attachments intact.
    // Only the default framebuffer, depth target and flip buffers resize.
    if(s.height!=u32(settings.height) || (aa.rtv && settings.aa!=AntiAliasing::SMAA)) {
        s.submit(true);
        aa.rtv.Reset();
        aa.surfaces={};
    }
    if(s.height!=u32(settings.height)) {
        s.glyphRuns.clear();
        s.filtered.Reset();
        s.labels.storage.Reset();
        s.width=settings.width();
        s.height=settings.height;
        s.createView(false);
        s.createView(true);
        if(s.swapChain) {
            for(auto& b:s.back) b.Reset();
            checked(s.swapChain->ResizeBuffers(UINT(s.back.size()),s.width,s.height,
                    DXGI_FORMAT_R8G8B8A8_UNORM,s.chainFlags),"resize game buffers");
            for(UINT i=0;i<s.back.size();++i)
                checked(s.swapChain->GetBuffer(i,IID_PPV_ARGS(&s.back[i])),"resized back buffer");
        }
    }
    s.settings=settings;
    if(resize || s.fontsPending) s.updateFonts();
}

// Only the guest/render thread touches the swap chain. DXGI scales the
// render surface into a child HWND whose client rect also drives hit testing.
void Graphics::present(void* window) {
    auto& s=*gpu;
    s.motion.refresh(static_cast<HWND>(window),s.settings.fps,s.settings.vsync);
    if(!s.swapChain) {
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width=s.width;desc.Height=s.height;
        desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count=1;
        desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount=UINT(s.back.size());
        desc.Scaling=DXGI_SCALING_STRETCH;
        desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.AlphaMode=DXGI_ALPHA_MODE_IGNORE;
        BOOL tearing=FALSE;
        if(SUCCEEDED(s.factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,&tearing,sizeof(tearing))) && tearing)
            s.chainFlags=DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
        desc.Flags=s.chainFlags;
        const HWND view=static_cast<HWND>(window);
        if(s.settings.xessFg && s.settings.fps==60 && s.xe.canFG &&
           !s.xe.initFG(s.device.Get(),s.queue.Get(),s.factory.Get(),view,desc,s.swapChain)) {
            s.swapChain.Reset();s.xe.destroyFG();s.xe.canFG=false;
            std::cout<<"XESS FG unavailable, using native presentation\n";
        }
        if(!s.swapChain) {
            ComPtr<IDXGISwapChain1> chain;
            checked(s.factory->CreateSwapChainForHwnd(s.queue.Get(),view,&desc,nullptr,nullptr,&chain),"game swap chain");
            checked(chain.As(&s.swapChain),"swap chain interface");
        }
        checked(s.factory->MakeWindowAssociation(GetAncestor(view,GA_ROOT),DXGI_MWA_NO_ALT_ENTER),"window association");
        for(UINT i=0;i<desc.BufferCount;++i)
            checked(s.swapChain->GetBuffer(i,IID_PPV_ARGS(&s.back[i])),"game back buffer");
        std::cout<<format("DISPLAY swap_chain=flip_discard buffers=2 surface={}x{} vsync={} fps={} tearing={}\n",
                          s.width,s.height,int(s.settings.vsync),s.settings.fps,s.chainFlags!=0);
    }
    auto* back=s.back[s.swapChain->GetCurrentBackBufferIndex()].Get();
    s.begin();
    D3D12_RESOURCE_BARRIER barriers[2]{};
    barriers[0].Transition={s.color.Get(),0,D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE};
    barriers[1].Transition={back,0,D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_COPY_DEST};
    s.commands->ResourceBarrier(2,barriers);
    s.commands->CopyResource(back,s.color.Get());
    for(auto& b:barriers) std::swap(b.Transition.StateBefore,b.Transition.StateAfter);
    s.commands->ResourceBarrier(2,barriers);
    s.submit(false);
    s.xe.beforePresent(s.temporal.ready,s.temporal.resolved.Get(),s.temporal.velocity.Get(),s.temporal.depth.Get());
    s.limiter.wait(s.settings.fps);
    Perf::Timer swapTime(&Perf::swapNs);
    Perf::Timer display(Perf::active?&Perf::active->presentNs:nullptr);
    const UINT flags=!s.settings.vsync && s.chainFlags?DXGI_PRESENT_ALLOW_TEARING:0;
    checked(s.swapChain->Present(s.settings.vsync?1:0,flags),"present");
    s.xe.afterPresent();
}

void Graphics::finishFrame(bool wait) {gpu->submit(wait);}

u32 Graphics::readPixel(u32 x,u32 y) {
    auto& s=*gpu;
    if(s.motion.capture && s.motion.capture->deferred) {
        s.flushDeferred();
        s.motion.capture->invalid=true;
    }
    require(x<s.width && y<s.height,"pixel outside render target");
    s.begin();
    const D3D12_BOX box{x,y,0,x+1,y+1,1};
    s.copyToReadback(s.color.Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,s.result.Get(),
                     {0,{DXGI_FORMAT_R8G8B8A8_UNORM,1,1,1,D3D12_TEXTURE_DATA_PITCH_ALIGNMENT}},&box);
    s.submit();
    void* ptr=nullptr;
    D3D12_RANGE read{0,4},noWrite{0,0};
    checked(s.result->Map(0,&read,&ptr),"readback map");
    u32 pixel{};
    std::memcpy(&pixel,ptr,4);
    s.result->Unmap(0,&noWrite);
    return pixel;
}

void Graphics::clearAndVerify(bool testPattern) {
    auto& s=*gpu;
    if(!testPattern && s.verifiedClear && s.deferClear) {
        s.deferClear=false;
        s.pendingClear=motion::Clear{0,s.clearColor,{},s.clearDepth,true,true};
        return;
    }
    if(!testPattern) s.rememberClear(true,true,{0,0,LONG(s.width),LONG(s.height)});
    s.begin();
    constexpr float color[]={64.0f/255.0f,128.0f/255.0f,1.0f,1.0f};
    s.commands->ClearRenderTargetView(s.rtv->GetCPUDescriptorHandleForHeapStart(),testPattern?color:s.clearColor.data(),0,nullptr);
    s.commands->ClearDepthStencilView(s.dsv->GetCPUDescriptorHandleForHeapStart(),D3D12_CLEAR_FLAG_DEPTH,
                                     testPattern?1:s.clearDepth,0,0,nullptr);
    if(!testPattern && s.verifiedClear) return;
    auto pixel=readPixel(s.width-1,s.height-1);
    if(testPattern) require(pixel==0xffff8040u,format("D3D12 RGBA8 readback mismatch got {:#x}",pixel));
    else for(unsigned i=0;i<4;++i)
        require(std::abs(float((pixel>>(8*i))&255)-s.clearColor[i]*255.0f)<=0.501f,"GLES clear color readback");
    if(!testPattern) s.verifiedClear=true;
    std::cout<<format("D3D12 offscreen={}x{} color=RGBA8 depth=D32 clear=ok pixel={:#x} game_frame=no\n",
        s.width,s.height,pixel);
    if(testPattern) {
        // Exercise sub-rectangle placement and row padding independently of any
        // game image. Keep the first real guest transfer eligible for readback.
        State::Texture sample;
        auto layout=s.color->GetDesc();
        layout.Width=13;layout.Height=7;layout.Flags=D3D12_RESOURCE_FLAG_NONE;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type=D3D12_HEAP_TYPE_DEFAULT;
        checked(s.device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&layout,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,nullptr,IID_PPV_ARGS(&sample.storage)),"texture self-test");
        Buffer pixels(32*2+28);
        for(size_t i=0;i<pixels.size();++i) pixels[i]=u8(i*29+17);
        s.upload(sample,3,2,7,3,pixels,32);
        s.validatedUpload=false;
    }
}

// ETC1 blocks store RGB codes in the first three bytes and two 16-bit
// column-major selector bit planes at the end. Output is ordinary RGBA8.
static Buffer decodeEtc1(Bytes bytes,u32 w,u32 h,bool parallel=true) {
    require(w && h && w<=8192 && h<=8192 && bytes.size()==8ull*((w+3)/4)*((h+3)/4),"ETC1 size");
    static constexpr int magnitude[8][2]={{2,8},{5,17},{9,29},{13,42},{18,60},{24,80},{33,106},{47,183}};
    Buffer pixels(4ull*w*h,255);
    const u32 rows=(h+3)/4;
    auto decode=[&](u32 begin,u32 end) {
        size_t pos=8ull*begin*((w+3)/4);
        for(u32 ty=begin*4;ty<end*4;ty+=4) for(u32 tx=0;tx<w;tx+=4,pos+=8) {
            auto block=bytes.subspan(pos,8);
            int base[2][3]{};
            for(int channel=0;channel<3;++channel) {
                int v=block[channel];
                if(block[3]&2) {
                    int first=v>>3,second=first+(v&3)-(v&4);
                    require(second>=0 && second<32,"invalid ETC1 differential");
                    base[0][channel]=first*8+(first>>2);
                    base[1][channel]=second*8+(second>>2);
                } else {
                    base[0][channel]=17*(v>>4);
                    base[1][channel]=17*(v&15);
                }
            }
            int sign=256*block[4]+block[5],amount=256*block[6]+block[7];
            for(u32 y=0;y<4 && ty+y<h;++y) for(u32 x=0;x<4 && tx+x<w;++x) {
                u32 bit=1u<<(4*x+y),half=((block[3]&1)?y:x)/2;
                int table=(block[3]>>(half?2:5))&7;
                int delta=magnitude[table][(amount&bit)!=0]*((sign&bit)?-1:1);
                for(int channel=0;channel<3;++channel)
                    pixels[4*((ty+y)*w+tx+x)+channel]=u8(std::clamp(base[half][channel]+delta,0,255));
            }
        }
    };
    // Divide only complete block rows. The caller owns the encoded bytes
    // and all D3D12 state until the Windows pool callbacks have joined.
    if(parallel && w*h>=256*256 && rows>=8) {
        struct Batch {
            decltype(decode)& run;
            u32 count;
            std::atomic<u32> next{};
            std::array<std::exception_ptr,8> errors{};
            void part() noexcept {
                const auto i=next.fetch_add(1,std::memory_order_relaxed);
                try {run(i*count/8,(i+1)*count/8);}
                catch(...) {errors[i]=std::current_exception();}
            }
        } batch{decode,rows};
        auto callback=[](PTP_CALLBACK_INSTANCE,void* p,PTP_WORK) {
            static_cast<Batch*>(p)->part();
        };
        if(auto work=CreateThreadpoolWork(callback,&batch,nullptr)) {
            for(unsigned i=1;i<8;++i) SubmitThreadpoolWork(work);
            batch.part();
            WaitForThreadpoolWorkCallbacks(work,FALSE);
            CloseThreadpoolWork(work);
            for(auto& error:batch.errors) if(error) std::rethrow_exception(error);
            static thread_local bool logged=false;
            if(!logged) {
                std::cout<<"ETC1 parallel stripes=8 worker_tasks=7\n";
                logged=true;
            }
            return pixels;
        }
    }
    decode(0,rows);
    return pixels;
}

// The window can be painted while the worker checks the full expansion.
// Read just the two stored entries from the pinned main.29431 OBB and
// verify them independently before parsing either nested PVR archive.
void StartupArt::load(Bytes main) {
    auto member=[&](size_t at,size_t count,string_view digest) {
        auto data=slice(main,at,count);
        require(sha256(data)==digest,"loading texture unavailable");
        return data;
    };
    auto etc=[](Bytes pvr,u32 size,u32 start,u32 lines) {
        require(read<u32>(pvr,0)==52 && read<u32>(pvr,4)==size &&
                read<u32>(pvr,8)==size,"loading texture dimensions");
        return decodeEtc1(slice(pvr,52+start*size/2,lines*size/2),size,lines,false);
    };
    const auto splash=member(535701464,1048976,"acebfe09f422535f2f5e934fbaaac08750f0d2dc90472a7f6a6cf5ae70472920");
    const auto loading=member(530390272,65936,"0110c74d4def1647d5bdeeff7f174b792c43eec54ccf9af6f16bd9ba1d39f27d");
    // sprites/splash.bsprite frame 3 uses module 5 at (0,4). The last
    // atlas line is padding outside the 16:9 viewport.
    background=etc(Zip(splash).stored("rgb.pvr"),width,4,height);
    for(size_t p=0;p<background.size();p+=4) std::swap(background[p],background[p+2]);
    const Zip spin(loading);
    spinner=etc(spin.stored("rgb.pvr"),256,4,56);
    alpha=etc(spin.stored("alpha.pvr"),256,4,56);
    pixels=background;
    frame(0);
}
void StartupArt::frame(unsigned phase) {
    // loading.bsprite uses three white modules repeated at 90° intervals.
    constexpr int side=56;
    for(int y=0;y<side;++y) for(int x=0;x<side;++x) {
        int sx=x,sy=y;
        for(unsigned i=0;i<(phase/3)%4;++i) {
            const int prev=sx;
            sx=sy;sy=side-1-prev;
        }
        const int src=4*(256*sy+4+60*(phase%3)+sx);
        const int dst=4*(width*(450-side/2+y)+width/2-side/2+x);
        const int a=alpha[src];
        for(int c=0;c<3;++c)
            pixels[dst+c]=u8((background[dst+c]*(255-a)+spinner[src+2-c]*a+127)/255);
    }
}
#include "smaa.inl"
#include "display_pass.inl"

static u32 pixelWidth(u32 fmt,u32 type) {
    if(type==0x1401) {
        if(fmt==0x1906 || fmt==0x1909) return 1; // alpha, luminance
        if(fmt==0x190a) return 2;
        if(fmt==0x1907) return 3;
        if(fmt==0x1908) return 4;
    }
    if((fmt==0x1907 && type==0x8363) || (fmt==0x1908 && (type==0x8033 || type==0x8034))) return 2;
    return 0;
}

// Guest RGB565, RGBA4444 and RGBA5551 are little-endian packed words.
// Android unpack alignment applies to row starts, not to the final texel.
static Buffer expandPixels(Bytes data,u32 fmt,u32 type,u32 w,u32 h,u64 stride) {
    const auto size=pixelWidth(fmt,type);
    require(size && w && h && w<=8192 && h<=8192 && stride>=w*size && stride<=32768 &&
            data.size()>=stride*(h-1)+w*size,"packed texture bounds");
    Buffer result(4ull*w*h);
    for(u32 y=0;y<h;++y) for(u32 x=0;x<w;++x) {
        auto p=data.data()+stride*y+size*x;
        auto dst=result.data()+4*(w*y+x);
        dst[3]=255;
        if(type==0x1401) {
            if(fmt==0x1906) dst[3]=p[0];
            else if(fmt==0x1909 || fmt==0x190a) {
                dst[0]=dst[1]=dst[2]=p[0];
                if(fmt==0x190a) dst[3]=p[1];
            } else std::memcpy(dst,p,size);
        } else {
            const u32 bits=p[0]|(p[1]<<8);
            auto channel=[&](u32 shift,u32 mask) {return u8((((bits>>shift)&mask)*255+mask/2)/mask);};
            if(type==0x8363) {
                dst[0]=channel(11,31);dst[1]=channel(5,63);dst[2]=channel(0,31);
            } else if(type==0x8033) {
                for(u32 i=0;i<4;++i) dst[i]=channel(12-4*i,15);
            } else {
                dst[0]=channel(11,31);dst[1]=channel(6,31);dst[2]=channel(1,31);dst[3]=channel(0,1);
            }
        }
    }
    return result;
}

#include "etc_compute.inl"

D3D12_RESOURCE_DESC Graphics::State::textureDesc(const Texture& t) {
    require(t.w && t.h,"undefined texture dimensions");
    const auto capacity=u32(std::bit_width(std::max(t.w,t.h)));
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width=t.w;desc.Height=t.h;desc.DepthOrArraySize=1;desc.MipLevels=u16(capacity);
    desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;
    if(t.mask) {
        desc.Format=DXGI_FORMAT_R8_UNORM;
        desc.MipLevels=1;
        return desc;
    }
    if(t.format!=0x8d64) desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    else if(t.w*t.h>=128*128 && prepareEtc()) desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    return desc;
}

void Graphics::State::materialize(Texture& t) {
    if(t.storage) return;
    const auto started=Perf::Clock::now();
    const auto desc=textureDesc(t);
    const u64 length=device->GetResourceAllocationInfo(0,1,&desc).SizeInBytes;
    if(length>textureBudget-textureBytes)
        throw Unsupported(format("GPU texture budget used={} request={} limit={}",textureBytes,length,textureBudget));
    jobs.acquire(desc,length,textureBudget-textureBytes,t.storage);
    textureBytes+=length;
    if(t.format==0x8d64 && !t.mask) jobs.prime(desc,length,textureBudget-textureBytes,textureBudget);
    texturePeak=std::max(texturePeak,textureBytes);
    t.size=length;
    Perf::render.texture+=Perf::elapsed(started);
    for(u32 level=0;level<t.levels;++level) {
        auto& block=t.etc.at(level);
        if(block.empty()) continue;
        const auto mw=std::max(1u,t.w>>level),mh=std::max(1u,t.h>>level);
        decodeLevel(t,block,mw,mh,level);
        packedBytes-=block.size();t.encoded-=block.size();
        Buffer{}.swap(block);
    }
}

void Graphics::resourceCommand(Cpu& cpu,string_view name) {
    auto& s=*gpu;
    const auto a=u32(cpu.arg(0));
    const auto b=cpu.arg(1),c=cpu.arg(2),d=cpu.arg(3);
    if(name=="glGenTextures" || name=="glDeleteTextures") {
        require(a<=4096 && b<=UINT64_MAX-4ull*a,"invalid texture name range");
        for(u32 i=0;i<a;++i) {
            if(name=="glGenTextures") {
                require(s.textures.size()<4096 && s.nextTexture!=0,"GLES texture limit");
                auto id=s.nextTexture++;
                s.textures.try_emplace(id);
                cpu.store<u32>(b+4ull*i,id);
            } else {
                const auto id=cpu.load<u32>(b+4ull*i);
                auto it=s.textures.find(id);
                if(it==s.textures.end()) continue;
                for(auto& unit:s.units) {
                    if(unit.texture2D==id) unit.texture2D=0;
                    if(unit.cube==id) unit.cube=0;
                }
                for(auto& [_,f]:s.targets) if(f.texture==id) f.texture=0;
                s.textureBytes-=it->second.size;
                s.packedBytes-=it->second.encoded;
                s.textures.erase(it);
            }
        }
        return;
    }
    if(name=="glTexImage2D" || name=="glTexSubImage2D" || name=="glCompressedTexImage2D") {
        const bool compressed=name=="glCompressedTexImage2D";
        const bool create=name!="glTexSubImage2D";
        const auto id=s.units.at(s.activeUnit).texture2D;
        const u32 w=u32(create?d:cpu.arg(4)),h=u32(cpu.arg(create?4:5));
        const u32 x=create?0:u32(c),y=create?0:u32(d);
        const u64 source=cpu.arg(compressed?7:8);
        const u32 fmt=u32(cpu.arg(6)),type=u32(cpu.arg(7)),size=pixelWidth(fmt,type);
        const auto level=u32(b);
        if(a!=0xde1 || level>=14 || !id || (create && (u32(c)!=(compressed?0x8d64u:fmt) || u32(cpu.arg(5)))) ||
           (!compressed && !size))
            throw Unsupported(format("{} target={:#x} level={} size={}x{} format={:#x} type={:#x}",
                name,a,b,w,h,cpu.arg(6),cpu.arg(7)));
        require(w<=8192 && h<=8192,"texture dimensions");
        auto& object=s.textures.at(id);
        // A replacement ETC1 font has a single, immutable R8 mip. Only a
        // complete redefinition can detach a name from this shared page.
        require(!object.mask || (create && !level),"cannot modify a compressed font atlas");
        if(create && !level) {
            require(w && h,"empty texture");
            s.textureBytes-=object.size;
            s.packedBytes-=object.encoded;
            object.storage.Reset();
            object.size=0;object.w=w;object.h=h;object.levels=1;
            object.opaque=compressed || fmt==0x1907;
            object.mask=false;object.fontSlot=0;
            object.format=u32(c);
            object.etc={};object.encoded=0;
        }
        require(level<u32(std::bit_width(std::max(object.w,object.h))) &&
                (create?level<=object.levels:level<object.levels),"invalid mip level");
        const auto mw=std::max(1u,object.w>>level),mh=std::max(1u,object.h>>level);
        if(create) {
            require(w==mw && h==mh && object.format==u32(c),"mip dimensions or format");
            object.levels=std::max(object.levels,level+1);
            if(compressed) {
                const u64 length=8ull*((w+3)/4)*((h+3)/4);
                auto& block=object.etc.at(level);
                require(length==u32(cpu.arg(6)) && s.packedBytes+length<=(256ull<<20) && source,"ETC1 upload bounds");
                auto data=cpu.bytes(source,length);
                if(!level && h==2048 && (w==1024 || w==2048) && s.replaceFont(object,data,cpu)) return;
                if(object.storage) {
                    s.decodeLevel(object,data,w,h,level);
                } else {
                    object.encoded=object.encoded-block.size()+length;
                    s.packedBytes=s.packedBytes-block.size()+length;
                    block=std::move(data);
                    if(!s.checkedEtc) s.materialize(object);
                    else if(!level && s.jobs.textures) {
                        Perf::Timer timing(&Perf::render.texture);
                        const auto desc=s.textureDesc(object);
                        const auto bytes=s.device->GetResourceAllocationInfo(0,1,&desc).SizeInBytes;
                        s.jobs.prime(desc,bytes,s.textureBudget-s.textureBytes,s.textureBudget);
                    }
                }
                std::cout<<format("GLES ETC1 id={} {}x{} encoded={} queued={} level={}\n",id,w,h,length,s.packedBytes,level);
                return;
            }
            s.materialize(object);
            std::cout<<format("GLES D3D12 texture id={} RGBA8={}x{} initial_data={}\n",id,w,h,source!=0);
            if(!source) return;
        }
        s.materialize(object);
        require(u64(x)+w<=mw && u64(y)+h<=mh,"texture region bounds");
        if(w && h) {
            const u64 stride=up(w*size,s.unpack);
            auto bytes=cpu.bytes(source,stride*(h-1)+w*size);
            if(size==4) s.upload(object,x,y,w,h,bytes,stride,level);
            else {
                auto rgba=expandPixels(bytes,fmt,type,w,h,stride);
                s.upload(object,x,y,w,h,rgba,w*4,level);
                std::cout<<format("GLES unpack format={:#x} type={:#x} {}x{} to=RGBA8\n",fmt,type,w,h);
            }
        }
        return;
    }
    if(name=="glGenBuffers" || name=="glDeleteBuffers") {
        require(a<=4096 && b<=UINT64_MAX-4ull*a,"invalid buffer name range");
        for(u32 i=0;i<a;++i) {
            if(name=="glGenBuffers") {
                require(s.buffers.size()<4096 && s.nextBuffer!=0,"GLES buffer object limit");
                auto id=s.nextBuffer++;
                s.buffers.try_emplace(id);
                cpu.store<u32>(b+4ull*i,id);
            } else {
                const auto id=cpu.load<u32>(b+4ull*i);
                auto it=s.buffers.find(id);
                if(it==s.buffers.end()) continue;
                if(s.arrayBuffer==id) s.arrayBuffer=0;
                if(s.indexBuffer==id) s.indexBuffer=0;
                s.bufferBytes-=it->second.size;
                s.buffers.erase(it);
            }
        }
        return;
    }
    if(a!=0x8892 && a!=0x8893) throw Unsupported(format("GLES buffer target {:#x}",a));
    const auto id=a==0x8892?s.arrayBuffer:s.indexBuffer;
    require(id && s.buffers.contains(id),"no bound GLES buffer");
    auto& object=s.buffers.at(id);
    const bool create=name=="glBufferData";
    const u64 offset=create?0:b,length=create?b:c,src=create?c:d;
    if(create) {
        require(u32(d)==0x88e0 || u32(d)==0x88e4 || u32(d)==0x88e8,"unknown GLES buffer usage");
        require(length<=64ull<<20 && s.bufferBytes-object.size+length<=256ull<<20,"GPU buffer budget");
        State::BufferObject next;
        next.size=length;
        next.usage=u32(d);
        next.shadow.resize(length);
        s.bufferBytes=s.bufferBytes-object.size+length;
        object=std::move(next);
        std::cout<<format("GLES D3D12 buffer id={} target={:#x} bytes={} initial_data={}\n",id,a,length,src!=0);
    }
    require(offset<=object.size && length<=object.size-offset,"GLES subdata bounds");
    if(!length || (create && !src)) return;
    cpu.get(src,std::span<u8>(object.shadow).subspan(offset,length));
    // Previous versions stay alive in their command batches. Publish this
    // version lazily so consecutive subdata edits cost one GPU allocation.
    object.invalidate();
}

u32 Graphics::integer(u32 token) const {
    // Report the GLES limits for each resource type independently. ETC1 is
    // decoded on upload, so the guest sees no native compressed formats.
    u32 value=0;
    switch(token) {
    case 0x8872: value=D3D12_COMMONSHADER_SAMPLER_SLOT_COUNT;break;
    case 0x0d33: value=D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;break;
    case 0x851c: value=D3D12_REQ_TEXTURECUBE_DIMENSION;break;
    case 0x8869: value=D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT;break;
    case 0x0d52:case 0x0d53:case 0x0d54:case 0x0d55:value=8;break;
    case 0x0d56:value=32;break;
    case 0x0d57:case 0x86a2:value=0;break;
    case 0x8ca6:value=gpu->framebuffer;break;
    case 0x8ca7:value=gpu->renderbuffer;break;
    case 0x8894:value=gpu->arrayBuffer;break;
    case 0x8895:value=gpu->indexBuffer;break;
    case 0x8b8d:value=gpu->program;break;
    case 0x84e0:value=0x84c0+gpu->activeUnit;break;
    case 0x8069:value=gpu->units.at(gpu->activeUnit).texture2D;break;
    case 0x0cf5:value=gpu->unpack;break;
    case 0x0d05:value=gpu->pack;break;
    default:throw Unsupported(format("glGetIntegerv({:#x})",token));
    }
    return value;
}

// Cache translated state for the next draw. D3D12 bakes most of these
// settings into the graphics pipeline when the shaders are known.
void Graphics::setState(string_view name,u32 a,u32 b,u32 c,u32 d) {
    auto& s=*gpu;
    auto unsupported=[&]{return Unsupported(format("GLES {}({:#x}, {:#x}, {:#x}, {:#x})",name,a,b,c,d));};
    auto unit=[](u32 x) {
        float f=std::bit_cast<float>(x);
        require(std::isfinite(f),"invalid float in GLES state");
        return std::clamp(f,0.0f,1.0f);
    };
    if(name=="glLineWidth") {
        float width=std::bit_cast<float>(a);
        if(!std::isfinite(width) || width<=0) throw unsupported();
        s.lineWidth=width;
        std::cout<<"GLES line_width="<<width<<"\n";
    } else if((name=="glEnableVertexAttribArray" || name=="glDisableVertexAttribArray") && a<s.attributes.size()) {
        s.attributes.at(a)=name=="glEnableVertexAttribArray";
    } else if(name=="glActiveTexture" && a>=0x84c0 && a-0x84c0<s.units.size()) {
        s.activeUnit=a-0x84c0;
    } else if(name=="glBindTexture" && (a==0xde1 || a==0x8513) && (!b || s.textures.contains(b))) {
        if(b) {
            auto& texture=s.textures.at(b);
            require(!texture.target || texture.target==a,"inconsistent texture type");
            texture.target=a;
        }
        auto& unitState=s.units.at(s.activeUnit);
        (a==0xde1?unitState.texture2D:unitState.cube)=b;
    } else if(name=="glTexParameteri" && a==0xde1 && s.units[s.activeUnit].texture2D) {
        auto& texture=s.textures.at(s.units[s.activeUnit].texture2D);
        switch(b) {
        case 0x2800:texture.magFilter=c;break;
        case 0x2801:texture.minFilter=c;break;
        case 0x2802:texture.wrapS=c;break;
        case 0x2803:texture.wrapT=c;break;
        default:throw unsupported();
        }
    } else if(name=="glBindBuffer" && (a==0x8892 || a==0x8893) && (!b || s.buffers.contains(b))) {
        (a==0x8892?s.arrayBuffer:s.indexBuffer)=b;
    } else if(name=="glBindFramebuffer" && a==0x8d40 && (!b || s.targets.contains(b))) {
        s.framebuffer=b;
    } else if(name=="glBindRenderbuffer" && a==0x8d41 && (!b || s.renderbuffers.contains(b))) {
        s.renderbuffer=b;
    } else if(name=="glClearDepthf") {
        s.clearDepth=unit(a);
        std::cout<<"GLES clear_depth="<<s.clearDepth<<"\n";
    } else if(name=="glClearColor") {
        s.clearColor={unit(a),unit(b),unit(c),unit(d)};
    } else if(name=="glClearStencil") {
        s.clearStencil=a;
    } else if(name=="glDepthRangef") {
        s.viewport.MinDepth=unit(a);
        s.viewport.MaxDepth=unit(b);
    } else if(name=="glClear") {
        if(!s.framebuffer && !(a&~0x4500u) && (a&0x4100)==0x4100 &&
           !s.scissorEnabled && s.blend.RenderTargetWriteMask==15 && s.depthState.DepthWriteMask)
            clearAndVerify(false);
        else s.clear(a);
    } else if(name=="glDepthFunc" && a>=0x200 && a<=0x207) {
        s.depthState.DepthFunc=D3D12_COMPARISON_FUNC(a-0x200+1);
        std::cout<<format("GLES depth_func={:#x} d3d12_comparison={}\n",a,int(s.depthState.DepthFunc));
    } else if(name=="glDepthMask") {
        s.depthState.DepthWriteMask=a?D3D12_DEPTH_WRITE_MASK_ALL:D3D12_DEPTH_WRITE_MASK_ZERO;
    } else if(name=="glEnable" || name=="glDisable") {
        bool enable=name=="glEnable";
        switch(a) {
        case 0xb71:s.depthState.DepthEnable=enable;break;
        case 0xb44:s.cullEnabled=enable;break;
        case 0xbe2:s.blend.BlendEnable=enable;break;
        case 0xc11:s.scissorEnabled=enable;break;
        case 0xbd0:s.dither=enable;break;
        case 0xb90:if(enable) throw unsupported();s.depthState.StencilEnable=FALSE;break;
        default:throw unsupported();
        }
    } else if(name=="glFrontFace" && (a==0x900 || a==0x901)) {
        s.ccw=a==0x901;
    } else if(name=="glCullFace" && (a==0x404 || a==0x405)) {
        s.cullMode=a==0x404?D3D12_CULL_MODE_FRONT:D3D12_CULL_MODE_BACK;
    } else if(name=="glColorMask") {
        s.blend.RenderTargetWriteMask=u8((a?1:0)|(b?2:0)|(c?4:0)|(d?8:0));
    } else if(name=="glPixelStorei" && (a==0xd05 || a==0xcf5) && (b==1 || b==2 || b==4 || b==8)) {
        (a==0xd05?s.pack:s.unpack)=b;
    } else if((name=="glViewport" || name=="glScissor") && c<=32768 && d<=32768) {
        auto x=std::int64_t(std::int32_t(a)),y=std::int64_t(s.logicalHeight)-std::int32_t(b)-d;
        if(x<INT32_MIN || x+c>INT32_MAX || y<INT32_MIN || y+d>INT32_MAX) throw unsupported();
        if(name=="glViewport") s.viewport={float(x),float(y),float(c),float(d),s.viewport.MinDepth,s.viewport.MaxDepth};
        else s.scissor={LONG(x),LONG(y),LONG(x+c),LONG(y+d)};
    } else if(name=="glBlendFunc" || name=="glBlendFuncSeparate") {
        auto factor=[&](u32 f,bool alpha) {
            switch(f) {
            case 0:return D3D12_BLEND_ZERO;
            case 1:return D3D12_BLEND_ONE;
            case 0x300:return alpha?D3D12_BLEND_SRC_ALPHA:D3D12_BLEND_SRC_COLOR;
            case 0x301:return alpha?D3D12_BLEND_INV_SRC_ALPHA:D3D12_BLEND_INV_SRC_COLOR;
            case 0x302:return D3D12_BLEND_SRC_ALPHA;
            case 0x303:return D3D12_BLEND_INV_SRC_ALPHA;
            case 0x304:return D3D12_BLEND_DEST_ALPHA;
            case 0x305:return D3D12_BLEND_INV_DEST_ALPHA;
            case 0x306:return alpha?D3D12_BLEND_DEST_ALPHA:D3D12_BLEND_DEST_COLOR;
            case 0x307:return alpha?D3D12_BLEND_INV_DEST_ALPHA:D3D12_BLEND_INV_DEST_COLOR;
            default:throw unsupported();
            }
        };
        s.blend.SrcBlend=factor(a,false);s.blend.DestBlend=factor(b,false);
        s.blend.SrcBlendAlpha=factor(name=="glBlendFunc"?a:c,true);
        s.blend.DestBlendAlpha=factor(name=="glBlendFunc"?b:d,true);
    } else throw unsupported();
}

string Graphics::query(u32 token) const {
    if(token==0x1f00) return "SixGuns-PC";
    if(token==0x1f01) return gpu->renderer;
    if(token==0x1f03) return ""; // No optional GLES extensions implemented.
    throw Unsupported(format("glGetString({:#x})",token));
}
}

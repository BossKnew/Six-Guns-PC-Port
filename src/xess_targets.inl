namespace xe {
struct Pose {
    motion::Matrix matrix{};
    std::vector<float> points;
    void sample(const motion::Draw& d,const motion::Scene& old,float alpha) {
        if(d.match<0 || alpha>=1) {
            matrix=d.transform;
            points=d.points;
            return;
        }
        const auto& from=old.draws[d.match];
        motion::lerp(matrix.data(),from.transform.data(),d.transform.data(),16,alpha);
        points.resize(d.points.size());
        motion::lerp(points.data(),from.points.data(),d.points.data(),points.size(),alpha);
    }
};
// CPU-skinned player positions are in world coordinates. Their transform
// contains only view * projection. Factor its orthogonal basis and convert
// GL clip z to the same reversed D3D [0,1] range used by glsl.inl.
inline bool camera(const motion::Matrix& m,xefg_swapchain_frame_constant_data_t& c) {
    auto dot=[&](int a,int b){return m[a]*m[b]+m[a+4]*m[b+4]+m[a+8]*m[b+8];};
    const float sx=std::sqrt(dot(0,0)),sy=std::sqrt(dot(1,1)),w=std::sqrt(dot(3,3));
    if(!(sx>.1f && sy>.1f && std::abs(w-1)<.06f)) return false;
    const float slope=dot(2,3)/(w*w);
    const float intercept=(m[14]-slope*m[15])*.5f;
    if(!(intercept>0 && std::isfinite(intercept))) return false;
    // Row-major, right-handed camera looking down -Z.
    for(int i=0;i<16;i+=4) {
        c.viewMatrix[i]=m[i]/sx;
        c.viewMatrix[i+1]=m[i+1]/sy;
        c.viewMatrix[i+2]=-m[i+3]/w;
    }
    c.viewMatrix[15]=1;
    c.projectionMatrix[0]=sx;c.projectionMatrix[5]=sy;
    c.projectionMatrix[10]=-.5f*(slope+1)*w;
    c.projectionMatrix[11]=-w;
    c.projectionMatrix[14]=intercept;
    return true;
}
inline bool cut(const xefg_swapchain_frame_constant_data_t& a,const xefg_swapchain_frame_constant_data_t& b) {
    float direction=0,distance2=0;
    for(int i=0;i<12;i+=4) {
        direction+=a.viewMatrix[i+2]*b.viewMatrix[i+2];
        // Invert the rigid transform. Translation alone changes rapidly
        // when turning far away from the world origin.
        float delta=0;
        for(int j=0;j<3;++j)
            delta+=a.viewMatrix[i+j]*a.viewMatrix[12+j]-b.viewMatrix[i+j]*b.viewMatrix[12+j];
        distance2+=delta*delta;
    }
    return direction<.75f || distance2>64 || std::abs(a.projectionMatrix[5]-b.projectionMatrix[5])>.5f;
}
// A character shader can also draw a rigid prop with a model transform.
// Only an indexed, CPU-skinned world stream gives a model-free camera.
inline size_t cameraDraw(const motion::Scene& scene) {
    size_t best=scene.draws.size();
    for(size_t i=0;i<scene.draws.size();++i) {
        const auto& d=scene.draws[i];
        if(d.matrix<0 || !d.depthTest || !d.worldStream() || !d.shape.indices ||
           d.components!=4 || d.shape.stride!=16) continue;
        if(d.character) return i;
        if(best==scene.draws.size()) best=i;
    }
    return best;
}
inline bool cameraCut(const motion::Scene& from,const motion::Scene& to) {
    const auto a=cameraDraw(from),b=cameraDraw(to);
    if(a==from.draws.size() || b==to.draws.size()) return false;
    xefg_swapchain_frame_constant_data_t old{},current{};
    return camera(from.draws[a].transform,old) && camera(to.draws[b].transform,current) && cut(old,current);
}
inline float halton(unsigned n,unsigned base) {
    float value=0,weight=1;
    for(;n;n/=base) {
        weight/=float(base);
        value+=float(n%base)*weight;
    }
    return value-.5f;
}
struct Targets {
    using Resource=ComPtr<ID3D12Resource>;
    static constexpr auto read=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    static constexpr auto render=D3D12_RESOURCE_STATE_RENDER_TARGET;
    static constexpr auto write=D3D12_RESOURCE_STATE_DEPTH_WRITE;
    static constexpr auto uav=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    Resource scene,sceneLdr,depth,velocity,resolved;
    ComPtr<ID3D12DescriptorHeap> rtvs,dsv;
    ComPtr<ID3D12RootSignature> root;
    std::array<ComPtr<ID3D12PipelineState>,2> pipeline;
    D3D12_CPU_DESCRIPTOR_HANDLE target{},vectors{},z{};
    std::weak_ptr<motion::Scene> last;
    std::vector<Pose> past,current;
    Runtime::Clock::time_point time{};
    bool drawn=false,ready=false;
    unsigned phase=0;
    u64 frames=0,movingDraws=0;
    void reset() {
        last.reset();phase=0;time={};ready=false;
    }
    void release() {
        reset();
        scene.Reset();sceneLdr.Reset();depth.Reset();velocity.Reset();resolved.Reset();
        rtvs.Reset();dsv.Reset();
        past.clear();current.clear();
    }
    void create(ID3D12Device* device,unsigned w,unsigned h,xess_2d_t input,bool upscale,bool hdrScene,bool needLdr) {
        if(!root) createPipeline(device);
        auto texture=[&](Resource& resource,UINT x,UINT y,DXGI_FORMAT fmt,D3D12_RESOURCE_FLAGS flags) {
            D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC d{};
            d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            d.Width=x;d.Height=y;d.DepthOrArraySize=1;d.MipLevels=1;d.SampleDesc.Count=1;
            d.Format=fmt;d.Flags=flags;
            checked(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&d,read,nullptr,
                IID_PPV_ARGS(&resource)),"temporal surface");
        };
        texture(scene,input.x,input.y,hdrScene?DXGI_FORMAT_R16G16B16A16_FLOAT:DXGI_FORMAT_R8G8B8A8_UNORM,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
        if(upscale && needLdr)
            texture(sceneLdr,input.x,input.y,DXGI_FORMAT_R8G8B8A8_UNORM,D3D12_RESOURCE_FLAG_NONE);
        texture(depth,input.x,input.y,DXGI_FORMAT_R32_TYPELESS,D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
        texture(velocity,input.x,input.y,DXGI_FORMAT_R16G16_FLOAT,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
        texture(resolved,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,
                upscale?D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS:D3D12_RESOURCE_FLAG_NONE);
        D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_RTV,2};
        checked(device->CreateDescriptorHeap(&heap,IID_PPV_ARGS(&rtvs)),"temporal RTVs");
        heap={D3D12_DESCRIPTOR_HEAP_TYPE_DSV,1};
        checked(device->CreateDescriptorHeap(&heap,IID_PPV_ARGS(&dsv)),"temporal DSV");
        target=vectors=rtvs->GetCPUDescriptorHandleForHeapStart();
        vectors.ptr+=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        z=dsv->GetCPUDescriptorHandleForHeapStart();
        device->CreateRenderTargetView(scene.Get(),nullptr,target);
        device->CreateRenderTargetView(velocity.Get(),nullptr,vectors);
        D3D12_DEPTH_STENCIL_VIEW_DESC view{};
        view.ViewDimension=D3D12_DSV_DIMENSION_TEXTURE2D;view.Format=DXGI_FORMAT_D32_FLOAT;
        device->CreateDepthStencilView(depth.Get(),&view,z);
    }
    void createPipeline(ID3D12Device* device) {
        D3D12_ROOT_PARAMETER param{};
        param.ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        param.Constants={0,0,34};
        D3D12_ROOT_SIGNATURE_DESC sig{1,&param,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        ComPtr<ID3DBlob> bytes;
        checked(D3D12SerializeRootSignature(&sig,D3D_ROOT_SIGNATURE_VERSION_1,&bytes,nullptr),"velocity layout");
        checked(device->CreateRootSignature(0,bytes->GetBufferPointer(),bytes->GetBufferSize(),IID_PPV_ARGS(&root)),
                "velocity root");
        // Rasterize with the same jitter and depth test as the world. Subtract
        // unjittered clip positions after perspective interpolation. Motion
        // maps the current sample to its previous location in input pixels.
        static constexpr char shader[]=R"(
cbuffer Transform:register(b0) {float4x4 cur;float4x4 prev;float2 pixels;}
struct Vertex {float4 p:SV_Position;float4 here:TEXCOORD0;float4 there:TEXCOORD1;};
Vertex vs(float4 p:POSITION0,float4 q:POSITION1) {
    Vertex v;
    v.here=mul(cur,p);
    v.there=mul(prev,q);
    v.p=v.here;
    v.p.z=.5*(v.p.z+v.p.w);
    return v;
}
float2 ps(Vertex v):SV_Target {
    if(v.there.w<=0.0001 || v.here.w<=0.0001) return 0;
    float2 delta=v.there.xy/v.there.w-v.here.xy/v.here.w;
    return clamp(delta,-2,2)*pixels;
}
)";
        auto compile=[&](const char* entry,const char* type) {
            ComPtr<ID3DBlob> code,error;
            auto hr=D3DCompile(shader,sizeof(shader)-1,"velocity",nullptr,nullptr,entry,type,
                               D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&error);
            if(FAILED(hr) && error) std::cout<<static_cast<const char*>(error->GetBufferPointer());
            checked(hr,"velocity shader");
            return code;
        };
        auto vs=compile("vs","vs_5_0"),ps=compile("ps","ps_5_0");
        D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
        p.pRootSignature=root.Get();
        p.VS={vs->GetBufferPointer(),vs->GetBufferSize()};
        p.PS={ps->GetBufferPointer(),ps->GetBufferSize()};
        p.SampleMask=UINT_MAX;p.SampleDesc.Count=1;
        p.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        p.NumRenderTargets=1;p.RTVFormats[0]=DXGI_FORMAT_R16G16_FLOAT;p.DSVFormat=DXGI_FORMAT_D32_FLOAT;
        p.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID;
        p.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;
        p.RasterizerState.DepthClipEnable=TRUE;
        p.RasterizerState.DepthBias=1;
        p.DepthStencilState={TRUE,D3D12_DEPTH_WRITE_MASK_ZERO,D3D12_COMPARISON_FUNC_GREATER_EQUAL};
        p.BlendState.RenderTarget[0].RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_ALL;
        for(unsigned i=0;i<2;++i) {
            auto formatId=i?DXGI_FORMAT_R32G32B32A32_FLOAT:DXGI_FORMAT_R32G32B32_FLOAT;
            const D3D12_INPUT_ELEMENT_DESC elements[]={{"POSITION",0,formatId,0},{"POSITION",1,formatId,1}};
            p.InputLayout={elements,2};
            checked(device->CreateGraphicsPipelineState(&p,IID_PPV_ARGS(&pipeline[i])),"velocity pipeline");
        }
    }
};
} // namespace xe

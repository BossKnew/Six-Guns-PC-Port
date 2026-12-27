// Filter the scene before drawing the native HUD and menus.
static constexpr char displayShader[]=R"(
Texture2D<float4> scene : register(t0);
RWTexture2D<float4> target : register(u0);
SamplerState linearClamp : register(s0);
cbuffer Frame : register(b0) {uint w,h;}
float luma(float3 c) {return dot(c,float3(.299,.587,.114));}
float3 tap(float2 uv) {return scene.SampleLevel(linearClamp,uv,0).rgb;}
float3 smoothEdge(float2 uv,float3 center) {
    float2 px=1.0/float2(w,h);
    float a=luma(tap(uv-px)),b=luma(tap(uv+float2(px.x,-px.y)));
    float c=luma(tap(uv+float2(-px.x,px.y))),d=luma(tap(uv+px));
    float low=min(luma(center),min(min(a,b),min(c,d)));
    float high=max(luma(center),max(max(a,b),max(c,d)));
    if(high-low<max(.04,high*.125)) return center;
    float2 edge=float2(c+d-a-b,a+c-b-d);
    edge/=min(abs(edge.x),abs(edge.y))+max(1.0/128,(a+b+c+d)/32);
    edge=clamp(edge,-8,8)*px;
    float3 nearPair=(tap(uv-edge/6)+tap(uv+edge/6))*.5;
    float3 result=nearPair*.5+(tap(uv-edge*.5)+tap(uv+edge*.5))*.25;
    float y=luma(result);
    return y<low || y>high ? nearPair:result;
}
[numthreads(8,8,1)]
void main(uint3 p : SV_DispatchThreadID) {
    if(p.x>=w || p.y>=h) return;
    float4 color=scene[p.xy];
    color.rgb=smoothEdge((p.xy+.5)/float2(w,h),color.rgb);
    target[p.xy]=color;
}
)";

void Graphics::State::prepareDisplay() {
    ComPtr<ID3DBlob> shader,error,layout;
    auto status=D3DCompile(displayShader,sizeof(displayShader)-1,nullptr,nullptr,nullptr,"main","cs_5_0",
                           D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&shader,&error);
    if(FAILED(status) && error) throw Unsupported(static_cast<const char*>(error->GetBufferPointer()));
    checked(status,"display shader");
    D3D12_DESCRIPTOR_RANGE ranges[]={{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,1,0,0,0},
                                     {D3D12_DESCRIPTOR_RANGE_TYPE_UAV,1,0,0,1}};
    D3D12_ROOT_PARAMETER args[2]{};
    args[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    args[0].DescriptorTable={2,ranges};
    args[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    args[1].Constants={0,0,2};
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter=D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy=1;sampler.ComparisonFunc=D3D12_COMPARISON_FUNC_ALWAYS;
    D3D12_ROOT_SIGNATURE_DESC signature{2,args,1,&sampler};
    checked(D3D12SerializeRootSignature(&signature,D3D_ROOT_SIGNATURE_VERSION_1,&layout,nullptr),"display layout");
    checked(device->CreateRootSignature(0,layout->GetBufferPointer(),layout->GetBufferSize(),
                                         IID_PPV_ARGS(&displayRoot)),"display root");
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature=displayRoot.Get();
    desc.CS={shader->GetBufferPointer(),shader->GetBufferSize()};
    checked(device->CreateComputePipelineState(&desc,IID_PPV_ARGS(&displayPipeline)),"display pipeline");
}

void Graphics::finishDisplay() {
    if(!gpu->temporal.drawn && !gpu->filterDone && gpu->geometry && gpu->spatialAA())
        gpu->displayPass();
}
void Graphics::State::displayPass() {
    auto& s=*this;
    if(settings.aa==AntiAliasing::Off) return;
    ++aaScenes;
    if(settings.aa==AntiAliasing::SMAA) {drawSmaa();return;}
    if(!s.displayPipeline) s.prepareDisplay();
    auto desc=s.color->GetDesc();
    D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
    constexpr auto read=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto write=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    constexpr auto render=D3D12_RESOURCE_STATE_RENDER_TARGET;
    if(!s.filtered) {
        desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        checked(s.device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,write,nullptr,
                IID_PPV_ARGS(&s.filtered)),"display output");
    }
    s.begin(2);
    s.ensureDescriptors();
    auto& batch=s.batch();
    const auto stride=s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto handle=batch.descriptors->GetCPUDescriptorHandleForHeapStart();
    auto table=batch.descriptors->GetGPUDescriptorHandleForHeapStart();
    handle.ptr+=size_t(batch.entries)*stride;table.ptr+=u64(batch.entries)*stride;
    batch.entries+=2;
    s.device->CreateShaderResourceView(s.color.Get(),nullptr,handle);
    handle.ptr+=stride;
    s.device->CreateUnorderedAccessView(s.filtered.Get(),nullptr,nullptr,handle);
    auto transition=[&](ID3D12Resource* res,D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER b{};
        b.Transition={res,0,from,to};
        s.commands->ResourceBarrier(1,&b);
    };
    transition(s.color.Get(),render,read);
    ID3D12DescriptorHeap* heaps[]={batch.descriptors.Get()};
    s.commands->SetDescriptorHeaps(1,heaps);
    s.commands->SetComputeRootSignature(s.displayRoot.Get());
    s.commands->SetPipelineState(s.displayPipeline.Get());
    s.commands->SetComputeRootDescriptorTable(0,table);
    const u32 args[]={s.width,s.height};
    s.commands->SetComputeRoot32BitConstants(1,2,args,0);
    s.commands->Dispatch((s.width+7)/8,(s.height+7)/8,1);
    transition(s.filtered.Get(),write,D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(s.color.Get(),read,D3D12_RESOURCE_STATE_COPY_DEST);
    s.commands->CopyResource(s.color.Get(),s.filtered.Get());
    transition(s.filtered.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,write);
    transition(s.color.Get(),D3D12_RESOURCE_STATE_COPY_DEST,render);
}

// Decompress into the final mip on the direct queue. A later draw observes
// the UAV writes through the subresource barrier without a CPU fence.
static constexpr char etcShader[]=R"(
ByteAddressBuffer blocks : register(t0);
RWTexture2D<float4> pixels : register(u0);
cbuffer Size : register(b0) {uint w,h;}
static const int2 mag[8] = {
    int2(2,8),int2(5,17),int2(9,29),int2(13,42),
    int2(18,60),int2(24,80),int2(33,106),int2(47,183)
};
[numthreads(8,8,1)]
void main(uint3 p : SV_DispatchThreadID) {
    if(p.x>=w || p.y>=h) return;
    uint2 code=blocks.Load2(8*((p.y/4)*((w+3)/4)+p.x/4));
    uint mode=code.x>>24;
    uint side=(((mode&1)!=0?p.y:p.x)&3)>>1;
    int3 v=int3(code.x,code.x>>8,code.x>>16)&255;
    if((mode&2)!=0) {
        v=(v>>3)+int(side)*((v&3)-(v&4));
        v=8*v+(v>>2);
    } else {
        v=17*((v>>(side!=0?0:4))&15);
    }
    uint bits=((code.y&0x00ff00ff)<<8)|((code.y>>8)&0x00ff00ff);
    uint bit=4*(p.x&3)+(p.y&3);
    int2 m=mag[(mode>>(side!=0?2:5))&7];
    int d=((bits>>(16+bit))&1)!=0?m.y:m.x;
    if(((bits>>bit)&1)!=0) d=-d;
    pixels[p.xy]=float4(float3(clamp(v+d,0,255))*(1.0/255.0),1.0);
}
)";

bool Graphics::State::prepareEtc() {
    if(etcAttempted) return etcEnabled;
    etcAttempted=true;
    etcEnabled=jobs.etc(etcRoot,etcPipeline);
    return etcEnabled;
}

bool RenderJobs::buildEtc(ComPtr<ID3D12RootSignature>& signature,ComPtr<ID3D12PipelineState>& state,bool log) {
    const auto mode=hostOption("SG_GPU_ETC");
    if(mode=="off") return false;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{DXGI_FORMAT_R8G8B8A8_UNORM};
    if(FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT,&support,sizeof(support)))
       || !(support.Support2&D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE)) return false;
    ComPtr<ID3DBlob> code,error,layout;
    if(FAILED(D3DCompile(etcShader,sizeof(etcShader)-1,nullptr,nullptr,nullptr,"main","cs_5_0",
                         D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&error))) {
        if(log && error) std::cout<<"D3D12 ETC1 compiler "<<static_cast<const char*>(error->GetBufferPointer())<<'\n';
        return false;
    }
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_UAV,1,0,0,0};
    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable={1,&range};
    params[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[2].Constants={0,0,2};
    D3D12_ROOT_SIGNATURE_DESC rs{3,params};
    if(FAILED(D3D12SerializeRootSignature(&rs,D3D_ROOT_SIGNATURE_VERSION_1,&layout,nullptr)) ||
       FAILED(device->CreateRootSignature(0,layout->GetBufferPointer(),layout->GetBufferSize(),
                                         IID_PPV_ARGS(&signature)))) return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature=signature.Get();
    desc.CS={code->GetBufferPointer(),code->GetBufferSize()};
    return SUCCEEDED(device->CreateComputePipelineState(&desc,IID_PPV_ARGS(&state)));
}

void Graphics::State::decodeLevel(Texture& t,Bytes data,u32 w,u32 h,u32 level) {
    Perf::Timer decoding(&Perf::render.decode);
    require(w && h && w<=8192 && h<=8192 && data.size()==8ull*((w+3)/4)*((h+3)/4),"ETC1 size");
    if(etcEnabled && w*h>=128*128 && data.size()<=(16ull<<20) &&
       (t.storage->GetDesc().Flags&D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) {
        for(size_t i=0;i<data.size();i+=8) if(data[i+3]&2) {
            for(int c=0;c<3;++c) {
                int v=data[i+c];
                require(unsigned((v>>3)+(v&3)-(v&4))<32,"invalid ETC1 differential");
            }
        }
        begin(1);
        auto& b=batch();
        auto& heap=b.descriptors;
        ensureDescriptors();
        const auto stride=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        auto dst=heap->GetCPUDescriptorHandleForHeapStart();
        auto src=heap->GetGPUDescriptorHandleForHeapStart();
        dst.ptr+=SIZE_T(b.entries)*stride;src.ptr+=u64(b.entries++)*stride;
        D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
        view.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
        view.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        view.Texture2D.MipSlice=level;
        device->CreateUnorderedAccessView(t.storage.Get(),nullptr,&view,dst);
        hold(t.storage.Get());
        auto transition=[&](D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to) {
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Transition={t.storage.Get(),level,from,to};
            commands->ResourceBarrier(1,&barrier);
        };
        constexpr auto pixel=D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        constexpr auto uav=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        transition(pixel,uav);
        ID3D12DescriptorHeap* heaps[]={heap.Get()};
        commands->SetDescriptorHeaps(1,heaps);
        commands->SetComputeRootSignature(etcRoot.Get());
        commands->SetPipelineState(etcPipeline.Get());
        commands->SetComputeRootShaderResourceView(0,stage(data));
        commands->SetComputeRootDescriptorTable(1,src);
        const u32 extent[]={w,h};
        commands->SetComputeRoot32BitConstants(2,2,extent,0);
        commands->Dispatch((w+7)/8,(h+7)/8,1);
        ++etcDispatches;etcInput+=data.size();etcOutput+=4ull*w*h;
        if(etcVerified) {transition(uav,pixel);return;}
        // Compare every texel of the first real level, including row padding
        // handling. On mismatch immediately overwrite it with the CPU result.
        const u32 pitch=u32(up(w*4,D3D12_TEXTURE_DATA_PITCH_ALIGNMENT));
        D3D12_HEAP_PROPERTIES props{};props.Type=D3D12_HEAP_TYPE_READBACK;
        auto desc=result->GetDesc();desc.Width=u64(pitch)*h;
        ComPtr<ID3D12Resource> checkBuffer;
        checked(device->CreateCommittedResource(&props,D3D12_HEAP_FLAG_NONE,&desc,
            D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&checkBuffer)),"ETC1 check buffer");
        transition(uav,D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION image{},linear{};
        image.pResource=t.storage.Get();image.SubresourceIndex=level;
        linear.pResource=checkBuffer.Get();linear.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        linear.PlacedFootprint.Footprint={DXGI_FORMAT_R8G8B8A8_UNORM,w,h,1,pitch};
        commands->CopyTextureRegion(&linear,0,0,0,&image,nullptr);
        transition(D3D12_RESOURCE_STATE_COPY_SOURCE,pixel);
        submit();
        auto original=decodeEtc1(data,w,h,false);
        void* ptr=nullptr;
        D3D12_RANGE none{0,0};
        checked(checkBuffer->Map(0,nullptr,&ptr),"ETC1 verify");
        etcVerified=true;
        for(u32 y=0;y<h;++y)
            if(std::memcmp(static_cast<u8*>(ptr)+u64(y)*pitch,original.data()+4ull*y*w,4ull*w)) etcVerified=false;
        checkBuffer->Unmap(0,&none);
        std::cout<<format("D3D12 ETC1 verified={} width={} height={}\n",etcVerified,w,h);
        if(etcVerified) {checkedEtc=true;return;}
        etcEnabled=false;
    }
    auto pixels=decodeEtc1(data,w,h);
    if(!checkedEtc) validatedUpload=false;
    upload(t,0,0,w,h,pixels,4ull*w,level);
    checkedEtc=true;
}

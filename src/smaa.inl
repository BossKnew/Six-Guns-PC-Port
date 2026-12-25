// The build embeds the SMAA shader bytecode and the authors' lookup tables.
// None of these descriptors alias the game's mutable texture/sampler tables.
namespace smaa_data {
#include "../third_party/smaa/AreaTex.h"
#include "../third_party/smaa/SearchTex.h"
#include "ScreenVS.inc"
#include "EdgesPS.inc"
#include "WeightsPS.inc"
#include "BlendPS.inc"
}

void Graphics::State::prepareSmaa() {
    using namespace smaa_data;
    auto& aa=smaa;
    if(!aa.root) {
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,3,0,0,0};
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[0].DescriptorTable={1,&range};
        params[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[1].Constants={0,0,4};
        for(auto& p:params) p.ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC samplers[2]{};
        for(u32 i=0;i<2;++i) {
            auto& sampler=samplers[i];
            sampler.Filter=i?D3D12_FILTER_MIN_MAG_MIP_POINT:D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            sampler.MaxAnisotropy=1;
            sampler.ComparisonFunc=D3D12_COMPARISON_FUNC_ALWAYS;
            sampler.ShaderRegister=i;
            sampler.ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_ROOT_SIGNATURE_DESC desc{2,params,2,samplers};
        ComPtr<ID3DBlob> layout,error;
        checked(D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,&layout,&error),"SMAA signature");
        checked(device->CreateRootSignature(0,layout->GetBufferPointer(),layout->GetBufferSize(),
            IID_PPV_ARGS(&aa.root)),"SMAA root");
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature=aa.root.Get();
        pso.VS={ScreenVS,sizeof(ScreenVS)};
        pso.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;
        pso.RasterizerState.DepthClipEnable=TRUE;
        pso.BlendState.RenderTarget[0].RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_ALL;
        pso.DepthStencilState.DepthFunc=D3D12_COMPARISON_FUNC_ALWAYS;
        pso.SampleMask=UINT_MAX;
        pso.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets=1;
        pso.SampleDesc.Count=1;
        const D3D12_SHADER_BYTECODE passes[]={{EdgesPS,sizeof(EdgesPS)},{WeightsPS,sizeof(WeightsPS)},
                                             {BlendPS,sizeof(BlendPS)}};
        for(u32 i=0;i<aa.surfaces.size();++i) {
            pso.RTVFormats[0]=i?DXGI_FORMAT_R8G8B8A8_UNORM:DXGI_FORMAT_R8G8_UNORM;
            pso.PS=passes[i];
            checked(device->CreateGraphicsPipelineState(&pso,IID_PPV_ARGS(&aa.pipeline[i])),"SMAA pipeline");
        }
        // Keep byte values linear. The reference area table uses .rg,
        // search uses .r. Reuse the renderer's fenced RGBA upload path.
        auto lookup=[&](Texture& table,u32 w,u32 h,Bytes bytes,u32 channels) {
            require(bytes.size()==size_t(w)*h*channels,"SMAA lookup size");
            D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
            auto image=color->GetDesc();
            image.Width=w;image.Height=h;image.Flags=D3D12_RESOURCE_FLAG_NONE;
            checked(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&image,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,nullptr,IID_PPV_ARGS(&table.storage)),"SMAA lookup");
            Buffer rgba(w*h*4);
            for(u32 i=0;i<w*h;++i) {
                rgba[4*i]=bytes[channels*i];
                if(channels==2) rgba[4*i+1]=bytes[2*i+1];
                rgba[4*i+3]=255;
            }
            upload(table,0,0,w,h,rgba,4ull*w);
        };
        lookup(aa.area,AREATEX_WIDTH,AREATEX_HEIGHT,areaTexBytes,2);
        lookup(aa.search,SEARCHTEX_WIDTH,SEARCHTEX_HEIGHT,searchTexBytes,1);
    }
    if(aa.rtv) return;
    D3D12_DESCRIPTOR_HEAP_DESC views{};
    views.NumDescriptors=UINT(aa.surfaces.size());views.Type=D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    checked(device->CreateDescriptorHeap(&views,IID_PPV_ARGS(&aa.rtv)),"SMAA render targets");
    auto handle=aa.rtv->GetCPUDescriptorHandleForHeapStart();
    D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
    for(u32 i=0;i<aa.surfaces.size();++i) {
        auto desc=color->GetDesc();
        if(i==0) desc.Format=DXGI_FORMAT_R8G8_UNORM;
        checked(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,nullptr,IID_PPV_ARGS(&aa.surfaces[i])),"SMAA surface");
        device->CreateRenderTargetView(aa.surfaces[i].Get(),nullptr,handle);
        handle.ptr+=device->GetDescriptorHandleIncrementSize(views.Type);
    }
    std::cout<<format("DISPLAY SMAA 1x preset=high size={}x{}\n",width,height);
}

void Graphics::State::drawSmaa() {
    auto& aa=smaa;
    prepareSmaa();
    begin(9);
    ensureDescriptors();
    auto& b=batch();
    auto* heap=b.descriptors.Get();
    commands->SetDescriptorHeaps(1,&heap);
    commands->SetGraphicsRootSignature(aa.root.Get());
    const D3D12_VIEWPORT vp{0,0,float(width),float(height),0,1};
    const D3D12_RECT bounds{0,0,LONG(width),LONG(height)};
    commands->RSSetViewports(1,&vp);
    commands->RSSetScissorRects(1,&bounds);
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    const float values[]={1.f/width,1.f/height,float(width),float(height)};
    commands->SetGraphicsRoot32BitConstants(1,4,values,0);
    const auto stride=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const auto rtvStride=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    constexpr auto read=D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto write=D3D12_RESOURCE_STATE_RENDER_TARGET;
    auto barrier=[&](ID3D12Resource* image,D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER change{};
        change.Transition={image,0,from,to};
        commands->ResourceBarrier(1,&change);
    };
    auto draw=[&](u32 pass,ID3D12Resource* a,ID3D12Resource* second=nullptr,ID3D12Resource* third=nullptr) {
        auto cpu=heap->GetCPUDescriptorHandleForHeapStart();
        auto table=heap->GetGPUDescriptorHandleForHeapStart();
        cpu.ptr+=size_t(stride)*b.entries;
        table.ptr+=u64(stride)*b.entries;
        for(auto* input:{a,second?second:a,third?third:a}) {
            device->CreateShaderResourceView(input,nullptr,cpu);
            cpu.ptr+=stride;
        }
        b.entries+=3;
        auto target=aa.rtv->GetCPUDescriptorHandleForHeapStart();
        target.ptr+=size_t(rtvStride)*pass;
        barrier(aa.surfaces[pass].Get(),read,write);
        if(pass==0) {
            // The reference edge detector discards flat pixels.
            const float black[4]{};
            commands->ClearRenderTargetView(target,black,0,nullptr);
        }
        commands->OMSetRenderTargets(1,&target,FALSE,nullptr);
        commands->SetPipelineState(aa.pipeline[pass].Get());
        commands->SetGraphicsRootDescriptorTable(0,table);
        commands->DrawInstanced(3,1,0,0);
        barrier(aa.surfaces[pass].Get(),write,pass==2?D3D12_RESOURCE_STATE_COPY_SOURCE:read);
    };
    barrier(color.Get(),write,read);
    draw(0,color.Get());
    draw(1,aa.surfaces[0].Get(),aa.area.storage.Get(),aa.search.storage.Get());
    draw(2,color.Get(),aa.surfaces[1].Get());
    // The last pass samples color, so copy its result back after the draw.
    // Preserve the framebuffer and its existing descriptors for overlays.
    barrier(color.Get(),read,D3D12_RESOURCE_STATE_COPY_DEST);
    commands->CopyResource(color.Get(),aa.surfaces[2].Get());
    barrier(color.Get(),D3D12_RESOURCE_STATE_COPY_DEST,write);
    barrier(aa.surfaces[2].Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,read);
    ++aa.spatial;
}

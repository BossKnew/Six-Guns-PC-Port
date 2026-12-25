// The game unloads these sprites between panels. Re-rasterizing 2,250
// characters for each load was blocking the simulation for ~450ms per page.
namespace {
struct FontSpec {
    zh::Face face;
    u32 width,crc;
    const char* stem;
};
constexpr FontSpec fontSpecs[]={
    {zh::Face::SC,2048,0x64ec5792u,"font_zh_medium"},
    {zh::Face::SC,1024,0x852b3ff0u,"font_zh_small"},
    {zh::Face::TC,2048,0x5c109d4au,"font_zt_medium"},
    {zh::Face::TC,1024,0x7f054b16u,"font_zt_small"}
};
Buffer fontCodes(const Cpu& cpu,bool tc) {
    // Font::MapChar modes 8 (zt) and 2 (zh) have distinct character tables.
    return cpu.bytes(tc?0x31402662:0x31400e2a,2*(tc?2257:2251));
}
// Pure CPU work. No access to game memory, render state or the log on a
// worker. Keep the original palette, advances, baselines, clips and UVs.
constexpr int fontEm(int scale) {return 32*(scale+1);}
Buffer buildFontPage(FontSpec spec,Bytes meta,Bytes encoded,Bytes codes,int scale) {
    const bool tc=spec.face==zh::Face::TC,compact=spec.width==1024;
    const u32 width=spec.width,height=2048;
    const u16 count=read<u16>(meta,6);
    const size_t map=8+9*count;
    const int glyphCount=int(codes.size()/2);
    require(count==glyphCount+(tc || compact) && read<u16>(meta,map)==glyphCount+1,"zh font sprite layout");
    auto image=decodeEtc1(encoded,width,height,false);
    const int pitch=width*scale;
    Buffer sheet(size_t(pitch)*height*scale);
    for(int i=0;i<glyphCount;++i) {
        // Both TC sizes and SC small skip a module in the middle of the table.
        const auto module=read<u16>(meta,map+2+7*i);
        require(module<count,"zh font module");
        auto [x,y,w,h]=read<std::array<u16,4>>(meta,9+module*9);
        require(u32(x)+w<=width && u32(y)+h<=height,"zh glyph rectangle");
        const wchar_t ch=read<u16>(codes,2*i);
        if(ch==L' ') continue;
        int l=w,t=h,r=0,b=0;
        for(int j=0;j<h;++j) for(int k=0;k<w;++k) {
            if(image[4*((y+j)*width+x+k)]<80) continue;
            l=std::min(l,k);r=std::max(r,k+1);t=std::min(t,j);b=std::max(b,j+1);
        }
        if(l>=r || t>=b) continue;
        auto mask=zh::raster({&ch,1},spec.face,fontEm(scale));
        if(!mask.w) {
            // Symbols outside the face should retain their original art.
            for(int j=0;j<h*scale;++j) for(int k=0;k<w*scale;++k)
                sheet[(scale*y+j)*pitch+scale*x+k]=image[4*((y+j/scale)*width+x+k/scale)];
            continue;
        }
        zh::blit(mask,sheet,pitch,scale*(x+l),scale*(y+t),scale*(r-l),scale*(b-t));
    }
    return sheet;
}
}

int Graphics::State::fontScale() const {
    // Leave headroom for scene textures on small D3D budgets. One face
    // (medium + small) costs 24 / 54 / 96 MiB at the three densities.
    if(textureBudget<(768ull<<20) || height<=1080) return 2;
    return height<=1440 || textureBudget<(1024ull<<20)?3:4;
}

// Creating and filling a 64 MiB upload heap on the render thread can
// miss a display deadline. Use only the thread-safe device and private
// resources here. On a failed reservation retain the normal CPU upload.
void Graphics::State::FontImage::stage(ID3D12Device* gpu,const D3D12_RESOURCE_DESC& desc) {
    require(desc.Width%256==0 && desc.Width*desc.Height==pixels.size(),"font footprint");
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type=D3D12_HEAP_TYPE_DEFAULT;
    if(FAILED(gpu->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,
            D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&image)))) return;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width=pixels.size();buffer.Height=buffer.DepthOrArraySize=buffer.MipLevels=1;
    buffer.SampleDesc.Count=1;buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    heap.Type=D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RANGE none{0,0};
    void* data{};
    if(FAILED(gpu->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,
              D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&staging))) ||
       FAILED(staging->Map(0,&none,&data))) {
        staging.Reset();image.Reset();return;
    }
    std::memcpy(data,pixels.data(),pixels.size());
    staging->Unmap(0,nullptr);
    Buffer{}.swap(pixels);
    bytes=gpu->GetResourceAllocationInfo(0,1,&desc).SizeInBytes;
}

void Graphics::State::requestFont(size_t slot) {
    auto& page=fontPages[slot];
    const int scale=fontScale();
    if(page.codes.empty() || page.pending.valid() || page.scale==scale) return;
    const auto spec=fontSpecs[slot];
    const Zip main(mainArchive);
    const auto meta=main.stored(format("fonts/{}.bsprite",spec.stem));
    const auto pvr=Zip(main.stored(format("fonts_android/{}.tga",spec.stem))).stored("alpha.pvr");
    const auto alpha=slice(pvr,52,spec.width*2048/2);
    require(crc32_z(0,alpha.data(),alpha.size())==spec.crc,"font page identity");
    page.building=scale;
    Texture prototype;
    prototype.w=spec.width*scale;prototype.h=2048*scale;prototype.mask=true;
    const auto desc=textureDesc(prototype);
    const bool stage=jobs.textures && textureBudget>=(512ull<<20);
    page.pending=std::async(std::launch::async,
        [spec,scale,layout=Buffer(meta.begin(),meta.end()),data=Buffer(alpha.begin(),alpha.end()),
         codes=page.codes,desc,stage,gpu=device] {
            const auto start=Perf::Clock::now();
            FontImage built;
            built.pixels=buildFontPage(spec,layout,data,codes,scale);
            if(stage) built.stage(gpu.Get(),desc);
            built.buildMs=Perf::elapsed(start)*1e-6;
            return built;
        });
    fontsPending=true;
}

void Graphics::prepareFonts(const Cpu& cpu,bool traditional) {
    if(gpu->mainArchive.empty() || !zh::enabled()) return;
    for(size_t i=0;i<std::size(fontSpecs);++i) {
        if((fontSpecs[i].face==zh::Face::TC)!=traditional) continue;
        auto& page=gpu->fontPages[i];
        if(page.codes.empty()) page.codes=fontCodes(cpu,traditional);
        gpu->requestFont(i);
    }
}

void Graphics::State::bindFont(Texture& tex,size_t slot) {
    auto& page=fontPages[slot];
    tex.mask=true;
    tex.fontSlot=u8(slot+1);
    tex.w=fontSpecs[slot].width*page.scale;
    tex.h=2048*page.scale;
    if(page.resident) {
        tex.storage=page.resident;
        return;
    }
    materialize(tex);
    upload(tex,0,0,tex.w,tex.h,page.pixels,tex.w);
    if(textureBudget>=(512ull<<20)) {
        page.resident=tex.storage;
        page.bytes=std::exchange(tex.size,0);
        Buffer{}.swap(page.pixels);
    }
}

// Swap on the render thread at a frame boundary. Commands already submitted
// retain their own storage references through the batch fence.
void Graphics::State::finishFont(size_t slot) {
    auto& page=fontPages[slot];
    auto built=page.pending.get();
    if(page.scale && page.building!=fontScale()) {
        requestFont(slot); // coalesce changes made during the last build
        return;
    }
    const auto start=Perf::Clock::now();
    textureBytes-=page.bytes;
    page.bytes=0;
    if(page.resident) {
        begin();
        batch().fontRetire.push_back(std::move(page.resident));
    }
    page.pixels=std::move(built.pixels);
    page.scale=page.building;
    if(built.image) {
        require(built.bytes<=textureBudget-textureBytes,"font texture budget");
        textureBytes+=built.bytes;
        texturePeak=std::max(texturePeak,textureBytes);
        page.bytes=built.bytes;
        page.resident=std::move(built.image);
        begin();
        hold(page.resident.Get());
        batch().fontRetire.push_back(std::move(built.staging));
        const auto desc=page.resident->GetDesc();
        D3D12_TEXTURE_COPY_LOCATION src{},dst{};
        src.pResource=batch().fontRetire.back().Get();src.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint.Footprint={desc.Format,UINT(desc.Width),desc.Height,1,UINT(desc.Width)};
        dst.pResource=page.resident.Get();dst.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        commands->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Transition={page.resident.Get(),0,D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
        commands->ResourceBarrier(1,&barrier);
    }
    unsigned rebound=0;
    for(auto& [_,tex]:textures) if(tex.fontSlot==slot+1) {
        textureBytes-=tex.size;
        tex.size=0;
        tex.storage.Reset();
        bindFont(tex,slot);
        ++rebound;
    }
    std::cout<<format("FONT ready={} scale={} em={} height={} rebound={} build_ms={:.3f} swap_ms={:.3f}\n",
        fontSpecs[slot].stem,page.scale,fontEm(page.scale),height,rebound,built.buildMs,Perf::elapsed(start)*1e-6);
}

// Never wait on a resize or upload both large pages on the same frame.
void Graphics::State::updateFonts() {
    fontsPending=false;
    bool installed=false;
    for(size_t i=0;i<fontPages.size();++i) {
        auto& page=fontPages[i];
        requestFont(i);
        if(!page.pending.valid()) continue;
        if(!installed && page.pending.wait_for(std::chrono::seconds(0))==std::future_status::ready) {
            Perf::Timer timing(&Perf::render.font);
            finishFont(i);
            installed=true;
        }
        fontsPending|=page.pending.valid() || page.scale!=fontScale();
    }
}

bool Graphics::State::replaceFont(Texture& tex,Bytes encoded,const Cpu& cpu) {
    if(mainArchive.empty() || !zh::enabled()) return false;
    const auto crc=crc32_z(0,encoded.data(),encoded.size());
    for(size_t i=0;i<std::size(fontSpecs);++i) {
        const auto spec=fontSpecs[i];
        if(tex.w!=spec.width || crc!=spec.crc) continue;
        Perf::Timer timing(&Perf::render.font);
        auto& page=fontPages[i];
        if(page.codes.empty()) page.codes=fontCodes(cpu,spec.face==zh::Face::TC);
        requestFont(i);
        // Only the very first use can lack a previous page to display.
        if(!page.scale) finishFont(i);
        const bool cached=bool(page.resident);
        bindFont(tex,i);
        std::cout<<format("FONT fonts/{}.bsprite face={} page={} scale={}\n",spec.stem,
            zh::name(spec.face),cached?"resident":"prepared",page.scale);
        return true;
    }
    return false;
}

// Check the game's affine quad stream, never a world-space vertex or a
// mutable guest buffer. Do not quantize moving text, rotated labels or
// partial viewports. A translation preserves the original glyph size/UVs.
void Graphics::State::alignGlyphs(Buffer& data,const std::array<float,8>& m) {
    if(m[1]!=0 || m[4]!=0 || !(m[0]>0 && m[5]<0) || nextRun>=128 ||
       viewport.TopLeftX!=0 || viewport.TopLeftY!=0 || viewport.Height!=logicalHeight ||
       std::abs(viewport.Width*scale()-width)>.1f) return;
    if(nextRun==glyphRuns.size()) glyphRuns.emplace_back();
    auto& run=glyphRuns[nextRun++];
    if(run.transform!=m || run.positions!=data) {
        run.transform=m;run.positions=data;run.still=0;
        return;
    }
    if(run.still<3) {++run.still;return;}
    const float dx=m[0]*width*.5f,dy=-m[5]*height*.5f;
    if(!(dx>.01f && dy>.01f && dx<64 && dy<64)) return;
    ++aligned;
    using Quad=std::array<std::array<float,4>,4>;
    for(size_t offset=0;offset<data.size();offset+=sizeof(Quad)) {
        auto v=read<Quad>(data,offset);
        if(v[0][1]!=v[1][1] || v[2][1]!=v[3][1] || v[0][0]!=v[2][0] || v[1][0]!=v[3][0]) continue;
        const float x=v[0][0]*dx+(1+m[2])*width*.5f,y=v[0][1]*dy+(1-m[6])*height*.5f;
        const float sx=(std::round(x)-x)/dx,sy=(std::round(y)-y)/dy;
        for(auto& p:v) {p[0]+=sx;p[1]+=sy;}
        std::memcpy(data.data()+offset,&v,sizeof(v));
    }
}

// Use a complete, measured line even without the optional TTC. Measuring
// each Latin letter in a fixed box loses the baseline and clips wide glyphs.
static zh::Mask systemLabel(std::wstring_view text,UiLanguage language,int em) {
    struct Dib {
        HDC dc=CreateCompatibleDC(nullptr);
        HBITMAP bitmap{};
        HFONT font{};
        ~Dib(){if(dc) DeleteDC(dc);if(bitmap) DeleteObject(bitmap);if(font) DeleteObject(font);}
    } dib;
    const auto family=language==UiLanguage::Traditional?L"Microsoft JhengHei UI":
                      language==UiLanguage::Simplified?L"Microsoft YaHei UI":L"Segoe UI";
    dib.font=CreateFontW(-em,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,family);
    require(dib.dc && dib.font,"graphics menu font");
    SelectObject(dib.dc,dib.font);
    SIZE size{};
    require(GetTextExtentPoint32W(dib.dc,text.data(),int(text.size()),&size) && size.cx>0 && size.cy>0,"UI text size");
    BITMAPINFO info{};
    auto& h=info.bmiHeader;
    h.biSize=sizeof(h);h.biWidth=size.cx;h.biHeight=-size.cy;
    h.biPlanes=1;h.biBitCount=32;h.biCompression=BI_RGB;
    void* pixels=nullptr;
    dib.bitmap=CreateDIBSection(dib.dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
    require(dib.bitmap && pixels,"graphics menu bitmap");
    SelectObject(dib.dc,dib.bitmap);
    SetBkColor(dib.dc,RGB(0,0,0));
    SetTextColor(dib.dc,RGB(255,255,255));
    TextOutW(dib.dc,0,0,text.data(),int(text.size()));
    GdiFlush();
    zh::Mask mask{size.cx,size.cy,Buffer(size_t(size.cx)*size.cy)};
    for(size_t i=0;i<mask.alpha.size();++i) mask.alpha[i]=static_cast<u8*>(pixels)[4*i];
    return mask;
}

// Some characters here don't exist in the game's sprite tables. Render each
// label as one line, with the same bounds at every output resolution.
static Buffer labelMask(const GraphicsMenu& menu,int width,int height) {
    using Menu=GraphicsMenu;
    Buffer result(width*height);
    const auto scale=[&](int v){return MulDiv(v,height,1440);};
    const auto language=menu.language;
    const auto face=language==UiLanguage::Traditional?zh::Face::TC:zh::Face::SC;
    auto label=[&](std::wstring_view text,int x,int y,int em,int maxWidth,bool right=false) {
        if(text.empty()) return;
        const int target=scale(em),sourceEm=std::max(96,2*target);
        auto mask=zh::enabled()?zh::raster(text,face,sourceEm):zh::Mask{};
        if(!mask.w) mask=systemLabel(text,language,sourceEm);
        const int w=std::min(scale(maxWidth),MulDiv(mask.w,target,sourceEm));
        const int h=MulDiv(mask.h,w,mask.w);
        zh::blit(mask,result,width,scale(x)-(right?w:w/2),scale(y)-h/2,w,h);
    };
    label((menu.panel==Menu::Panel::Display?Menu::displayTitle:Menu::graphicsTitle)(language),1280,117,66,1500);
    for(const auto& row:menu.rows()) {
        label(row.caption(language),1040,row.y,62,780,true);
        label(menu.value(row.item),Menu::controlX,row.y,row.item==Menu::Item::Limit?58:60,Menu::valueWidth);
        if(menu.disabled(row.item)) {
            // Muted ink matches the inactive pair of arrows.
            for(int y=scale(row.y-65);y<scale(row.y+65);++y) {
                auto* line=result.data()+size_t(y)*width;
                for(int x=0;x<width;++x) line[x]=u8(line[x]*2/3);
            }
        }
    }
    label(Menu::defaults(language),Menu::resetX,Menu::footerY,46,460);
    label(Menu::apply(language),Menu::applyX,Menu::footerY,46,460);
    return result;
}

// Filter geometry before the native HUD. Use local
// luma contrast to follow diagonal edges and reject samples beyond the
// neighborhood's range. The UI mask stays sharp.
static constexpr char displayShader[]=R"(
Texture2D<float4> scene : register(t0);
Texture2D<float4> labels : register(t1);
RWTexture2D<float4> target : register(u0);
SamplerState linearClamp : register(s0);
cbuffer Frame : register(b0) {uint w,h,aa,menu;}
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
    if(aa) color.rgb=smoothEdge((p.xy+.5)/float2(w,h),color.rgb);
    if(menu) {
        float3 ink=float3(.498,.315,.045);
        if(p.y*1440>h*1160) {
            float2 uv=(float2(p.xy)+.5)/float2(w,h);
            float shadow=labels.SampleLevel(linearClamp,uv-float2(4.0/2560,5.0/1440),0).r;
            color.rgb*=1-.8*shadow;
            ink=1;
        }
        color.rgb=lerp(color.rgb,ink,labels[p.xy].r);
    }
    target[p.xy]=color;
}
)";

void Graphics::State::prepareDisplay() {
    ComPtr<ID3DBlob> shader,error,layout;
    auto status=D3DCompile(displayShader,sizeof(displayShader)-1,nullptr,nullptr,nullptr,"main","cs_5_0",
                           D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&shader,&error);
    if(FAILED(status) && error) throw Unsupported(static_cast<const char*>(error->GetBufferPointer()));
    checked(status,"display shader");
    D3D12_DESCRIPTOR_RANGE ranges[]={{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,2,0,0,0},
                                     {D3D12_DESCRIPTOR_RANGE_TYPE_UAV,1,0,0,2}};
    D3D12_ROOT_PARAMETER args[2]{};
    args[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    args[0].DescriptorTable={2,ranges};
    args[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    args[1].Constants={0,0,4};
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

void Graphics::finishDisplay(const GraphicsMenu& menu) {
    // A pure sprite page needs no scene filter. The PC menu mask is
    // always composited last, including when there is no 3D pass.
    gpu->displayPass(menu,!gpu->temporal.drawn && !gpu->filterDone && gpu->geometry && gpu->spatialAA());
}
void Graphics::State::displayPass(const GraphicsMenu& menu,bool filter) {
    auto& s=*this;
    if(filter && settings.aa!=AntiAliasing::Off) ++aaScenes;
    const bool fxaa=filter && s.settings.aa==AntiAliasing::FXAA;
    if(filter && s.settings.aa==AntiAliasing::SMAA) s.drawSmaa();
    // English uses the game's own OPTIONS, Music and button text layers.
    const bool overlay=menu.drawn && menu.language!=UiLanguage::English;
    if(!overlay && !fxaa) return;
    if(!s.displayPipeline) s.prepareDisplay();
    auto desc=s.color->GetDesc();
    D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
    constexpr auto pixel=D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto read=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto write=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    constexpr auto render=D3D12_RESOURCE_STATE_RENDER_TARGET;
    if(!s.filtered) {
        desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        checked(s.device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,write,nullptr,
                IID_PPV_ARGS(&s.filtered)),"display output");
    }
    if(overlay && (!s.labels.storage || s.labelPanel!=menu.panel || s.labelLanguage!=menu.language || s.labelSettings!=menu.draft ||
                      s.labelSrAvailable!=menu.srAvailable || s.labelFgAvailable!=menu.fgAvailable)) {
        if(!s.labels.storage) {
            desc.Flags=D3D12_RESOURCE_FLAG_NONE;
            desc.Format=DXGI_FORMAT_R8_UNORM;
            s.labels.mask=true;
            checked(s.device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,pixel,nullptr,
                    IID_PPV_ARGS(&s.labels.storage)),"graphics menu labels");
        }
        const auto pixels=labelMask(menu,s.width,s.height);
        s.upload(s.labels,0,0,s.width,s.height,pixels,s.width);
        s.labelSettings=menu.draft;
        s.labelSrAvailable=menu.srAvailable;
        s.labelFgAvailable=menu.fgAvailable;
        s.labelPanel=menu.panel;
        s.labelLanguage=menu.language;
    }
    s.begin(3);
    s.ensureDescriptors();
    auto& batch=s.batch();
    const auto stride=s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto handle=batch.descriptors->GetCPUDescriptorHandleForHeapStart();
    auto table=batch.descriptors->GetGPUDescriptorHandleForHeapStart();
    handle.ptr+=size_t(batch.entries)*stride;table.ptr+=u64(batch.entries)*stride;
    batch.entries+=3;
    s.device->CreateShaderResourceView(s.color.Get(),nullptr,handle);
    handle.ptr+=stride;
    s.device->CreateShaderResourceView(overlay?s.labels.storage.Get():s.color.Get(),nullptr,handle);
    handle.ptr+=stride;
    s.device->CreateUnorderedAccessView(s.filtered.Get(),nullptr,nullptr,handle);
    auto transition=[&](ID3D12Resource* res,D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER b{};
        b.Transition={res,0,from,to};
        s.commands->ResourceBarrier(1,&b);
    };
    transition(s.color.Get(),render,read);
    if(overlay) transition(s.labels.storage.Get(),pixel,read);
    ID3D12DescriptorHeap* heaps[]={batch.descriptors.Get()};
    s.commands->SetDescriptorHeaps(1,heaps);
    s.commands->SetComputeRootSignature(s.displayRoot.Get());
    s.commands->SetPipelineState(s.displayPipeline.Get());
    s.commands->SetComputeRootDescriptorTable(0,table);
    const u32 args[]={s.width,s.height,fxaa,overlay};
    s.commands->SetComputeRoot32BitConstants(1,4,args,0);
    s.commands->Dispatch((s.width+7)/8,(s.height+7)/8,1);
    if(overlay) transition(s.labels.storage.Get(),read,pixel);
    transition(s.filtered.Get(),write,D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(s.color.Get(),read,D3D12_RESOURCE_STATE_COPY_DEST);
    s.commands->CopyResource(s.color.Get(),s.filtered.Get());
    transition(s.filtered.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,write);
    transition(s.color.Get(),D3D12_RESOURCE_STATE_COPY_DEST,render);
}

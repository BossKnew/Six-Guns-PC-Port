// GL framebuffer objects refer to live texture/renderbuffer names. The default
// surface remains separate, so a capture never reads a temporary effect target.
u32 Graphics::State::targetStatus() const {
    if(!framebuffer) return 0x8cd5;
    const auto& f=targets.at(framebuffer);
    if(!f.texture) return 0x8cd7;
    const auto& tex=textures.at(f.texture);
    if(!tex.storage || !(tex.storage->GetDesc().Flags&D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) return 0x8cd6;
    if(f.depth && f.stencil && f.depth!=f.stencil) return 0x8cdd;
    if(auto slot=f.depth?f.depth:f.stencil) {
        const auto& z=renderbuffers.at(slot);
        if(!z.storage || (f.stencil && z.format!=DXGI_FORMAT_D24_UNORM_S8_UINT)) return 0x8cd6;
        if(z.w!=tex.w || z.h!=tex.h) return 0x8cd9;
    }
    return 0x8cd5;
}

Graphics::State::View Graphics::State::view() {
    if(!framebuffer) return {width,height,0,rtv->GetCPUDescriptorHandleForHeapStart(),
        dsv->GetCPUDescriptorHandleForHeapStart(),DXGI_FORMAT_D32_FLOAT,true,false};
    require(targetStatus()==0x8cd5,"incomplete draw framebuffer");
    const auto& f=targets.at(framebuffer);
    auto& tex=textures.at(f.texture);
    // RTV/DSV handles are consumed at recording time. Keep their resources alive.
    auto slot=[&](ComPtr<ID3D12DescriptorHeap>& table,D3D12_DESCRIPTOR_HEAP_TYPE type) {
        if(!table) {
            D3D12_DESCRIPTOR_HEAP_DESC def{};
            def.NumDescriptors=1;def.Type=type;
            checked(device->CreateDescriptorHeap(&def,IID_PPV_ARGS(&table)),"attachment descriptor");
        }
        return table->GetCPUDescriptorHandleForHeapStart();
    };
    View v{tex.w,tex.h,f.texture,slot(targetRtv,D3D12_DESCRIPTOR_HEAP_TYPE_RTV)};
    device->CreateRenderTargetView(tex.storage.Get(),nullptr,v.rtv);
    if(auto id=f.depth?f.depth:f.stencil) {
        auto& z=renderbuffers.at(id);
        v.format=z.format;
        v.depth=f.depth!=0;
        v.stencil=f.stencil!=0;
        v.dsv=slot(targetDsv,D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
        device->CreateDepthStencilView(z.storage.Get(),nullptr,v.dsv);
    }
    return v;
}

void Graphics::State::transition(const View& v,bool begin) {
    if(!v.texture) return;
    if(begin) {
        hold(textures.at(v.texture).storage.Get());
        const auto& f=targets.at(framebuffer);
        if(auto z=f.depth?f.depth:f.stencil) hold(renderbuffers.at(z).storage.Get());
    }
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition={textures.at(v.texture).storage.Get(),0,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_RENDER_TARGET};
    if(!begin) std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter);
    commands->ResourceBarrier(1,&barrier);
}

D3D12_RECT Graphics::State::clip(const View& v) const {
    D3D12_RECT bounds{0,0,LONG(v.w),LONG(v.h)};
    if(!scissorEnabled) return bounds;
    auto box=scissor;
    if(v.texture) {
        box.top=LONG(logicalHeight)-scissor.bottom;
        box.bottom=LONG(logicalHeight)-scissor.top;
    } else if(height!=logicalHeight) {
        const auto scaled=[&](LONG n){return MulDiv(n,int(height),int(logicalHeight));};
        box={scaled(box.left),scaled(box.top),scaled(box.right),scaled(box.bottom)};
    }
    bounds.left=std::clamp(box.left,0L,bounds.right);
    bounds.top=std::clamp(box.top,0L,bounds.bottom);
    bounds.right=std::clamp(box.right,bounds.left,bounds.right);
    bounds.bottom=std::clamp(box.bottom,bounds.top,bounds.bottom);
    return bounds;
}

void Graphics::State::clear(u32 mask) {
    require(!(mask&~0x4500u),"invalid clear mask");
    const auto v=view();
    const auto rect=clip(v);
    if(rect.left==rect.right || rect.top==rect.bottom) return;
    const auto channels=blend.RenderTargetWriteMask;
    if((mask&0x4000) && channels && channels!=15) throw Unsupported("partial channel clear");
    begin();
    transition(v,true);
    if((mask&0x4000) && channels) commands->ClearRenderTargetView(v.rtv,clearColor.data(),1,&rect);
    unsigned flags=0;
    if(v.depth && (mask&0x100) && depthState.DepthWriteMask) flags|=D3D12_CLEAR_FLAG_DEPTH;
    if(v.stencil && (mask&0x400)) flags|=D3D12_CLEAR_FLAG_STENCIL;
    if(flags) commands->ClearDepthStencilView(v.dsv,D3D12_CLEAR_FLAGS(flags),clearDepth,u8(clearStencil),1,&rect);
    rememberClear((mask&0x4000) && channels,flags&D3D12_CLEAR_FLAG_DEPTH,rect);
    transition(v,false);
}

std::optional<u64> Graphics::State::targetCommand(Cpu& cpu,string_view name) {
    const auto a=u32(cpu.arg(0)),b=u32(cpu.arg(1)),c=u32(cpu.arg(2)),d=u32(cpu.arg(3));
    if(name=="glGenFramebuffers" || name=="glDeleteFramebuffers" ||
       name=="glGenRenderbuffers" || name=="glDeleteRenderbuffers") {
        const auto ptr=cpu.arg(1);
        require(a<=1024 && ptr<=UINT64_MAX-4ull*a,"attachment name list");
        const bool fb=name.ends_with("Framebuffers");
        for(u32 i=0;i<a;++i) {
            const auto at=ptr+4ull*i;
            if(name.starts_with("glGen")) {
                auto& next=fb?nextTarget:nextDepth;
                require(next && (fb?targets.size():renderbuffers.size())<1024,"attachment count");
                if(fb) targets.try_emplace(next);
                else renderbuffers.try_emplace(next);
                cpu.store<u32>(at,next++);
            } else if(const auto id=cpu.load<u32>(at)) {
                if(fb) {
                    if(id==framebuffer) framebuffer=0;
                    targets.erase(id);
                } else if(renderbuffers.contains(id)) {
                    if(id==renderbuffer) renderbuffer=0;
                    for(auto& [_,target]:targets) {
                        if(target.depth==id) target.depth=0;
                        if(target.stencil==id) target.stencil=0;
                    }
                    auto& z=renderbuffers.at(id);
                    depthBytes-=4ull*z.w*z.h;
                    renderbuffers.erase(id);
                }
            }
        }
        return 0;
    }
    if(name=="glRenderbufferStorage" && a==0x8d41 && renderbuffer) {
        require(c && d && c<=8192 && d<=8192,"renderbuffer dimensions");
        auto& z=renderbuffers.at(renderbuffer);
        DXGI_FORMAT fmt;
        if(b==0x81a5) fmt=DXGI_FORMAT_D16_UNORM;
        else if(b==0x81a6 || b==0x88f0 || b==0x8d48) fmt=DXGI_FORMAT_D24_UNORM_S8_UINT;
        else if(b==0x81a7 || b==0x8cac) fmt=DXGI_FORMAT_D32_FLOAT;
        else throw Unsupported(format("renderbuffer format={:#x}",b));
        const auto reserved=depthBytes-4ull*z.w*z.h+4ull*c*d;
        require(reserved<=256ull<<20,"depth texture budget");
        auto def=depth->GetDesc();
        def.Width=c;def.Height=d;def.Format=fmt;
        D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
        ComPtr<ID3D12Resource> resource;
        checked(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&def,
                D3D12_RESOURCE_STATE_DEPTH_WRITE,nullptr,IID_PPV_ARGS(&resource)),"depth attachment");
        z={c,d,fmt,std::move(resource)};
        depthBytes=reserved;
        std::cout<<format("GLES renderbuffer id={} format={:#x} {}x{}\n",renderbuffer,b,c,d);
        return 0;
    }
    if(name=="glCheckFramebufferStatus" && a==0x8d40) {
        auto status=targetStatus();
        std::cout<<format("GLES framebuffer id={} status={:#x}\n",framebuffer,status);
        return status;
    }
    if(name=="glFramebufferTexture2D" && a==0x8d40 && b==0x8ce0 && c==0xde1 && framebuffer) {
        require(!u32(cpu.arg(4)) && (!d || textures.contains(d)),"framebuffer texture or level");
        targets.at(framebuffer).texture=d;
        std::cout<<format("GLES framebuffer id={} texture={}\n",framebuffer,d);
        return 0;
    }
    if(name=="glFramebufferRenderbuffer" && a==0x8d40 && c==0x8d41 && framebuffer) {
        require(!d || renderbuffers.contains(d),"unknown renderbuffer");
        auto& target=targets.at(framebuffer);
        if(b==0x8d00) target.depth=d;
        else if(b==0x8d20) target.stencil=d;
        else if(b==0x821a) target.depth=target.stencil=d;
        else throw Unsupported(format("renderbuffer attachment {:#x}",b));
        return 0;
    }
    return std::nullopt;
}

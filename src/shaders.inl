std::optional<u64> Graphics::shaderCommand(Cpu& cpu,string_view name) {
    auto& s=*gpu;
    const auto a=u32(cpu.arg(0)),b=u32(cpu.arg(1));
    if(name.find("Framebuffer")!=name.npos || name.find("Renderbuffer")!=name.npos)
        return s.targetCommand(cpu,name);
    if(name=="glFlush" || name=="glFinish") {s.submit(name=="glFinish");return 0;}
    if(name=="glReleaseShaderCompiler") {
        // A GLES memory hint. Each D3DCompile call already releases all temporary
        // state on return. Linked programs still need their executable bytecode.
        std::cout<<"GLES release compiler transient=0 programs="<<s.programs.size()<<'\n';
        return 0;
    }
    if(name=="glCreateShader") {
        require((a==0x8b31 || a==0x8b30) && s.nextObject<8192,"shader type or count");
        auto id=s.nextObject++;
        s.shaders[id].type=a;
        return id;
    }
    if(name=="glShaderSource") {
        auto& shader=s.shaders.at(a);
        auto data=cpu.arg(2),lengths=cpu.arg(3);
        require(b<=256,"shader segments");
        shader.source.clear();shader.bytecode.Reset();
        for(u32 i=0;i<b;++i) {
            auto ptr=cpu.load<u64>(data+8*i);
            auto size=lengths?cpu.load<std::int32_t>(lengths+4*i):-1;
            require(size<=262144,"shader source size");
            if(size<0) shader.source+=cpu.text(ptr,262144);
            else {
                auto segment=cpu.bytes(ptr,size);
                if(size) shader.source.append(reinterpret_cast<const char*>(segment.data()),size);
            }
            require(shader.source.size()<=262144,"shader size");
        }
        std::cout<<format("SHADER id={} type={:#x} size={}\n",a,shader.type,shader.source.size());
        return 0;
    }
    if(name=="glCompileShader") {
        auto& stage=s.shaders.at(a);
        try {s.shaderJobs.compile(stage);}
        catch(const std::exception& e) {
            throw Unsupported(format("shader {} bytes={} {}",a,stage.source.size(),e.what()));
        }
        return 0;
    }
    if(name=="glGetShaderiv") {
        auto& shader=s.shaders.at(a);
        if(b==0x8b81 || b==0x8b84) {
            cpu.store<u32>(cpu.arg(2),b==0x8b81 && shader.bytecode?1:0);
            return 0;
        }
    }
    if(name=="glGetShaderInfoLog" && s.shaders.at(a).bytecode) {
        if(cpu.arg(2)) cpu.store<u32>(cpu.arg(2),0);
        if(b) cpu.store<u8>(cpu.arg(3),0);
        return 0;
    }
    if(name=="glCreateProgram") {
        require(s.nextObject<8192,"program count");
        auto id=s.nextObject++;
        s.programs.try_emplace(id);
        return id;
    }
    if(name=="glAttachShader") {
        auto& p=s.programs.at(a);
        auto& shader=s.shaders.at(b);
        (shader.type==0x8b31?p.vs:p.ps)=b;
        return 0;
    }
    if(name=="glBindAttribLocation") {
        auto key=cpu.text(cpu.arg(2),128);
        require(b<s.inputs.size(),"attribute slot");
        s.programs.at(a).locations[key]=b;
        std::cout<<format("SHADER bind {}={}\n",key,b);
        return 0;
    }
    if(name=="glLinkProgram") {
        auto& p=s.programs.at(a);
        auto& vs=s.shaders.at(p.vs);
        auto& ps=s.shaders.at(p.ps);
        p.link(vs,ps);
        s.jobs.link(p,vs);
        std::cout<<format("PROGRAM id={} vs={} ps={} attributes={} samplers={} uniforms={}\n",
                          a,p.vs,p.ps,vs.attributes.size(),ps.samplers.size(),p.uniforms.size());
        return 0;
    }
    if(name=="glGetProgramiv" && (b==0x8b82 || b==0x8b84)) {
        cpu.store<u32>(cpu.arg(2),b==0x8b82 && s.programs.at(a).linked?1:0);
        return 0;
    }
    if(name=="glGetProgramInfoLog" && s.programs.at(a).linked) {
        if(cpu.arg(2)) cpu.store<u32>(cpu.arg(2),0);
        if(b) cpu.store<u8>(cpu.arg(3),0);
        return 0;
    }
    // A shader remains alive while attached. A deleted program remains usable
    // until the next program switch, exactly as for the GLES object names.
    auto collectShader=[&](u32 id) {
        if(!id || !s.shaders.contains(id) || !s.shaders.at(id).removed) return;
        for(const auto& [_,p]:s.programs) if(p.vs==id || p.ps==id) return;
        s.shaders.erase(id);
    };
    auto collectProgram=[&](u32 id) {
        if(!id || id==s.program || !s.programs.at(id).removed) return;
        const auto vs=s.programs.at(id).vs,ps=s.programs.at(id).ps;
        s.programs.erase(id);
        collectShader(vs);collectShader(ps);
    };
    if(name=="glDeleteShader") {
        if(a) {s.shaders.at(a).removed=true;collectShader(a);}
        return 0;
    }
    if(name=="glDeleteProgram") {
        if(a) {s.programs.at(a).removed=true;collectProgram(a);}
        return 0;
    }
    if(name=="glUseProgram") {
        if(a) require(s.programs.at(a).linked,"unlinked program");
        const auto old=s.program;
        s.program=a;
        collectProgram(old);
        return 0;
    }
    if(name=="glGetUniformLocation" || name=="glGetAttribLocation") {
        auto& p=s.programs.at(a);
        const auto key=cpu.text(cpu.arg(1),256);
        std::cout<<format("PROGRAM {} {} {}\n",a,name,key);
        if(name=="glGetAttribLocation")
            return s.shaders.at(p.vs).attributes.contains(key)?p.locations.at(key):UINT32_MAX;
        return p.ids.contains(key)?p.ids.at(key):UINT32_MAX;
    }
    if(name.starts_with("glUniform")) {
        s.programs.at(s.program).update(cpu,name,a,b);
        return 0;
    }
    // GLES current attributes belong to the context, independently of
    // enable bits, array bindings, and the program currently in use.
    if(name.starts_with("glVertexAttrib") && name!="glVertexAttribPointer") {
        const auto suffix=name.substr(14);
        if((suffix.size()!=2 && suffix.size()!=3) || suffix[0]<'1' || suffix[0]>'4' ||
           (suffix.substr(1)!="f" && suffix.substr(1)!="fv")) return {};
        const unsigned n=unsigned(suffix[0]-'0');
        std::array<float,4> v{0,0,0,1};
        if(suffix.size()==3) cpu.get(cpu.arg(1),{reinterpret_cast<u8*>(v.data()),4ull*n});
        else for(unsigned i=0;i<n;++i) v[i]=std::bit_cast<float>(u32(cpu.reg(UC_ARM64_REG_S0+i)));
        s.generic.at(a).current=v;
        return 0;
    }
    if(name=="glVertexAttribPointer") {
        auto& v=s.inputs.at(a);
        v={s.arrayBuffer,b,u32(cpu.arg(2)),u32(cpu.arg(4)),bool(cpu.arg(3)),cpu.arg(5)};
        if(Perf::verbose) std::cout<<format("INPUT index={} buffer={} size={} type={:#x} stride={} offset={:#x} norm={}\n",
            a,v.buffer,b,v.type,v.stride,v.offset,v.normalized);
        return 0;
    }
    if(name=="glDrawElements" || name=="glDrawArrays") {
        const bool indexed=name=="glDrawElements";
        const u32 count=indexed?b:u32(cpu.arg(2));
        auto& p=s.programs.at(s.program);
        auto& vertex=s.shaders.at(p.vs);
        if(a>6 || !p.linked || count>1000000)
            throw Unsupported(format("GLES {} primitive={} count={} target={}",name,a,count,s.framebuffer));
        if(count<(a==0?1u:a<=3?2u:3u)) return 0;
        static constexpr D3D_PRIMITIVE_TOPOLOGY topology[]={
            D3D_PRIMITIVE_TOPOLOGY_POINTLIST,D3D_PRIMITIVE_TOPOLOGY_LINELIST,
            D3D_PRIMITIVE_TOPOLOGY_LINESTRIP,D3D_PRIMITIVE_TOPOLOGY_LINESTRIP,
            D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST,D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP,
            D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST};
        const bool expand=a==2 || a==6;
        u32 drawCount=count;
        std::vector<u32> sequence;
        if(expand) sequence.resize(count);
        const auto view=s.view();
        // Decompression can enqueue uploads or flush the current list. Resolve
        // all sampled textures before reserving any draw-local GPU addresses.
        for(u32 i=0;i<p.textureCount;++i) if(p.sampled[i]) {
            const auto id=s.units.at(p.sampler[i]).texture2D;
            if(id && id!=view.texture) {
                auto& texture=s.textures.at(id);
                s.materialize(texture);
            }
            // GLES2 texture name zero has no complete image in this game.
            // Use an explicit opaque-black texel, outside the guest ID pool.
            if(!id && !s.default2D.storage) {
                auto& tex=s.default2D;
                tex.w=tex.h=tex.levels=1;
                tex.opaque=true;tex.target=0xde1;
                auto layout=s.color->GetDesc();
                layout.Width=layout.Height=1;layout.Flags=D3D12_RESOURCE_FLAG_NONE;
                D3D12_HEAP_PROPERTIES heap{};
                heap.Type=D3D12_HEAP_TYPE_DEFAULT;
                checked(s.device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&layout,
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,nullptr,IID_PPV_ARGS(&tex.storage)),"default sampler");
                s.upload(tex,0,0,1,1,Buffer{0,0,0,255},4);
                std::cout<<"D3D12 GLES default sampler RGBA=0,0,0,1\n";
            }
        }
        s.begin(p.textureCount);
        if(auto& scene=s.motion.capture;scene && !scene->invalid &&
           (view.texture || scene->draws.size()>=1024 || scene->pages.size()>=4)) {
            s.flushDeferred();
            scene->invalid=true;
            s.begin(p.textureCount);
        }
        // Immediate menus and 25 Hz gameplay do not use motion packets.
        // Switch to the 2D painter before allocating any draw-local handles.
        if(!view.texture && s.spatialAA() && !s.filterDone && (!s.motion.capture || !s.motion.capture->deferred)) {
            const bool ui=p.spriteTransform>=0 && !s.depthState.DepthEnable;
            if(!ui) s.geometry=true;
            else if(s.geometry) {
                s.displayPass();
                ++s.aaUi;
                s.filterDone=true;
                s.begin(p.textureCount);
            }
        }
        auto& batch=s.batch();
        auto& textureHeap=batch.descriptors;
        const auto firstDescriptor=batch.entries;
        batch.entries+=p.textureCount;
        const auto descriptorStride=s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        State::SamplerKey samplers{};
        D3D12_GPU_DESCRIPTOR_HANDLE samplerTable{};
        if(p.textureCount) {
            s.ensureDescriptors();
            auto handle=textureHeap->GetCPUDescriptorHandleForHeapStart();
            handle.ptr+=SIZE_T(firstDescriptor)*descriptorStride;
            auto wrap=[](u32 mode) {
                if(mode==0x2901) return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
                if(mode==0x812f) return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
                if(mode==0x8370) return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
                throw Unsupported("texture wrap");
            };
            for(u32 i=0;i<p.textureCount;++i) {
                // Optimized-out bindings can leave gaps in the descriptor range.
                const auto first=std::ranges::find(p.sampled,true)-p.sampled.begin();
                const auto unit=p.sampler[p.sampled[i]?i:first];
                auto id=s.units.at(unit).texture2D;
                require(!id || id!=view.texture,"texture feedback loop");
                auto& texture=id?s.textures.at(id):s.default2D;
                require(texture.storage && texture.target==0xde1,"sampler needs texture2D");
                D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
                srv.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
                srv.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;
                srv.Texture2D.MipLevels=texture.levels;
                srv.Shader4ComponentMapping=texture.opaque?
                    D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(0,1,2,D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1):
                    D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                s.hold(texture.storage.Get());
                s.device->CreateShaderResourceView(texture.storage.Get(),&srv,handle);
                handle.ptr+=descriptorStride;
                const auto min=texture.minFilter;
                auto filter=((min&1)<<4)|((texture.magFilter&1)<<2)|(min==0x2702 || min==0x2703);
                const u32 maxLod=min>=0x2700?texture.levels-1:0;
                if(s.settings.anisotropy>1 && maxLod && (min&1)) filter=D3D12_FILTER_ANISOTROPIC;
                samplers[i]=filter|(u32(wrap(texture.wrapS))<<8)|(u32(wrap(texture.wrapT))<<16)|(maxLod<<24);
                if(Perf::verbose) std::cout<<format("SAMPLER slot={} unit={} id={} {}x{}\n",i,unit,id,texture.w,texture.h);
            }
            samplerTable=s.samplerTable(samplers,p.textureCount);
            s.hold(s.samplerHeap.Get());
        }
        const auto& blend=s.blend;
        const auto& z=s.depthState;
        const bool depth=view.depth && z.DepthEnable;
        const auto primitive=a==0?D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT:
            a<=3?D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE:D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        // Disabled blend factors and depth writes/tests cannot affect this draw.
        // Keep the color mask, attachment format and winding in every key.
        glsl::Program::Key stateKey={u8(primitive),u8(blend.BlendEnable),
            u8(blend.BlendEnable?blend.SrcBlend:D3D12_BLEND_ONE),
            u8(blend.BlendEnable?blend.DestBlend:D3D12_BLEND_ZERO),
            u8(blend.BlendEnable?blend.SrcBlendAlpha:D3D12_BLEND_ONE),
            u8(blend.BlendEnable?blend.DestBlendAlpha:D3D12_BLEND_ZERO),blend.RenderTargetWriteMask,
            u8(s.cullEnabled?s.cullMode:D3D12_CULL_MODE_NONE),u8(s.ccw!=bool(view.texture)),
            u8(view.format),u8(depth),u8(depth?z.DepthWriteMask:D3D12_DEPTH_WRITE_MASK_ZERO),
            u8(depth?z.DepthFunc:D3D12_COMPARISON_FUNC_LESS),u8(view.stencil && z.StencilEnable)};
        std::vector<D3D12_VERTEX_BUFFER_VIEW> vertices;
        // Client-side GLES arrays are live guest addresses, not offsets in the
        // most recently bound VBO. Snapshot exactly the indexed range at draw time.
        auto upload=[&](Bytes bytes) {return s.stage(bytes);};
        auto bufferAddress=[&](State::BufferObject& buffer) {return s.bufferAddress(buffer);};
        D3D12_INDEX_BUFFER_VIEW indices{};
        u64 vertexCount=indexed?0:u64(b)+count;
        if(indexed) {
            const u64 offset=cpu.arg(3);
            const u32 type=u32(cpu.arg(2)),element=type==0x1403?2:type==0x1405?4:0;
            if(!element) throw Unsupported(format("GLES index type={:#x}",type));
            const u32 length=count*element;
            indices.Format=element==2?DXGI_FORMAT_R16_UINT:DXGI_FORMAT_R32_UINT;
            indices.SizeInBytes=length;
            Buffer clientIndices;
            Bytes dataBytes;
            State::BufferObject::IndexRange* cached=nullptr;
            if(!s.indexBuffer) {
                clientIndices=cpu.bytes(offset,length);
                dataBytes=clientIndices;
                indices.BufferLocation=upload(dataBytes);
            } else {
                auto& ib=s.buffers.at(s.indexBuffer);
                require(offset%element==0 && offset<=ib.size && length<=ib.size-offset,"element array bounds");
                indices.BufferLocation=bufferAddress(ib)+offset;
                dataBytes=Bytes(ib.shadow).subspan(offset,length);
                if(s.pool.enabled && !expand) cached=&ib.indices;
            }
            if(cached && cached->offset==offset && cached->length==length && cached->type==type) {
                vertexCount=cached->vertices;
                ++s.pool.indexHits;
            } else {
                for(u32 i=0;i<count;++i) {
                    u32 index=0;
                    std::memcpy(&index,dataBytes.data()+i*element,element);
                    if(expand) sequence[i]=index;
                    vertexCount=std::max(vertexCount,u64(index)+1);
                }
                if(cached) *cached={offset,vertexCount,length,type};
            }
        }
        require(vertexCount<=1000000,"guest vertex limit");
        if(expand) {
            // D3D has neither line loops nor triangle fans. Preserve first
            // and the exact GLES index order, including winding.
            if(!indexed) for(u32 i=0;i<count;++i) sequence[i]=b+i;
            if(a==2) sequence.push_back(sequence.front());
            else {
                std::vector<u32> fan;
                fan.reserve((count-2)*3);
                for(u32 i=2;i<count;++i) fan.insert(fan.end(),{sequence[0],sequence[i-1],sequence[i]});
                sequence.swap(fan);
            }
            drawCount=u32(sequence.size());
            auto bytes=drawCount*4;
            indices={upload({reinterpret_cast<const u8*>(sequence.data()),bytes}),bytes,DXGI_FORMAT_R32_UINT};
        }
        vertices.reserve(vertex.attributes.size());
        auto attribute=[&](const string& key) {
            auto index=p.locations.at(key);
            auto& input=s.inputs.at(index);
            if(!s.attributes.at(index)) {
                // Disabled array: a zero stride broadcasts the current value
                // even on indexed draws. The old VBO may already be deleted.
                auto& source=s.generic.at(index);
                const auto& v=source.current;
                auto address=upload({reinterpret_cast<const u8*>(v.data()),sizeof(v)});
                stateKey[14+vertices.size()]=u8(DXGI_FORMAT_R32G32B32A32_FLOAT);
                vertices.push_back({address,UINT(sizeof(v)),0});
                if(!source.logged || (key=="inColors" && !source.colorLogged)) {
                    std::cout<<format("GLES constant {} slot={} prior_buffer={} value={},{},{},{}\n",
                                      key,index,input.buffer,v[0],v[1],v[2],v[3]);
                    source.logged=true;
                    if(key=="inColors") source.colorLogged=true;
                }
                return;
            }
            require(input.size>=1 && input.size<=4,"vertex components");
            const auto lane=input.type==0x1400 || input.type==0x1401?1u:
                            input.type==0x1402 || input.type==0x1403?2u:
                            input.type==0x1406 || input.type==0x140c?4u:0u;
            if(!lane) throw Unsupported(format("GLES vertex format {} type={:#x}",key,input.type));
            const auto width=lane*input.size;
            const auto stride=input.stride?input.stride:width;
            require(stride<=2048,"vertex stride");
            const u64 length=stride*(vertexCount-1)+width;
            constexpr DXGI_FORMAT floats[]={DXGI_FORMAT_R32_FLOAT,DXGI_FORMAT_R32G32_FLOAT,
                DXGI_FORMAT_R32G32B32_FLOAT,DXGI_FORMAT_R32G32B32A32_FLOAT};
            constexpr DXGI_FORMAT normalized[][4]={
                {DXGI_FORMAT_R8_SNORM,DXGI_FORMAT_R8G8_SNORM,DXGI_FORMAT_UNKNOWN,DXGI_FORMAT_R8G8B8A8_SNORM},
                {DXGI_FORMAT_R8_UNORM,DXGI_FORMAT_R8G8_UNORM,DXGI_FORMAT_UNKNOWN,DXGI_FORMAT_R8G8B8A8_UNORM},
                {DXGI_FORMAT_R16_SNORM,DXGI_FORMAT_R16G16_SNORM,DXGI_FORMAT_UNKNOWN,DXGI_FORMAT_R16G16B16A16_SNORM},
                {DXGI_FORMAT_R16_UNORM,DXGI_FORMAT_R16G16_UNORM,DXGI_FORMAT_UNKNOWN,DXGI_FORMAT_R16G16B16A16_UNORM}
            };
            DXGI_FORMAT formatId=DXGI_FORMAT_UNKNOWN;
            if(input.type==0x1406) formatId=floats[input.size-1];
            else if(lane<=2 && input.normalized) formatId=normalized[input.type-0x1400][input.size-1];
            D3D12_GPU_VIRTUAL_ADDRESS address=0;
            Buffer raw;
            if(input.buffer) {
                auto& buffer=s.buffers.at(input.buffer);
                require(input.offset<=buffer.size && length<=buffer.size-input.offset,"vertex range");
                if(formatId==DXGI_FORMAT_UNKNOWN) {
                    require(length<=16ull<<20,"converted vertex bytes");
                    raw.assign(buffer.shadow.data()+input.offset,buffer.shadow.data()+input.offset+length);
                } else address=bufferAddress(buffer)+input.offset;
            } else {
                require(length<=16ull<<20,"client vertex bytes");
                raw=cpu.bytes(input.offset,length);
                if(formatId!=DXGI_FORMAT_UNKNOWN) address=upload(raw);
            }
            UINT sizeBytes=UINT(length),pitch=stride;
            if(formatId==DXGI_FORMAT_UNKNOWN) {
                // Three-component shorts, non-normalized integer attributes and
                // GL_FIXED have no equivalent float-converting D3D input format.
                std::vector<float> converted(vertexCount*input.size);
                for(u64 j=0;j<vertexCount;++j) for(u32 k=0;k<input.size;++k) {
                    const auto* src=raw.data()+j*stride+k*lane;
                    auto read=[&]<class T>() {
                        T n{};
                        std::memcpy(&n,src,sizeof(n));
                        if(!input.normalized) return float(n);
                        return std::max(-1.f,float(n)/float((std::numeric_limits<T>::max)()));
                    };
                    auto& out=converted[j*input.size+k];
                    switch(input.type) {
                    case 0x1400:out=read.template operator()<std::int8_t>();break;
                    case 0x1401:out=read.template operator()<u8>();break;
                    case 0x1402:out=read.template operator()<std::int16_t>();break;
                    case 0x1403:out=read.template operator()<u16>();break;
                    case 0x140c:{
                        std::int32_t n{};
                        std::memcpy(&n,src,4);
                        out=float(n)/65536.f;break;
                    }
                    default:throw Unsupported("packed vertex component");
                    }
                }
                formatId=floats[input.size-1];
                pitch=4*input.size;sizeBytes=UINT(pitch*vertexCount);
                address=upload({reinterpret_cast<const u8*>(converted.data()),sizeBytes});
            }
            stateKey[14+vertices.size()]=u8(formatId);
            vertices.push_back({address,sizeBytes,pitch});
        };
        for(const auto& [key,_]:vertex.attributes) attribute(key);
        auto found=p.pipelines.find(stateKey);
        if(found==p.pipelines.end()) {
            auto built=s.jobs.resolve(p,vertex,stateKey);
            if(p.pipelines.size()>=64) p.pipelines.erase(p.pipelines.begin());
            found=p.pipelines.emplace(stateKey,std::move(built)).first;
            ++s.pipelineBuilds;
            if(a<4 || a==6) std::cout<<format("TOPOLOGY mode={} count={} indexed={} target={}\n",a,count,indexed,s.framebuffer);
        }
        auto pipeline=found->second;
        ComPtr<ID3D12PipelineState> hdrPipeline;
        if(!view.texture && s.motion.capture && s.motion.capture->deferred && s.settings.enhancedShading) {
            auto hdrKey=stateKey;
            hdrKey[6]|=0x80;
            auto foundHdr=p.pipelines.find(hdrKey);
            if(foundHdr==p.pipelines.end()) {
                auto built=s.jobs.resolve(p,vertex,hdrKey);
                if(p.pipelines.size()>=64) p.pipelines.erase(p.pipelines.begin());
                foundHdr=p.pipelines.emplace(hdrKey,std::move(built)).first;
                ++s.pipelineBuilds;
            }
            hdrPipeline=foundHdr->second;
            s.hold(hdrPipeline.Get());
        }
        auto* root=s.jobs.root(p.textureCount);
        auto& list=s.commands;
        s.hold(root);
        s.hold(pipeline.Get());
        list->SetPipelineState(pipeline.Get());
        s.transition(view,true);
        list->SetGraphicsRootSignature(root);
        // In an FBO the first texture row corresponds to GL y=0. The default
        // target is displayed with row zero at the top of the Windows image.
        bool immediatePerspective=false;
        if(!view.texture && s.settings.enhancedShading && p.spriteTransform<0 && !s.depthState.DepthEnable) {
            auto matrix=p.ids.find("inWorldViewProjMatrix");
            if(matrix==p.ids.end()) matrix=p.ids.find("inViewProjMatrix");
            if(matrix!=p.ids.end()) {
                const auto& u=p.uniforms.at(matrix->second);
                if(u.vo>=0 && u.field.width()==16 && size_t(u.vo)+64<=p.vertex.size()) {
                    float m[16]{};
                    std::memcpy(m,p.vertex.data()+u.vo,64);
                    immediatePerspective=std::abs(m[3])+std::abs(m[7])+std::abs(m[11])>1e-7f;
                }
            }
        }
        const bool immediateEnhance=!view.texture && s.settings.enhancedShading && p.spriteTransform<0 && (s.depthState.DepthEnable || immediatePerspective);
        const float targetArgs[4]={view.texture?-1.0f:1.0f,immediateEnhance?1.0f:0.0f,0.0f,1.0f};
        list->SetGraphicsRoot32BitConstants(2,4,targetArgs,0);
        const auto vsAddress=upload(p.vertex),psAddress=upload(p.pixel);
        list->SetGraphicsRootConstantBufferView(0,vsAddress);
        list->SetGraphicsRootConstantBufferView(1,psAddress);
        if(p.textureCount) {
            ID3D12DescriptorHeap* heaps[]={textureHeap.Get(),s.samplerHeap.Get()};
            list->SetDescriptorHeaps(2,heaps);
            auto table=textureHeap->GetGPUDescriptorHandleForHeapStart();
            table.ptr+=UINT64(firstDescriptor)*descriptorStride;
            list->SetGraphicsRootDescriptorTable(3,table);
            list->SetGraphicsRootDescriptorTable(4,samplerTable);
        }
        list->OMSetRenderTargets(1,&view.rtv,FALSE,view.dsv.ptr?&view.dsv:nullptr);
        auto viewport=s.viewport;
        if(view.texture) viewport.TopLeftY=float(s.logicalHeight)-viewport.TopLeftY-viewport.Height;
        else if(s.height!=s.logicalHeight) {
            const auto scale=s.scale();
            viewport.Width*=scale;viewport.Height*=scale;
            viewport.TopLeftX*=scale;viewport.TopLeftY*=scale;
        }
        list->RSSetViewports(1,&viewport);
        const auto bounds=s.clip(view);
        list->RSSetScissorRects(1,&bounds);
        list->IASetPrimitiveTopology(topology[a]);
        list->IASetVertexBuffers(0,UINT(vertices.size()),vertices.data());
        if(s.motion.capture) {
#include "motion_record.inl"
        }
        // A captured world draw will execute from the frozen bindings
        // below at XeSS input resolution. Avoid also rasterizing it at 4K.
        if(!s.motion.capture || !s.motion.capture->deferred) {
            if(indexed || expand) {
                list->IASetIndexBuffer(&indices);
                list->DrawIndexedInstanced(drawCount,1,0,0,0);
            } else list->DrawInstanced(count,1,b,0);
        }
        s.transition(view,false);
        ++s.draws;
        if(!s.framebuffer) {
            ++s.directDraws;
            if(p.character) ++s.characterDraws;
            if(viewport.Width==s.width && viewport.Height==s.height &&
               viewport.TopLeftX==0 && viewport.TopLeftY==0) {
                ++s.fullDraws;
                if(p.character) ++s.fullCharacters;
            }
        }
        if(Perf::verbose) std::cout<<format("DRAW D3D12 id={} program={} count={} indexed={} viewport={}x{}\n",
                          s.draws,s.program,count,indexed,s.viewport.Width,s.viewport.Height);
        return 0;
    }
    return std::nullopt;
}

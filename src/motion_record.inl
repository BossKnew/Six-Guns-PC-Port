// Snapshot the bindings used by this draw, after resolving client arrays,
// converted formats and disabled attributes. Never dereference guest memory
// when replaying the packet. Unsupported offscreen passes use normal drawing.
auto& scene=*s.motion.capture;
if(!scene.invalid) {
    batch.sampled=true;
    auto& d=scene.draws.emplace_back();
    d.root=root;d.pipeline=pipeline.Get();d.hdrPipeline=hdrPipeline.Get();
    d.vs=vsAddress;d.ps=psAddress;
    if(p.textureCount) {
        d.heap=textureHeap.Get();
        d.samplers=s.samplerHeap.Get();d.samplerTable=samplerTable;
        d.table=d.heap->GetGPUDescriptorHandleForHeapStart();
        d.table.ptr+=UINT64(firstDescriptor)*descriptorStride;
    }
    d.viewport=viewport;d.bounds=bounds;d.topology=topology[a];
    d.vb=vertices;
    if(indexed || expand) d.ib=indices;
    d.count=drawCount;d.first=indexed || expand?0:b;
    d.character=p.character;
    d.depthTest=depth;
    d.writesDepth=depth && z.DepthWriteMask==D3D12_DEPTH_WRITE_MASK_ALL;
    auto position=vertex.attributes.find("inPos");
    auto matrix=p.ids.find("inWorldViewProjMatrix");
    if(matrix==p.ids.end()) matrix=p.ids.find("inViewProjMatrix");
    if(matrix!=p.ids.end() && position!=vertex.attributes.end()) {
        const auto& u=p.uniforms.at(matrix->second);
        const auto& input=s.inputs.at(p.locations.at("inPos"));
        if(s.attributes.at(p.locations.at("inPos")) && u.vo>=0 && u.field.width()==16 &&
           size_t(u.vo)+64<=p.vertex.size()) {
            std::memcpy(d.transform.data(),p.vertex.data()+u.vo,64);
            const auto& m=d.transform;
            // Orthographic HUD, text and menu quads stay pixel-exact.
            if(std::abs(m[3])+std::abs(m[7])+std::abs(m[11])>1e-7f) {
                d.matrix=u.vo;
                d.lightPos=p.lightPosOffset;
                d.cameraPos=p.cameraPosOffset;
                if(input.type==0x1406 && (input.size==3 || input.size==4)) d.positionSize=u8(input.size);
                d.constants=p.vertex;
                d.position=int(std::distance(vertex.attributes.begin(),position));
                const auto& stream=vertices.at(d.position);
                const u32 tex=p.textureCount?s.units.at(p.sampler[0]).texture2D:0;
                d.shape={s.program,tex,input.buffer,s.indexBuffer,drawCount,stream.StrideInBytes,
                         input.buffer?input.offset:0,indexed && s.indexBuffer?cpu.arg(3):0};
                // CPU-skinned meshes expose float3/4 positions. Retain just the
                // positions, even when the other channels are interleaved.
                if((!input.buffer || p.character) && (input.size==3 || input.size==4) && input.type==0x1406 &&
                   stream.StrideInBytes>=input.size*4 && vertexCount && scene.vertices+vertexCount<=250000) {
                    d.components=input.size;
                    const auto stride=stream.StrideInBytes;
                    const size_t bytes=(vertexCount-1)*stride+4*d.components;
                    Buffer client;
                    const u8* data=nullptr;
                    if(input.buffer) data=s.buffers.at(input.buffer).shadow.data()+input.offset;
                    else {client=cpu.bytes(input.offset,bytes);data=client.data();}
                    d.points.resize(d.components*vertexCount);
                    scene.vertices+=vertexCount;
                    for(size_t i=0;i<vertexCount;++i)
                        std::memcpy(&d.points[i*d.components],data+i*stride,4*d.components);
                }
                if(s.motion.trace && s.motion.poses==4) std::cout<<format(
                    "MESH program={} character={} vb={} offset={:x} size={} type={:x} stride={} ib={} indices={} points={} m={},{},{},{}\n",
                    s.program,p.character,input.buffer,input.offset,input.size,input.type,stream.StrideInBytes,
                    s.indexBuffer,drawCount,d.components?d.points.size()/d.components:0,m[12],m[13],m[14],m[15]);
            }
        }
    }
}

// Called after all captured uploads have been submitted. Retain the draw
// descriptors in every batch including a possible split during an HUD replay.
bool Graphics::State::renderTemporal() {
    auto& t=temporal;
    auto& scene=*motion.latest;
    const auto& old=motion.past?*motion.past:scene;
    const float alpha=motion.past && settings.fps==60?motion.alpha:1.f;
    const bool upscale=xe.sr && xe.canSR;
    const size_t world=scene.worldEnd();
    if(!world || scene.clears.empty() || scene.clears.front().before ||
       !scene.clears.front().rgb || !scene.clears.front().z || scene.clears.front().depth!=0) {
        t.reset();
        return false;
    }
    const auto last=t.last.lock();
    const bool same=last && last==motion.latest;
    const auto now=xe::Runtime::Clock::now();
    const auto dt=std::chrono::duration<float,std::milli>(now-t.time).count();
    bool reset=!last || (!same && last!=motion.past) || dt>120;
    const auto previousCamera=xe.constants;
    auto& constants=xe.constants;
    constants={};
    t.current.resize(world);
    size_t matched=0;
    const auto cameraIndex=xe::cameraDraw(scene);
    for(size_t i=0;i<world;++i) {
        const auto& d=scene.draws[i];
        if(d.matrix<0) continue;
        auto& pose=t.current[i];
        pose.sample(d,old,alpha);
        if(same || d.match>=0) ++matched;
    }
    // Only stable, world-space camera data may drive FG. A cut, lost mesh
    // correspondence or pause discards history instead of producing a smear.
    if(cameraIndex>=world || !xe::camera(t.current[cameraIndex].matrix,constants)) {
        t.reset();
        return false;
    }
    if(!matched || (!reset && xe::cut(previousCamera,constants))) reset=true;
    const auto input=upscale?xe.input:xess_2d_t{width,height};
    const bool hdr=settings.enhancedShading;
    const bool enh=worldEnhancement();
    if(!t.scene) {
        try {t.create(device.Get(),width,height,input,upscale,hdr,enh);}
        catch(const std::runtime_error& error) {
            // Nothing has been recorded against the optional resources yet.
            // Replay this same pose on the ordinary native target.
            std::cout<<format("XESS surfaces unavailable, using native resolution: {}\n",error.what());
            t.release();
            xe.canSR=xe.canFG=false;
            return false;
        }
    }
    if(reset) t.phase=0;
    const float ratio=float(width)/input.x;
    const unsigned period=unsigned(std::ceil(8.f*ratio*ratio));
    const auto phase=1+t.phase++%period;
    const float jx=upscale?xe::halton(phase,2):0.f;
    const float jy=upscale?xe::halton(phase,3):0.f;
    constants.frameRenderTime=reset?1000.f/settings.fps:dt;
    constants.resetHistory=reset;
    constants.jitterOffsetX=jx;constants.jitterOffsetY=jy;
    constants.motionVectorScaleX=constants.motionVectorScaleY=1;
    auto barrier=[&](ID3D12Resource* image,D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER b{};
        b.Transition={image,0,from,to};
        commands->ResourceBarrier(1,&b);
    };
    auto resume=[&]{begin();batch().replay=motion.latest;};
    auto upload=[&](Bytes bytes){return stage(bytes);};
    const motion::Region area{0,world,float(input.x)/width,float(input.y)/height,jx,jy,hdr,
                              {1.f,hdr?1.f:0.f,hdr?1.f:0.f,1.f}};
    resume();
    barrier(t.scene.Get(),t.read,t.render);
    barrier(t.depth.Get(),t.read,t.write);
    barrier(t.velocity.Get(),t.read,t.render);
    // Apply temporal jitter once through the reduced viewport. The motion
    // stream also carries an SMAA flag, which must not add a second offset.
    motion.skinned+=motion::encode(scene,old,alpha,commands.Get(),t.target,t.z,resume,upload,area);
    const float black[4]{};
    commands->ClearRenderTargetView(t.vectors,black,0,nullptr);
    commands->OMSetRenderTargets(1,&t.vectors,FALSE,&t.z);
    commands->SetGraphicsRootSignature(t.root.Get());
    auto positions=[&](const motion::Draw& d,const xe::Pose& pose) {
        if(pose.points.empty()) return d.vb[d.position];
        const auto bytes=UINT(pose.points.size()*sizeof(float));
        return D3D12_VERTEX_BUFFER_VIEW{stage({reinterpret_cast<const u8*>(pose.points.data()),bytes}),bytes,
                                        d.positionSize*4u};
    };
    for(size_t i=0;!reset && i<world;++i) {
        const auto& d=scene.draws[i];
        const size_t match=same?i:size_t(d.match);
        if(!d.writesDepth || d.positionSize<3 || match>=t.past.size() ||
           (d.topology!=D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
            d.topology!=D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP)) continue;
        const auto& prior=t.past[match];
        const auto& current=t.current[i];
        if(prior.points.size()!=current.points.size()) continue;
        const auto view=area.viewport(d);
        const auto box=area.rect(d.bounds);
        const float pixels[]={view.Width*.5f,-view.Height*.5f};
        const D3D12_VERTEX_BUFFER_VIEW vb[]={positions(d,current),positions(d,prior)};
        commands->SetPipelineState(t.pipeline[d.positionSize-3].Get());
        commands->SetGraphicsRoot32BitConstants(0,16,current.matrix.data(),0);
        commands->SetGraphicsRoot32BitConstants(0,16,prior.matrix.data(),16);
        commands->SetGraphicsRoot32BitConstants(0,2,pixels,32);
        commands->RSSetViewports(1,&view);commands->RSSetScissorRects(1,&box);
        commands->IASetPrimitiveTopology(d.topology);
        commands->IASetVertexBuffers(0,2,vb);
        if(d.ib.BufferLocation) {
            commands->IASetIndexBuffer(&d.ib);
            commands->DrawIndexedInstanced(d.count,1,0,0,0);
        } else commands->DrawInstanced(d.count,1,d.first,0);
        ++t.movingDraws;
    }
    commands->OMSetRenderTargets(0,nullptr,FALSE,nullptr);
    barrier(t.velocity.Get(),t.render,t.read);
    barrier(t.depth.Get(),t.write,t.read);
    barrier(t.scene.Get(),t.render,t.read);
    if(enh) {
        const auto lightDir=enh::extractViewLightDir(scene,old,alpha,constants);
        auto* enhDst=upscale?t.sceneLdr.Get():color.Get();
        const auto enhDstState=upscale?t.read:t.render;
        enhancePass(t.scene.Get(),t.read,t.depth.Get(),t.read,enhDst,enhDstState,
                    input.x,input.y,&constants,lightDir,hdr,hdr,settings.enhancedShadows);
    }
    if(upscale) {
        barrier(t.resolved.Get(),t.read,t.uav);
        xess_d3d12_execute_params_t args{};
        args.inputWidth=input.x;args.inputHeight=input.y;
        args.pColorTexture=(enh?t.sceneLdr:t.scene).Get();args.pVelocityTexture=t.velocity.Get();
        args.pDepthTexture=t.depth.Get();args.pOutputTexture=t.resolved.Get();
        args.jitterOffsetX=jx;args.jitterOffsetY=jy;
        args.resetHistory=reset;args.exposureScale=1;
        const auto status=xe.xessD3D12Execute(xe.sr,commands.Get(),&args);
        barrier(t.resolved.Get(),t.uav,t.read);
        if(!xe.ok(status,"execute SR")) {
            xe.canSR=false;
            t.reset();
            return false;
        }
        ++xe.executed;
    }
    constexpr auto source=D3D12_RESOURCE_STATE_COPY_SOURCE;
    constexpr auto dest=D3D12_RESOURCE_STATE_COPY_DEST;
    if(upscale || !enh) {
        auto* worldImage=upscale?t.resolved.Get():t.scene.Get();
        barrier(worldImage,t.read,source);
        barrier(color.Get(),t.render,dest);
        commands->CopyResource(color.Get(),worldImage);
        barrier(color.Get(),dest,t.render);
        barrier(worldImage,source,t.read);
    }
    if(!upscale) {
        // FG also works at native resolution with either existing AA mode.
        // Give the proxy a copy of the filtered image before the UI draws.
        displayPass();
        barrier(color.Get(),t.render,source);
        barrier(t.resolved.Get(),t.read,dest);
        commands->CopyResource(t.resolved.Get(),color.Get());
        barrier(t.resolved.Get(),dest,t.read);
        barrier(color.Get(),source,t.render);
    }
    if(world<scene.draws.size()) {
        motion::encode(scene,old,alpha,commands.Get(),rtv->GetCPUDescriptorHandleForHeapStart(),
                       dsv->GetCPUDescriptorHandleForHeapStart(),resume,upload,
                       {world,SIZE_MAX,1,1,0,0,false,{1.f,0.f,0.f,1.f}});
    }
    t.time=now;t.last=motion.latest;
    t.past.swap(t.current);
    t.drawn=t.ready=true;
    if(++t.frames==1 || t.frames%300==0) std::cout<<format(
        "XESS world={} HUD={} frames={} vectors={} input={}x{} reset={} dt_ms={:.2f}\n",
        world,scene.draws.size()-world,t.frames,t.movingDraws,input.x,input.y,reset,constants.frameRenderTime);
    return true;
}

void Graphics::State::releaseChain() {
    if(!swapChain) return;
    // Order a fence after the final Present, then drop every proxy reference
    // before destroying its context. DXGI allows just one flip chain per HWND.
    begin();submit(true);
    for(auto& buffer:back) buffer.Reset();
    swapChain.Reset();
    xe.destroyFG();
    chainFlags=0;
}

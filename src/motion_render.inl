// A display sample is a new, depth-tested pass over real geometry. Game
// callbacks, save writes, damage and quest timers never run in this pass.
bool Graphics::startScene(bool eligible,u32 tick,u32 ageMs,bool newPose,bool cinematic) {
    auto& m=gpu->motion;
    if(m.cinematic!=cinematic) {
        m.reset();gpu->temporal.reset();m.cinematic=cinematic;
    }
    const bool active=eligible && m.enabled && (gpu->settings.fps!=25 || gpu->temporalActive() || gpu->worldEnhancement());
    gpu->xe.start(active && gpu->settings.fps==60);
    if(!active) {
        m.past.reset();m.latest.reset();m.capture.reset();m.display.primed=false;
        gpu->temporal.reset();
        if(m.enabled && gpu->worldEnhancement()) {
            m.capture=std::make_shared<motion::Scene>();
            m.capture->tick=tick;
            m.capture->deferred=true;
            m.capture->singleFrame=true;
        } else {
            m.pool.clear();
        }
        return false;
    }
    m.alpha=gpu->settings.fps==25?1.f:m.display.sample(tick,ageMs,m.past!=nullptr);
    if(gpu->settings.fps==60 && m.latest && m.latest->tick==tick && !newPose) {
        const auto& clears=m.latest->clears;
        gpu->deferClear=m.past && !clears.empty() && !clears.front().before &&
                        clears.front().rgb && clears.front().z;
        if(gpu->deferClear && !gpu->temporalActive() && m.latest->nativeEnd) {
            const bool hdr=gpu->settings.enhancedShading;
            D3D12_CPU_DESCRIPTOR_HANDLE targetRtv=gpu->rtv->GetCPUDescriptorHandleForHeapStart();
            if(hdr) {
                gpu->begin();
                gpu->ensureEnhanceTargets(gpu->width,gpu->height);
                targetRtv=gpu->enhance.hdrRtv;
            }
            gpu->frames.post(m,gpu->device.Get(),targetRtv,
                             gpu->dsv->GetCPUDescriptorHandleForHeapStart(),
                             hdr,{1.f,hdr?1.f:0.f,hdr?1.f:0.f,1.f});
        }
        return m.past!=nullptr;
    }
    m.capture=std::make_shared<motion::Scene>();
    m.capture->tick=tick;
    // Defer native AA and enhancement poses as well so we can split the exact
    // HUD suffix once, without rasterizing a second, already filtered world.
    m.capture->deferred=gpu->temporalActive() || gpu->spatialAA() || gpu->worldEnhancement();
    return false;
}

void Graphics::finishScene(bool skipped) {
    auto& s=*gpu;
    auto& m=s.motion;
    s.xe.startRender();
    s.deferClear=false;
    if(skipped) {
        s.pendingClear.reset();
        s.replayScene(true);
        return;
    }
    s.frames.discard(); // The guest unexpectedly drew instead of skipping.
    if(!m.capture) return;
    if(m.capture->singleFrame) {
        if(m.capture->invalid || m.capture->draws.empty()) {
            m.capture.reset();return;
        }
        s.submit(false);
        auto scene=std::move(m.capture);
        if(scene->pages.empty()) return;
        if(s.spatialAA() || s.worldEnhancement()) {
            const auto end=scene->worldEnd();
            if(end<scene->draws.size()) scene->nativeEnd=end;
        }
        m.latest=std::move(scene);
        s.replayScene(false);
        m.latest.reset();
        return;
    }
    if(m.capture->invalid || m.capture->draws.empty()) {
        ++m.dropped;m.reset();return;
    }
    // Pin all addresses, including the upload arena and descriptor table,
    // before recording into the next batch.
    s.submit(false);
    auto scene=std::move(m.capture);
    if(scene->pages.empty()) {++m.dropped;m.reset();return;}
    if(s.spatialAA() || s.worldEnhancement()) {
        const auto end=scene->worldEnd();
        if(end<scene->draws.size()) scene->nativeEnd=end;
    }
    ++m.poses;
    size_t pairs=0;
    if(m.latest && scene->tick-m.latest->tick==1 && !xe::cameraCut(*m.latest,*scene))
        pairs=scene->pair(*m.latest,m.trace);
    m.paired+=pairs;
    // If this tick arrived early, the requested time is still between the
    // two existing snapshots. Never do this across a cut or a missed tick.
    const bool outgoing=pairs && m.past && s.settings.fps==60 && m.display.offset<0;
    if(outgoing) s.replayScene(false);
    m.past=std::move(m.latest);
    m.latest=std::move(scene);
    if(!pairs) {
        m.past.reset();
        s.temporal.reset();
    }
    if(!outgoing && (m.past || m.latest->deferred)) s.replayScene(false);
}

Graphics::XeStats Graphics::xeStats() const {
    const auto& x=gpu->xe;
    return {x.executed,x.requested,x.generated,x.sr?x.input.x:gpu->width,x.sr?x.input.y:gpu->height,
            x.canSR,x.canFG};
}

u64 Graphics::motionFrames() const {return gpu->motion.frames;}

// If a guest frame turns out to need an offscreen pass or exceeds the
// capture limits, materialize its prefix before resuming immediate draws.
void Graphics::State::flushDeferred() {
    auto& capture=motion.capture;
    if(!capture || !capture->deferred) return;
    capture->deferred=false;
    if(capture->draws.empty()) return;
    // Do not let a later full-frame filter blur an already drawn HUD if
    // the game needs an intermediate readback or offscreen attachment.
    const bool enh=worldEnhancement();
    const bool hdr=settings.enhancedShading;
    const size_t worldLimit=std::min(capture->worldEnd(),capture->draws.size());
    if(spatialAA() || enh) {
        geometry=true;
        filterDone=worldLimit<capture->draws.size();
    }
    const std::array<float,4> worldTarget{1.f,hdr?1.f:0.f,hdr?1.f:0.f,1.f};
    const std::array<float,4> hudTarget{1.f,0.f,0.f,1.f};
    if(enh && worldLimit && worldLimit<capture->draws.size()) {
        auto worldRtv=rtv->GetCPUDescriptorHandleForHeapStart();
        if(hdr) {
            begin();
            ensureEnhanceTargets(width,height);
            worldRtv=enhance.hdrRtv;
        }
        motion::encode(*capture,*capture,1,commands.Get(),
            worldRtv,dsv->GetCPUDescriptorHandleForHeapStart(),
            [&]{begin();batch().replay=capture;},[&](Bytes bytes){return stage(bytes);},
            {0,worldLimit,1,1,0,0,hdr,worldTarget});
        xefg_swapchain_frame_constant_data_t cam{};
        std::array<float,3> lightDir{0.35f,0.72f,0.60f};
        const float aspect=height?float(width)/float(height):0.f;
        const bool hasCam=enh::extractCamera(*capture,*capture,1.f,worldLimit,aspect,
            cam,lightDir,&enhance.lastCam,enhance.lastLightDir,enhance.hasLastCam);
        if(hasCam) {
            enhance.lastCam=cam;enhance.lastLightDir=lightDir;enhance.hasLastCam=true;
        }
        auto* srcCol=hdr?enhance.hdrColor.Get():color.Get();
        enhancePass(srcCol,D3D12_RESOURCE_STATE_RENDER_TARGET,
                    depth.Get(),D3D12_RESOURCE_STATE_DEPTH_WRITE,
                    color.Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,
                    width,height,hasCam?&cam:nullptr,lightDir,hdr,hdr,settings.enhancedShadows);
        if(spatialAA()) {
            displayPass();
            ++aaUi;
        }
        motion::encode(*capture,*capture,1,commands.Get(),
            rtv->GetCPUDescriptorHandleForHeapStart(),dsv->GetCPUDescriptorHandleForHeapStart(),
            [&]{begin();batch().replay=capture;},[&](Bytes bytes){return stage(bytes);},
            {worldLimit,SIZE_MAX,1,1,0,0,false,hudTarget});
    } else {
        const std::array<float,4> flushTarget{1.f,hdr && worldLimit?1.f:0.f,0.f,1.f};
        motion::encode(*capture,*capture,1,commands.Get(),
            rtv->GetCPUDescriptorHandleForHeapStart(),dsv->GetCPUDescriptorHandleForHeapStart(),
            [&]{begin();batch().replay=capture;},[&](Bytes bytes){return stage(bytes);},
            {0,SIZE_MAX,1,1,0,0,false,flushTarget});
    }
}

void Graphics::State::replayScene(bool count) {
    const auto& scene=*motion.latest;
    motion.sampleTick=scene.tick;
    if(!motion.past) motion.alpha=1.f;
    // Unexpected uploads during the guest update must precede this pass.
    if(frames.pending && recording) submit(false);
    begin();
    auto& b=batch();
    b.replay=motion.latest;
    const bool enh=worldEnhancement();
    const bool hdr=settings.enhancedShading;
    const size_t worldLimit=std::min(scene.nativeEnd,scene.draws.size());
    const std::array<float,4> worldTarget{1.f,hdr?1.f:0.f,hdr?1.f:0.f,1.f};
    const std::array<float,4> hudTarget{1.f,0.f,0.f,1.f};
    if(!scene.singleFrame && temporalActive() && renderTemporal()) {
        // World, motion, enhancement, temporal resolve and HUD have all been recorded.
    } else if((!motion.past || settings.fps==25) && !scene.deferred) {
        return;
    } else if(frames.pending && frames.take(b.pass)) {
        b.prepend=true;
        motion.skinned+=frames.skinned;
    } else if(worldLimit) {
        auto worldRtv=rtv->GetCPUDescriptorHandleForHeapStart();
        if(hdr) {
            ensureEnhanceTargets(width,height);
            worldRtv=enhance.hdrRtv;
        }
        motion.skinned+=motion::encode(scene,motion.past?*motion.past:scene,motion.past?motion.alpha:1.f,commands.Get(),
            worldRtv,dsv->GetCPUDescriptorHandleForHeapStart(),
            [&]{begin();batch().replay=motion.latest;},[&](Bytes bytes){return stage(bytes);},
            {0,scene.nativeEnd,1,1,0,0,hdr,worldTarget});
    }
    if(!temporal.drawn && enh && worldLimit) {
        filterDone=true;
        const auto& old=motion.past?*motion.past:scene;
        const float alpha=motion.past && settings.fps==60?motion.alpha:1.f;
        xefg_swapchain_frame_constant_data_t cam{};
        std::array<float,3> lightDir{0.35f,0.72f,0.60f};
        const float aspect=height?float(width)/float(height):0.f;
        const bool hasCam=enh::extractCamera(scene,old,alpha,worldLimit,aspect,
            cam,lightDir,&enhance.lastCam,enhance.lastLightDir,enhance.hasLastCam);
        if(hasCam) {
            enhance.lastCam=cam;enhance.lastLightDir=lightDir;enhance.hasLastCam=true;
        }
        auto* srcCol=hdr?enhance.hdrColor.Get():color.Get();
        enhancePass(srcCol,D3D12_RESOURCE_STATE_RENDER_TARGET,
                    depth.Get(),D3D12_RESOURCE_STATE_DEPTH_WRITE,
                    color.Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,
                    width,height,hasCam?&cam:nullptr,lightDir,hdr,hdr,settings.enhancedShadows);
    }
    if(!temporal.drawn && (spatialAA() || enh)) {
        filterDone=true;
        if(spatialAA() && worldLimit) displayPass();
        if(worldLimit<scene.draws.size()) {
            // The prefix may be a worker's prepended list. Preserve the
            // exact ordering of text, clipping quads and overlapping panels.
            if(spatialAA() && worldLimit) ++aaUi;
            motion::encode(scene,scene,1,commands.Get(),rtv->GetCPUDescriptorHandleForHeapStart(),
                dsv->GetCPUDescriptorHandleForHeapStart(),[&]{begin();batch().replay=motion.latest;},
                [&](Bytes bytes){return stage(bytes);},{worldLimit,SIZE_MAX,1,1,0,0,false,hudTarget});
        }
    }
    if(count) {
        draws+=u32(scene.draws.size());directDraws+=u32(scene.draws.size());
        for(const auto& d:scene.draws) {
            if(d.character) ++characterDraws;
            if(d.viewport.Width==width && d.viewport.Height==height) {
                ++fullDraws;
                if(d.character) ++fullCharacters;
            }
        }
    }
    if(!scene.singleFrame) ++motion.frames;
}

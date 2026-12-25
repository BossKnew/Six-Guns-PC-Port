// A display sample is a new, depth-tested pass over real geometry. Game
// callbacks, save writes, damage and quest timers never run in this pass.
bool Graphics::startScene(bool eligible,u32 tick,u32 ageMs,bool newPose,bool cinematic) {
    auto& m=gpu->motion;
    if(m.cinematic!=cinematic) {
        m.reset();gpu->temporal.reset();m.cinematic=cinematic;
    }
    const bool active=eligible && m.enabled && (gpu->settings.fps!=25 || gpu->temporalActive());
    gpu->xe.start(active && gpu->settings.fps==60);
    if(!active) {m.reset();gpu->temporal.reset();return false;}
    m.alpha=gpu->settings.fps==25?1.f:m.display.sample(tick,ageMs,m.past!=nullptr);
    if(gpu->settings.fps==60 && m.latest && m.latest->tick==tick && !newPose) {
        const auto& clears=m.latest->clears;
        gpu->deferClear=m.past && !clears.empty() && !clears.front().before &&
                        clears.front().rgb && clears.front().z;
        if(gpu->deferClear && !gpu->temporalActive())
            gpu->frames.post(m,gpu->device.Get(),gpu->rtv->GetCPUDescriptorHandleForHeapStart(),
                             gpu->dsv->GetCPUDescriptorHandleForHeapStart());
        return m.past!=nullptr;
    }
    m.capture=std::make_shared<motion::Scene>();
    m.capture->tick=tick;
    // Defer native AA poses as well so we can split the exact HUD suffix
    // once, without rasterizing a second, already filtered world.
    m.capture->deferred=gpu->temporalActive() || gpu->spatialAA();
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
    if(m.capture->invalid || m.capture->draws.empty()) {
        ++m.dropped;m.reset();return;
    }
    // Pin all addresses, including the upload arena and descriptor table,
    // before recording into the next batch.
    s.submit(false);
    auto scene=std::move(m.capture);
    if(scene->pages.empty()) {++m.dropped;m.reset();return;}
    if(s.spatialAA()) {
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
    if(spatialAA()) {
        geometry=true;
        filterDone=capture->worldEnd()<capture->draws.size();
    }
    motion::encode(*capture,*capture,1,commands.Get(),
        rtv->GetCPUDescriptorHandleForHeapStart(),dsv->GetCPUDescriptorHandleForHeapStart(),
        [&]{begin();batch().replay=capture;},[&](Bytes bytes){return stage(bytes);});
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
    if(temporalActive() && renderTemporal()) {
        // World, motion, temporal resolve and HUD have all been recorded.
    } else if((!motion.past || settings.fps==25) && !scene.deferred) {
        return;
    } else if(frames.pending && frames.take(b.pass)) {
        b.prepend=true;
        motion.skinned+=frames.skinned;
    } else {
        motion.skinned+=motion::encode(scene,motion.past?*motion.past:scene,motion.past?motion.alpha:1.f,commands.Get(),
            rtv->GetCPUDescriptorHandleForHeapStart(),dsv->GetCPUDescriptorHandleForHeapStart(),
            [&]{begin();batch().replay=motion.latest;},[&](Bytes bytes){return stage(bytes);},{0,scene.nativeEnd});
    }
    if(!temporal.drawn && spatialAA()) {
        filterDone=true;
        if(scene.nativeEnd) displayPass(GraphicsMenu{},true);
        if(scene.nativeEnd<scene.draws.size()) {
            // The prefix may be a worker's prepended list. Preserve the
            // exact ordering of text, clipping quads and overlapping panels.
            ++aaUi;
            motion::encode(scene,scene,1,commands.Get(),rtv->GetCPUDescriptorHandleForHeapStart(),
                dsv->GetCPUDescriptorHandleForHeapStart(),[&]{begin();batch().replay=motion.latest;},
                [&](Bytes bytes){return stage(bytes);},{scene.nativeEnd});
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
    ++motion.frames;
}

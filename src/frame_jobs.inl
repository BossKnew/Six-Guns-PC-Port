// Use the same draw encoder for foreground and concurrent replays. Workers
// only read completed poses, never the guest's mutable draw or shader tables.
namespace motion {
// A subrange lets the temporal path render the world at SDK input size,
// resolve, then execute the original orthographic draws at display size.
struct Region {
    size_t first=0,end=SIZE_MAX;
    float x=1,y=1,jx=0,jy=0;
    bool hdr=false;
    std::array<float,4> target{1.f,0.f,0.f,1.f};
    D3D12_VIEWPORT viewport(const Draw& d) const {
        auto v=d.viewport;
        v.Width*=x;v.Height*=y;v.TopLeftX*=x;v.TopLeftY*=y;
        if(d.matrix>=0) {v.TopLeftX+=jx;v.TopLeftY+=jy;}
        return v;
    }
    D3D12_RECT rect(D3D12_RECT r) const {
        if(x==1 && y==1) return r;
        return {std::lround(r.left*x),std::lround(r.top*y),std::lround(r.right*x),std::lround(r.bottom*y)};
    }
};
template<class Begin,class Stage>
u64 encode(const Scene& scene,const Scene& old,float alpha,ID3D12GraphicsCommandList* commands,
           D3D12_CPU_DESCRIPTOR_HANDLE target,D3D12_CPU_DESCRIPTOR_HANDLE depthTarget,Begin begin,Stage stage,Region region={}) {
    u64 skinned=0;
    size_t clearIndex=0;
    Buffer constants;
    std::vector<float> blended;
    while(clearIndex<scene.clears.size() && scene.clears[clearIndex].before<region.first) ++clearIndex;
    for(size_t i=region.first;i<region.end && i<=scene.draws.size();++i) {
        begin();
        while(clearIndex<scene.clears.size() && scene.clears[clearIndex].before==i) {
            const auto& c=scene.clears[clearIndex++];
            const auto box=region.rect(c.box);
            if(c.rgb) {
                auto clearCol=c.color;
                if(region.hdr) {
                    for(int ch=0;ch<3;++ch) {
                        const float v=std::max(clearCol[ch],0.f);
                        clearCol[ch]=v<=0.04045f?v/12.92f:std::pow((v+0.055f)/1.055f,2.4f);
                    }
                }
                commands->ClearRenderTargetView(target,clearCol.data(),1,&box);
            }
            if(c.z) commands->ClearDepthStencilView(depthTarget,D3D12_CLEAR_FLAG_DEPTH,c.depth,0,1,&box);
        }
        if(i==scene.draws.size()) break;
        auto& d=scene.draws[i];
        u64 vs=d.vs;
        auto position=d.position>=0?d.vb[d.position]:D3D12_VERTEX_BUFFER_VIEW{};
        if(d.match>=0 && alpha<1) {
            const auto& from=old.draws[d.match];
            motion::Matrix matrix;
            motion::lerp(matrix.data(),from.transform.data(),d.transform.data(),16,alpha);
            constants=d.constants;
            std::memcpy(constants.data()+d.matrix,matrix.data(),64);
            vs=stage(constants);
            if(!d.points.empty() && d.components==from.components && d.points.size()==from.points.size()) {
                blended.resize(d.points.size());
                motion::lerp(blended.data(),from.points.data(),d.points.data(),d.points.size(),alpha);
                position.SizeInBytes=UINT(blended.size()*sizeof(float));
                position.StrideInBytes=d.components*4;
                position.BufferLocation=stage({reinterpret_cast<const u8*>(blended.data()),position.SizeInBytes});
                ++skinned;
            }
        }
        commands->SetPipelineState((region.hdr && d.hdrPipeline)?d.hdrPipeline:d.pipeline);
        commands->SetGraphicsRootSignature(d.root);
        commands->SetGraphicsRoot32BitConstants(2,4,region.target.data(),0);
        commands->SetGraphicsRootConstantBufferView(0,vs);
        commands->SetGraphicsRootConstantBufferView(1,d.ps);
        if(d.heap) {
            ID3D12DescriptorHeap* heaps[]={d.heap,d.samplers};
            commands->SetDescriptorHeaps(2,heaps);
            commands->SetGraphicsRootDescriptorTable(3,d.table);
            commands->SetGraphicsRootDescriptorTable(4,d.samplerTable);
        }
        commands->OMSetRenderTargets(1,&target,FALSE,&depthTarget);
        auto viewport=region.viewport(d);
        commands->RSSetViewports(1,&viewport);
        auto bounds=region.rect(d.bounds);
        commands->RSSetScissorRects(1,&bounds);
        commands->IASetPrimitiveTopology(d.topology);
        commands->IASetVertexBuffers(0,UINT(d.vb.size()),d.vb.data());
        if(d.position>=0 && position.BufferLocation!=d.vb[d.position].BufferLocation)
            commands->IASetVertexBuffers(UINT(d.position),1,&position);
        if(d.ib.BufferLocation) {
            commands->IASetIndexBuffer(&d.ib);
            commands->DrawIndexedInstanced(d.count,1,0,0,0);
        } else commands->DrawInstanced(d.count,1,d.first,0);
    }
    return skinned;
}

// One spare list rotates through the fenced batches. The recording thread
// never resets an allocator still referenced by the GPU.
struct Pass {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Resource> upload;
    u64 capacity{};

    u64 record(ID3D12Device* device,const Scene& scene,const Scene& old,float alpha,
               D3D12_CPU_DESCRIPTOR_HANDLE color,D3D12_CPU_DESCRIPTOR_HANDLE depth,
               bool hdr,std::array<float,4> target) {
        constexpr auto type=D3D12_COMMAND_LIST_TYPE_DIRECT;
        if(!allocator) {
            checked(device->CreateCommandAllocator(type,IID_PPV_ARGS(&allocator)),"replay allocator");
            checked(device->CreateCommandList(0,type,allocator.Get(),nullptr,IID_PPV_ARGS(&list)),"replay list");
        } else {
            checked(allocator->Reset(),"reset replay allocator");
            checked(list->Reset(allocator.Get(),nullptr),"reset replay list");
        }
        const auto bytes=alpha<1?scene.blendBytes:0;
        if(bytes>capacity) {
            D3D12_RESOURCE_DESC d{};
            d.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
            d.Width=up(bytes,256<<10);d.Height=1;d.DepthOrArraySize=1;d.MipLevels=1;d.SampleDesc.Count=1;
            d.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_UPLOAD;
            checked(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&d,D3D12_RESOURCE_STATE_GENERIC_READ,
                    nullptr,IID_PPV_ARGS(&upload)),"replay upload");
            capacity=d.Width;
        }
        D3D12_RANGE none{0,0};
        void* mapped=nullptr;
        if(bytes) checked(upload->Map(0,&none,&mapped),"map replay");
        const auto base=bytes?upload->GetGPUVirtualAddress():0;
        u64 offset=0;
        auto stage=[&](Bytes data) {
            const auto start=offset;
            offset+=up(data.size(),256);
            require(mapped && offset<=bytes,"invalid replay allocation");
            std::memcpy(static_cast<u8*>(mapped)+start,data.data(),data.size());
            return base+start;
        };
        // When spatial AA is enabled the foreground list finishes the HUD
        // after filtering. All interpolated poses remain in the prefix.
        const auto count=encode(scene,old,alpha,list.Get(),color,depth,[]{},stage,{0,scene.nativeEnd,1,1,0,0,hdr,target});
        if(bytes) upload->Unmap(0,nullptr);
        require(offset==bytes,"unmatched replay allocation");
        checked(list->Close(),"close replay");
        return count;
    }
};

class FrameJobs {
    PTP_WORK work{};
    Pass spare;
    std::shared_ptr<const Scene> latest,past;
    ID3D12Device* device{};
    D3D12_CPU_DESCRIPTOR_HANDLE color{},depth{};
    float alpha{};
    bool hdr{};
    std::array<float,4> target{1.f,0.f,0.f,1.f};
    bool failed{};
    Perf::Clock::time_point started,finished;
    u64 jobs{},draws{},workerNs{},overlapNs{},waitNs{},discarded{},errors{};
    static void CALLBACK execute(PTP_CALLBACK_INSTANCE,void* context,PTP_WORK) noexcept {
        auto& self=*static_cast<FrameJobs*>(context);
        self.started=Perf::Clock::now();
        try {
            self.skinned=self.spare.record(self.device,*self.latest,*self.past,self.alpha,self.color,self.depth,self.hdr,self.target);
        } catch(...) {self.failed=true;}
        self.finished=Perf::Clock::now();
    }
    void join() {
        const auto before=Perf::Clock::now();
        WaitForThreadpoolWorkCallbacks(work,FALSE);
        const auto blocked=Perf::elapsed(before);
        waitNs+=blocked;Perf::render.replayWait+=blocked;
        auto ns=[](auto duration){return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();};
        workerNs+=ns(finished-started);
        if(started<before) overlapNs+=ns(std::min(before,finished)-started);
        latest.reset();past.reset();pending=false;
    }
public:
    bool pending=false;
    u64 skinned{};
    FrameJobs() {
        if(hostOption("SG_FRAME_JOBS")!="off" && std::thread::hardware_concurrency()>=4)
            work=CreateThreadpoolWork(execute,this,nullptr);
    }
    ~FrameJobs() {
        discard();
        if(work) CloseThreadpoolWork(work);
    }
    void post(const Stream& stream,ID3D12Device* gpu,D3D12_CPU_DESCRIPTOR_HANDLE rtv,D3D12_CPU_DESCRIPTOR_HANDLE dsv,
              bool useHdr=false,std::array<float,4> targetArgs={1.f,0.f,0.f,1.f}) {
        if(!work || failed || Perf::active || stream.latest->blendBytes>(8ull<<20)) return;
        require(!pending,"overlapping replay requests");
        latest=stream.latest;past=stream.past;alpha=stream.alpha;
        device=gpu;color=rtv;depth=dsv;hdr=useHdr;target=targetArgs;
        pending=true;
        SubmitThreadpoolWork(work);
    }
    bool take(Pass& retired) {
        const auto count=latest->draws.size();
        join();
        if(failed) {++errors;spare={};return false;}
        std::swap(retired,spare);
        ++jobs;draws+=count;
        return true;
    }
    void discard() {
        if(pending) {join();++discarded;}
    }
    void report() {
        discard();
        if(jobs || errors || discarded) std::cout<<format(
            "FRAME_JOBS frames={} draws={} worker_ms={:.3f} overlap_ms={:.3f} wait_ms={:.3f} discarded={} errors={}\n",
            jobs,draws,workerNs*1e-6,overlapNs*1e-6,waitNs*1e-6,discarded,errors);
    }
};
} // namespace motion

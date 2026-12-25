// A dedicated AArch64 engine for Musepack. The two engines never share
// mutable guest pages. Only the scheduler publishes inputs and commits
// outputs. The worker cannot access JNI, files, game objects or D3D.
struct Android::Decoder {
    static constexpr u64 state=0x50000000,reader=state+0xb000,frame=reader+0x100,
                         pcm=state+0xc000,stream=state+0x10000+4;
    static constexpr u64 stateSize=0xa590;
    Cpu vm;
    std::unique_ptr<Dsp> synth;
    u64 owner=0,pc=0,dec=0,src=0,info=0,bits=0,dst=0;
    u64 jobs=0,parked=0,other=0,discarded=0,serial=0,bytesRead=0,seven=0,eight=0;
    u64 vmMicros=0;
    Buffer old,encoded,samples,meta,cursor,nextState,result;
    u32 used=0,bitOffset=0,produced=0,consumed=0,version=0;
    std::mutex mutex;
    std::condition_variable signal;
    std::atomic<bool> ready{false};
    bool quit=false,posted=false,verify=false;
    string failure;
    std::thread thread;

    Decoder(Android& host,u64 entry):pc(entry) {
        auto copy=[&](u64 address,u64 size,bool exec=false) {
            vm.map(address,size);
            vm.put(address,host.cpu.bytes(address,size));
            vm.protect(address,size,exec?UC_PROT_READ|UC_PROT_EXEC:UC_PROT_READ);
        };
        copy(0x3088b000,0x96000,true);  // PLT
        copy(0x31342000,0x6000,true);   // bit reader, quantization, frame
        copy(0x313c0000,0x183000);      // immutable coefficients
        copy(0x3194d000,0x56000);       // immutable relocation slots
        copy(0x319bc000,0x3000);        // initialized codec tables
        vm.map(state,0x13000);
        const auto audio=host.kernels.at("native.audio").gate;
        const auto allowed=host.gates;
        vm.onImport=[this,audio,allowed](u64 gate)->u64 {
            const auto a=vm.arg(0),b=vm.arg(1),c=vm.arg(2);
            if(gate==audio) {
                synth->run(vm,a,u32(c));
                synth->output(vm,a,b,u32(c),false);
                return 0;
            }
            const auto& name=allowed.at((gate-Cpu::gates)/8);
            if(name=="memmove" || name=="memcpy") vm.move(a,b,c);
            else if(name=="memset") vm.fill(a,u8(b),c);
            else throw Unsupported("decoder import "+name);
            return a;
        };
        synth=std::make_unique<Dsp>(vm,0x30000000);
        verify=hostOption("SG_NATIVE")=="verify";
        host.cpu.instrumentCore=true;
        vm.peer=&host.cpu.executingOn;
        thread=std::thread([this] {
            for(;;) {
                std::unique_lock guard(mutex);
                signal.wait(guard,[&]{return posted || quit;});
                if(quit) return;
                posted=false;
                guard.unlock();
                auto start=std::chrono::steady_clock::now();
                try {execute();}
                catch(const std::exception& error) {failure=error.what();}
                vmMicros+=std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now()-start).count();
                guard.lock();
                ready.store(true,std::memory_order_release);
                signal.notify_all();
            }
        });
    }
    void close() {
        if(!thread.joinable()) return;
        {std::lock_guard lock(mutex);quit=true;}
        signal.notify_all();
        thread.join();
    }
    ~Decoder() {close();}
    void snapshot(Cpu& cpu,u64 a,u64 b,u64 c) {
        dec=a;src=b;info=c;
        old.resize(stateSize);cpu.get(dec,old);
        version=read<u32>(old,0);
        auto channels=read<u32>(old,12);
        require((version==7 || version==8) && channels>=1 && channels<=2,"codec header");
        cursor.resize(12);cpu.get(src,cursor);
        meta.resize(17);cpu.get(info,meta);
        bits=read<u64>(cursor,0);dst=read<u64>(meta,8);
        require(bits>=4 && read<u32>(cursor,8)<=8 && dst,"codec arguments");
        samples.resize(4608*channels);cpu.get(dst,samples);
        encoded.resize(8196);cpu.get(bits-4,encoded);
        if(version==7) ++seven;else ++eight;
        failure.clear();
    }
    void post(u64 id) {
        ++jobs;owner=id;
        std::lock_guard guard(mutex);
        ready.store(false,std::memory_order_relaxed);
        posted=true;
        signal.notify_one();
    }
    void execute() {
        vm.put(state,old);
        vm.put(reader,cursor);vm.store<u64>(reader,stream);
        vm.put(frame,meta);vm.store<u64>(frame+8,pcm);
        vm.put(pcm,samples);
        vm.put(stream-4,encoded);
        vm.call(pc,{state,reader,frame});
        auto pos=vm.load<u64>(reader);
        require(pos>=stream && pos<stream+8192,"bit reader bounds");
        used=u32(pos-stream);
        bitOffset=vm.load<u32>(reader+8);
        produced=vm.load<u32>(frame);
        consumed=vm.load<u32>(frame+4);
        require(bitOffset<=8 && produced<=1152 && (consumed<=65536 || consumed==UINT32_MAX),"frame layout");
        nextState.resize(stateSize);vm.get(state,nextState);
        result.resize(samples.size());vm.get(pcm,result);
    }
    bool unchanged(Cpu& cpu) const {
        try {
            return cpu.equalsBytes(src,cursor) && cpu.equalsBytes(info,meta) &&
                   cpu.equalsBytes(dec,old) && cpu.equalsBytes(dst,samples) && cpu.equalsBytes(bits-4,encoded);
        } catch(const std::runtime_error&) {
            // A mapping can disappear while the owning thread is parked.
            // Never commit worker output into a stale region.
            return false;
        }
    }
    bool check(Cpu& cpu) const {
        return cpu.load<u64>(src)==bits+used && cpu.load<u32>(src+8)==bitOffset &&
               cpu.load<u32>(info)==produced && cpu.load<u32>(info+4)==consumed &&
               cpu.equalsBytes(dec,nextState) && cpu.equalsBytes(dst,result);
    }
    void commit(Cpu& cpu) const {
        cpu.put(dec,nextState);cpu.put(dst,result);
        cpu.store<u64>(src,bits+used);cpu.store<u32>(src+8,bitOffset);
        cpu.store<u32>(info,produced);cpu.store<u32>(info+4,consumed);
    }
};
bool Android::decoderReady() const {return decoder && decoder->ready.load(std::memory_order_acquire);}
void Android::waitDecoder() {
    require(decoder && decoder->owner,"missing decode job");
    std::unique_lock lock(decoder->mutex);
    decoder->signal.wait_for(lock,std::chrono::milliseconds(1),[&]{return decoderReady();});
}

u64 Android::decodeFrame(Native& k) {
    const auto a=cpu.arg(0),b=cpu.arg(1),c=cpu.arg(2);
    auto original=[&] {return cpu.call(k.original,{a,b,c});};
    if(k.disabled) return original();
    auto fail=[&](string_view why) {
        k.disabled=true;
        std::cout<<format("KERNEL_FALLBACK native.decode calls={} reason={}\n",k.calls,why)<<std::flush;
    };
    if(!decoder) {
        try {decoder=std::make_shared<Decoder>(*this,k.original);}
        catch(const std::exception& error) {fail(error.what());return original();}
    }
    auto& d=*decoder;
    if(d.owner && d.owner!=running) {++d.other;return original();}
    if(!d.owner) {
        ++k.calls;
        try {d.snapshot(cpu,a,b,c);}
        catch(const std::exception& error) {
            if(!d.serial++) std::cout<<"DECODE serial "<<error.what()<<'\n'<<std::flush;
            return original();
        }
        d.post(running);
        if(cpu.canPark()) {++d.parked;return park(Wait::Decode,0);}
        while(!decoderReady()) waitDecoder();
    }
    require(decoderReady() && d.dec==a && d.src==b && d.info==c,"incorrect decoder resume");
    d.owner=0;
    if(!d.failure.empty()) {fail(d.failure);return original();}
    if(!d.unchanged(cpu)) {++d.discarded;return original();}
    d.bytesRead+=d.used;
    k.units+=d.produced;
    if(d.verify || k.checks<48) {
        const auto ret=original();
        if(!d.check(cpu)) fail("differential mismatch");
        else if(++k.checks==48) std::cout<<"KERNEL_VERIFIED native.decode checks=48\n"<<std::flush;
        return ret;
    }
    d.commit(cpu);
    return 0;
}

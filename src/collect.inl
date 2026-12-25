// The owner pauses guest execution. Workers may read immutable mapped pages
// but never touch the owner TLB, octree or guest allocator. Only the owner
// removes contained entries and writes results, in triangle order.
struct ContactBatch {
    struct Row {Triple points;u64 address;u8 flags;};
    static constexpr u8 contained=1,touch=2,contains=4;
    struct Counters {
        u64 batches{},jobs{},other{},tested{},ns{},checked{},cores{},live{},inside{},kept{};
        u64 gathered{},offThread{},verified{},failed{};
        void report() const {
            if(batches) std::cout<<format("CONTACT batches={} jobs={} other_thread={} tested={} check={} cores={} ms={:.2f} live={} inside={} kept={}\n",
                batches,jobs,other,tested,checked,std::popcount(cores),ns*1e-6,live,inside,kept);
            if(batches) std::cout<<format("CONTACT_GATHER parallel={} off_thread={} verified={} invalid={}\n",
                                         gathered,offThread,verified,failed);
        }
    };
    static thread_local Counters count;
    std::vector<u64> src,dst;
    std::vector<Row> rows;
    VectorInfo input{};
    Box box{};
    u32 removed{},covers{};
    bool gather=false;
    static GatherMode mode() {
        static const auto policy=gatherMode("SG_CONTACT_GATHER");
        return policy;
    }
    static bool readTriangle(const Cpu& cpu,u64 address,Triple& out) noexcept {
        std::array<u64,3> ptr{};
        if(address>UINT64_MAX-16 || !cpu.kernelRead(address+16,{reinterpret_cast<u8*>(&ptr),sizeof(ptr)}))
            return false;
        for(size_t j=0;j<3;++j)
            if(!cpu.kernelRead(ptr[j],{reinterpret_cast<u8*>(&out[j]),sizeof(Point)})) return false;
        return true;
    }
    static u8 classify(const Triple& tri,const Box& box) {
        const auto kind=encloses(tri,box,false)?contained:triangleBox(tri,box)?touch:0;
        // The branch after a contained triangle goes to D1B324, not
        // D1B33C. BOTH paths increment w21 and test Contains() for w25.
        return kind?u8(kind|(encloses(tri,box,true)?contains:0)):0;
    }
    bool readInputs(const Cpu& cpu,u64 node,u64 vec) {
        input=arrayInfo(cpu,vec,8);
        if(input.bytes<8*8 || input.bytes>8*250000 || node+0x28==vec ||
           arrayInfo(cpu,node+0x28,8).bytes) return false;
        box=cpu.load<Box>(node+12);
        src.resize(input.bytes/8);
        fetchArray(cpu,input.data,src);
        rows.resize(src.size());
        gather=src.size()>=768 && mode()!=GatherMode::Serial;
        if(gather) return true;
        for(size_t i=0;i<src.size();++i) {
            auto p=src[i];
            if(!p) continue;
            rows[i].address=p;
            rows[i].points=trianglePoints(cpu,p);
        }
        return true;
    }
    bool solve(const Cpu& cpu) {
        const auto t=std::chrono::steady_clock::now();
        const auto owner=std::this_thread::get_id();
        struct Slice {size_t start,stop;bool helper;u32 core;bool failed;u32 read;};
        std::array<Slice,12> tasks{};
        const size_t n=rows.size();
        const size_t parts=std::min(tasks.size(),1+n/384);
        for(size_t k=0;k<parts;++k) tasks[k]={n*k/parts,n*(k+1)/parts};
        auto work=[&](Slice& range) noexcept {
            range.helper=std::this_thread::get_id()!=owner;
            range.core=GetCurrentProcessorNumber();
            for(auto i=range.start;i<range.stop;++i) {
                auto& r=rows[i];
                if(gather && src[i]) {
                    r.address=src[i];
                    if(!readTriangle(cpu,r.address,r.points)) {range.failed=true;return;}
                    ++range.read;
                }
                if(r.address) r.flags=classify(r.points,box);
            }
        };
        if(parts>1) std::for_each(std::execution::par,tasks.begin(),tasks.begin()+parts,work);
        else work(tasks[0]);
        for(size_t k=0;k<parts;++k) if(tasks[k].failed) {++count.failed;return false;}
        if(gather && mode()==GatherMode::Verify) for(const auto& r:rows) if(r.address) {
            const auto ref=trianglePoints(cpu,r.address);
            require(!std::memcmp(&ref,&r.points,sizeof(ref)) && r.flags==classify(ref,box),
                    "parallel collision snapshot mismatch");
            ++count.verified;
        }
        for(size_t k=0;k<parts;++k) {
            count.gathered+=tasks[k].read;
            if(tasks[k].helper) count.offThread+=tasks[k].read;
            count.cores|=1ull<<(tasks[k].core&63);
            count.other+=tasks[k].helper;
        }
        ++count.batches;
        count.jobs+=parts;
        count.tested+=n;
        count.ns+=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-t).count();
        for(size_t i=0;i<n;++i) {
            count.live+=rows[i].address!=0;
            const auto flags=rows[i].flags;
            if(!flags) continue;
            dst.push_back(src[i]);
            if(flags&contained) {src[i]=0;++removed;}
            covers+=!!(flags&contains);
        }
        count.inside+=removed;count.kept+=dst.size();
        return true;
    }
    bool verify(Cpu& cpu,u64 node,bool all) const {
        const auto stride=all?1:std::max<size_t>(1,rows.size()/12);
        for(size_t i=0;i<rows.size();i+=stride) {
            const auto& r=rows[i];
            if(!r.address) continue;
            auto ref=[&](u64 pc){return bool(cpu.call(pc,{r.address,node})&1);};
            auto bits=ref(0x30cf643c)?contained:ref(0x30cf635c)?touch:0;
            if(bits && ref(0x30cf6494)) bits|=contains;
            if(r.flags!=bits) return false;
            ++count.checked;
        }
        return true;
    }
    void commit(Cpu& cpu,u64 node) const {
        if(!dst.empty()) {
            cpu.call(0x30d19858,{node+0x28,dst.size(),0});
            const auto target=arrayInfo(cpu,node+0x28,8);
            require(target.bytes==8*dst.size() && target.data!=input.data,"collision vector resize");
            cpu.put(target.data,raw(dst));
            if(removed) cpu.put(input.data,raw(src));
        }
        cpu.set(UC_ARM64_REG_X21,dst.size());
        cpu.set(UC_ARM64_REG_X25,covers);
    }
};
thread_local ContactBatch::Counters ContactBatch::count{};

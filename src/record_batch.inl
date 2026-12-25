// Assemble the pinned RecordDB output in original iterator order. Work reads
// only mapped guest data while the scheduler is parked. Jobs never allocate
// guest memory, perform stream operations or enter a guest callback.
struct RecordBatch {
    static constexpr size_t limit=8u<<20;
    struct Header {u64 buckets,count,unused[2],table;};
    struct Chunk {
        Buffer data;
        std::vector<u32> ends;
        size_t begin{},end{};
        u32 nodes{};
        bool ok{},other{};
        template<class T> bool get(const Cpu& cpu,u64 at,T& obj) const {
            return at && cpu.kernelRead(at,{reinterpret_cast<u8*>(&obj),sizeof(T)});
        }
        template<class T> void push(T v) {
            auto pos=data.size();
            data.resize(pos+sizeof(T));
            std::memcpy(data.data()+pos,&v,sizeof(T));
            ends.push_back(u32(data.size()));
        }
        bool bytes(const Cpu& cpu,u64 start,u64 n) {
            if(!n) return true;
            if(!start || n>limit || data.size()>limit-n) return false;
            size_t pos=data.size();
            data.resize(pos+size_t(n));
            ends.push_back(u32(data.size()));
            return cpu.kernelRead(start,{data.data()+pos,size_t(n)});
        }
        bool table(const Cpu& cpu,u64 db,u64& head,u32& count) {
            Header h{};
            if(!db || !get(cpu,db+0x200,h) || h.count>65536) return false;
            count=u32(h.count);head=0;
            if(!count) return true;
            return h.table && h.buckets<=1u<<20 && std::has_single_bit(h.buckets) &&
                   get(cpu,h.table+8*h.buckets,head);
        }
        bool row(const Cpu& cpu,u64 node,u32 depth,u32& logical,u64& next) {
            if(depth>=20 || ++nodes>65536 || data.size()>=limit-32) return false;
            std::array<u8,112> r{};
            if(!get(cpu,node,r)) return false;
            next=read<u64>(r,104);
            const u32 name=read<u32>(r,24),type=read<u32>(r,36);
            if(name>65535 || type>5) return false;
            push(std::uint16_t(name));
            if(!bytes(cpu,read<u64>(r,8),name)) return false;
            push(u8(type));
            const auto sizeOffset=data.size();
            push(0u);
            logical=0;
            if(type==1 || type==2) {
                logical=4;
                push(read<u32>(r,40));
            } else if(type==3) {
                const bool indirect=(r[80]&1)!=0;
                const auto len=indirect?read<u64>(r,88):r[80]>>1;
                if(len>65535 || (!indirect && len>22)) return false;
                logical=u32(len)+2;
                push(std::uint16_t(len));
                if(!bytes(cpu,indirect?read<u64>(r,96):node+81,len)) return false;
            } else if(type==4) {
                const auto v=read<u64>(r,48);
                std::array<u64,2> src{};
                if(v && (!get(cpu,v+8,src) || !bytes(cpu,src[0],src[1]))) return false;
                logical=u32(src[1]);
            } else if(type==5) {
                u64 link{};u32 n{};
                if(!table(cpu,read<u64>(r,64),link,n)) return false;
                push(n);
                // The guest GetSize counts logical values, not keys and tags.
                logical=4;
                for(u32 i=0;i<n;++i) {
                    u32 child{};
                    if(link<104 || (link&7) || !row(cpu,link-104,depth+1,child,link)) return false;
                    logical+=child;
                }
                if(link) return false;
            }
            std::memcpy(data.data()+sizeOffset,&logical,4);
            return true;
        }
    };
    bool tracing{},same{},large[2]{};
    u64 stream{},offset{},jobs{},other{},records{},bytes{},runs{},falls{},costNs{},maxNs{};
    u64 memory{},files{},observed{},verified[2]{},originalNs{},originalBytes{};
    std::array<Chunk,8> chunks;
    std::vector<u64> roots;
    Buffer packet;
    std::vector<u32> boundaries;
    bool build(const Cpu& cpu,u64 db) {
        u64 link{};u32 count{};
        if(!chunks[0].table(cpu,db,link,count) || !count) return false;
        roots.clear();
        for(u32 i=0;i<count;++i) {
            if(link<104 || (link&7)) return false;
            roots.push_back(link-104);
            if(!chunks[0].get(cpu,link,link)) return false;
        }
        if(link) return false;
        const auto owner=GetCurrentThreadId();
        const u32 groups=count>=16?std::min(8u,1+count/16):1;
        for(u32 i=0;i<groups;++i) {
            auto& ch=chunks[i];
            ch.data.clear();ch.ends.clear();ch.ok=false;ch.nodes=0;
            ch.begin=size_t(count)*i/groups;ch.end=size_t(count)*(i+1)/groups;
        }
        auto make=[&](Chunk& ch) noexcept {
            ch.other=GetCurrentThreadId()!=owner;
            try {
                for(auto i=ch.begin;i<ch.end;++i) {
                    u64 next{};u32 logical{};
                    if(!ch.row(cpu,roots[i],0,logical,next)) return;
                }
                ch.ok=true;
            } catch(...) { ch.ok=false; }
        };
        if(groups>1) std::for_each(std::execution::par,chunks.begin(),chunks.begin()+groups,make);
        else make(chunks[0]);
        packet.resize(4);std::memcpy(packet.data(),&count,4);
        boundaries.clear();boundaries.push_back(4);
        for(u32 i=0;i<groups;++i) {
            const auto& ch=chunks[i];
            if(!ch.ok || ch.data.size()>limit-packet.size()) return false;
            ++jobs;other+=ch.other;records+=ch.nodes;
            for(auto end:ch.ends) boundaries.push_back(u32(packet.size())+end);
            packet.insert(packet.end(),ch.data.begin(),ch.data.end());
        }
        return true;
    }
    void observe(const Cpu& cpu,u64 p,u32 n) {
        if(!same) return;
        if(n>packet.size()-offset || !cpu.equalsBytes(p,Bytes(packet).subspan(offset,n))) {
            same=false;return;
        }
        ++observed;
        offset+=n;
    }
    void report() const {
        std::cout<<format("RECORD_BATCH runs={} files={} memory={} bytes={} records={} jobs={} other_thread={} slow_path={} checks_file={} checks_mem={} compared={} original_bytes={} reference_ms={:.3f} total_ms={:.3f} max_ms={:.3f}\n",
            runs,files,memory,bytes,records,jobs,other,falls,verified[0],verified[1],observed,originalBytes,originalNs*1e-6,costNs*1e-6,maxNs*1e-6);
    }
};
static thread_local RecordBatch recordBatch;

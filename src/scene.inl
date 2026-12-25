// SceneMgr::Render calls virtual methods between culling queries. Fan out
// only the pure geometry on a snapshot. Recheck every dependency immediately
// before committing an object's distance and status in the original order.
struct SceneBatch {
    using V=std::array<float,3>;
    using Plane=std::array<float,4>;
    struct Camera {
        V eye;
        float factor;
        std::array<Plane,6> planes;
    };
    struct Shape {
        V lo,hi,center;
        float radius,previous;
        u8 status,visible,cutoff,box;
    };
    static_assert(sizeof(Shape)==48 && sizeof(Camera)==112);
    struct Item {Shape shape;float distance;u8 status;};
    Camera camera{};
    std::vector<u64> addresses;
    std::vector<Item> objects;
    u64 scene{},jobs{},other{},hits{},changed{},frames{};
    u64 gathered{},offThread{},verified{},prepareNs{},invalid{};
    static GatherMode mode() {
        static const auto policy=gatherMode("SG_SCENE_GATHER");
        return policy;
    }
    static bool snapshot(Cpu& cpu,u64 mgr,Camera& c) {
        const u64 view=cpu.load<u64>(mgr+0xf0);
        if(!view) return false;
        c.eye=cpu.load<V>(view+0x9c);
        c.factor=cpu.load<float>(mgr+0x114);
        fetch(cpu,view+0x2a0,c.planes);
        return true;
    }
    static float side(const Plane& plane,const V& p) noexcept {
        return std::fma(plane[2],p[2],std::fma(plane[1],p[1],plane[0]*p[0]))+plane[3];
    }
    static void test(const Camera& c,Item& item) noexcept {
        const auto& s=item.shape;
        const float x=c.eye[0]-s.center[0],y=c.eye[1]-s.center[1],z=c.eye[2]-s.center[2];
        const auto sq=std::fma(z,z,std::fma(y,y,x*x));
        // Use SqrtFast's exact single-precision exponent interpolation.
        const auto delta=std::bit_cast<std::int32_t>(std::bit_cast<u32>(sq)-0x3f800000u);
        item.distance=c.factor*std::bit_cast<float>(0x3f800000u+u32(delta>>1));
        item.status=0;
        for(const auto& p:c.planes) {
            const float d=side(p,s.center);
            if(d>s.radius) {item.status=1;return;}
            if(d> -s.radius) item.status=2;
        }
        if(item.status!=2 || !(s.box&1)) return;
        item.status=0;
        for(const auto& p:c.planes) {
            V lower{},upper{};
            for(int i=0;i<3;++i) {
                lower[i]=p[i]>0?s.lo[i]:s.hi[i];
                upper[i]=p[i]>0?s.hi[i]:s.lo[i];
            }
            if(side(p,lower)>0) {item.status=1;return;}
            if(!(side(p,upper)<0)) item.status=2;
        }
    }
    void prepare(Cpu& cpu,u64 mgr,VectorInfo list) {
        scene=0;
        const auto n=list.bytes/8;
        if(!n || n>32768 || !snapshot(cpu,mgr,camera)) return;
        Perf::Timer timer(&prepareNs);
        addresses.resize(n);objects.resize(n);
        fetchArray(cpu,list.data,addresses);
        const bool gather=n>=512 && mode()!=GatherMode::Serial;
        if(!gather) for(size_t i=0;i<n;++i) {
            if(!addresses[i]) return;
            fetch(cpu,addresses[i]+8,objects[i].shape);
        }
        const auto owner=std::this_thread::get_id();
        struct Range {size_t begin,end;bool helper,failed;};
        std::array<Range,8> ranges{};
        const auto parts=std::min<size_t>(ranges.size(),1+n/128);
        for(size_t i=0;i<parts;++i) ranges[i]={i*n/parts,(i+1)*n/parts};
        // Guest execution is parked until the barrier. The worker uses
        // kernelRead (immutable page index, no owner TLB writes) and owns
        // disjoint Items. Never publish a partially populated snapshot.
        auto solve=[&](Range& r) noexcept {
            r.helper=std::this_thread::get_id()!=owner;
            for(size_t i=r.begin;i<r.end;++i) {
                if(gather) {
                    const auto p=addresses[i];
                    auto& shape=objects[i].shape;
                    if(!p || p>UINT64_MAX-8 || !cpu.kernelRead(p+8,{reinterpret_cast<u8*>(&shape),sizeof(shape)})) {
                        r.failed=true;return;
                    }
                }
                if(objects[i].shape.visible&1) test(camera,objects[i]);
            }
        };
        if(parts>1) std::for_each(std::execution::par,ranges.begin(),ranges.begin()+parts,solve);
        else solve(ranges[0]);
        for(const auto& r:ranges) if(r.failed) {++invalid;return;}
        for(const auto& r:ranges) {
            other+=r.helper;
            if(gather && r.helper) offThread+=r.end-r.begin;
        }
        if(gather) {
            gathered+=n;
            if(mode()==GatherMode::Verify) for(size_t i=0;i<n;++i) {
                Item ref{};
                fetch(cpu,addresses[i]+8,ref.shape);
                if(ref.shape.visible&1) test(camera,ref);
                const auto& actual=objects[i];
                if(std::memcmp(&ref.shape,&actual.shape,sizeof(Shape)) ||
                    ((ref.shape.visible&1) && (ref.status!=actual.status ||
                     std::bit_cast<u32>(ref.distance)!=std::bit_cast<u32>(actual.distance))))
                    throw Unsupported("parallel scene comparison failed");
                ++verified;
            }
        }
        ++frames;jobs+=parts;scene=mgr;
    }
    bool result(Cpu& cpu,u64 mgr,u64 ptr,float& distance,u8& status) {
        const auto i=cpu.reg(UC_ARM64_REG_X21);
        if(scene!=mgr || i>=objects.size() || addresses[i]!=ptr) return false;
        const auto& item=objects[i];
        const auto& s=item.shape;
        Camera now;
        if(!(s.visible&1) || !cpu.equalsBytes(ptr+8,{reinterpret_cast<const u8*>(&s),sizeof(s)}) ||
           !snapshot(cpu,mgr,now) || std::memcmp(&now,&camera,sizeof(now)) ||
           !std::isfinite(item.distance) || !std::isfinite(s.radius)) {++changed;return false;}
        distance=item.distance;status=item.status;
        if((s.cutoff&1) && s.radius<=cpu.load<float>(mgr+0xfc) &&
            distance-s.radius>=cpu.load<float>(mgr+0xf8)) status=1;
        ++hits;
        return true;
    }
};
static thread_local SceneBatch sceneBatch;

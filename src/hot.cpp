#include "android.hpp"
#include "typeface.hpp"
#include "mixer.hpp"
#include "performance.hpp"
#include <cmath>
#include <windows.h>
#include <execution>
#include <chrono>
#include <bit>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "math.inc"
#include "arc_host.hpp"
#include "dispatch_math.hpp"

namespace sg {
namespace {
using aot::coeffOffsets;
using aot::matrixProduct;
using aot::synthesis32;
// Each Record shape must earn its own validation quota before the combined
// gate can be called as a leaf from the middle of an ARC continuation.
struct ScalarProbe {
    static constexpr unsigned quota=128;
    u64 checks{},hits{};
    template<class Verify>
    u64 compare(bool scalar,bool ok,u64 result,Verify&& verify,u64 done,unsigned limit) {
        if(!ok || !arc::dispatchEnabled()) return verify(ok,result);
        if(scalar) {
            ++checks;
            return result;
        }
        if(checks<quota && done+1==limit) return result;
        return verify(true,result);
    }
};
static thread_local ScalarProbe scalarSet,scalarErase;
static thread_local bool traceRecords{};
static thread_local std::map<std::array<u64,3>,u64> recordKinds;
static void traceRecord(Cpu& cpu,u64 pointer,bool erase) {
    const auto kind=cpu.load<u32>(pointer+4);
    const auto flags=(cpu.load<u64>(pointer+24)?1u:0u) | (cpu.load<u64>(pointer+40)?2u:0u) |
        (cpu.load<u8>(pointer+48)&1?4u:0u);
    auto& n=recordKinds[{erase?0:arc::originalReturn(cpu.reg(UC_ARM64_REG_LR)),kind,flags}];
    if(++n==4096) std::cout<<format("RECORD_HOT erase={} site={:x} kind={} flags={}\n",
        erase,arc::originalReturn(cpu.reg(UC_ARM64_REG_LR)),kind,flags)<<std::flush;
}

template<class T> static void fetch(const Cpu& cpu,u64 address,T& value) {
    cpu.get(address,{reinterpret_cast<u8*>(&value),sizeof(T)});
}
struct VectorInfo {u64 data,bytes;};
VectorInfo arrayInfo(const Cpu& cpu,u64 object,u64 stride) {
    auto v=cpu.load<VectorInfo>(object+8);
    require(v.bytes<=64ull<<20 && !(v.bytes%stride) && v.data<=~0ull-v.bytes &&
            (!v.bytes || v.data),"invalid native vector");
    return v;
}

// The game compares its interned name IDs in these two lookups. Traverse
// in original order to preserve duplicate and missing-name behavior.
u64 findEntry(Cpu& cpu,u64 fs,u32 start,u64 name) {
    auto begin=cpu.load<u64>(fs+0x60),end=cpu.load<u64>(fs+0x68);
    require(end>=begin && (end-begin)%104==0 && (end-begin)/104<=1000000,"file table layout");
    const u64 size=(end-begin)/104;
    if(start>=size) return fs+0x28;
    auto key=cpu.load<u64>(name);
    std::vector<u32> pending{start};
    for(size_t i=0;i<pending.size();++i) {
        auto p=begin+104ull*pending[i];
        auto children=cpu.load<u64>(p+0x38),limit=cpu.load<u64>(p+0x40);
        require(limit>=children && !((limit-children) & 3) && (limit-children)/4<=size,"directory bounds");
        for(u64 at=children;at<limit;at+=4) {
            auto child=cpu.load<u32>(at);
            require(child<size,"directory index");
            const u64 entry=begin+104ull*child;
            if(cpu.load<u64>(entry+8)==key) return entry;
            if(cpu.load<u64>(entry+0x38)!=cpu.load<u64>(entry+0x40)) {
                require(pending.size()<size,"cyclic directory");
                pending.push_back(child);
            }
        }
    }
    return fs+0x28;
}
u64 findParameter(Cpu& cpu,u64 entity,u64 name) {
    const u64 params=cpu.load<u64>(entity+0x50);
    if(!params) return 0;
    auto v=arrayInfo(cpu,params,32);
    if(!v.bytes) return 0;
    // Guest scripts may mutate names or reuse the array between calls.
    // Keep only the current query and walk in first-match order.
    const AsciiQuery query(cpu,name);
    for(u64 p=v.data;p<v.data+v.bytes;p+=32) {
        const auto key=cpu.load<u64>(cpu.load<u64>(p)+8);
        if(query.matches(key)) return p;
    }
    return 0;
}
u32 findState(Cpu& cpu,u64 self,u64 name) {
    auto v=arrayInfo(cpu,self+8,144);
    require(v.bytes/144<=65535,"state table limit");
    const auto key=cpu.load<u64>(name);
    for(u32 i=0;i<v.bytes/144;++i)
        if(cpu.load<u64>(cpu.load<u64>(v.data+144ull*i))==key) return i;
    return UINT32_MAX;
}

// Identifiers in the game's StringDB use the guest's ASCII toupper.
static u8 upper(u8 c) {return c>='a' && c<='z'?u8(c-32):c;}
u64 stringId(const Cpu& cpu,u64 name) {
    u64 value=0;
    string storage;
    for(u8 c:cpu.textView(name,storage,1<<20)) value=37*value+upper(c);
    return value;
}
u64 findText(const Cpu& cpu,u64 a,u64 b) {
    if(!a || !b) return 0;
    auto needle=cpu.text(b,1<<20);
    if(needle.empty()) return a;
    auto text=cpu.text(a,1<<20);
    auto pos=std::search(text.begin(),text.end(),needle.begin(),needle.end(),
                        [](u8 x,u8 y){return upper(x)==upper(y);});
    return pos==text.end()?0:a+(pos-text.begin());
}

#include "game.inl"
#include "save_batch.inl"
#include "record_batch.inl"
// Scene objects and contact triangles share a policy, but each switch
// is sampled independently. Verification replays the serial reads.
enum class GatherMode {Serial,Parallel,Verify};
static GatherMode gatherMode(const char* name) {
    const auto option=hostOption(name);
    if(option=="serial") return GatherMode::Serial;
    if(option=="verify") return GatherMode::Verify;
    return GatherMode::Parallel;
}
#include "scene.inl"
#include "visibility.inl"
#include "sprite.inl"

using Point=std::array<float,3>;
bool insidePolygon(const Cpu& cpu,u64 shape) {
    auto [start,limit]=cpu.load<std::array<u64,2>>(shape);
    require(limit>=start && limit-start<=12*1000000 && (limit-start)%12==0,"outline layout");
    auto x=std::bit_cast<float>(u32(cpu.reg(UC_ARM64_REG_S0)));
    auto y=std::bit_cast<float>(u32(cpu.reg(UC_ARM64_REG_S1)));
    auto points=cpu.bytes(start,limit-start);
    const auto n=points.size()/12;
    bool odd=false;
    for(size_t i=0;i<n;++i) {
        const auto a=read<Point>(points,i*12);
        const auto b=read<Point>(points,((i+1==n)?0:i+1)*12);
        if(!(std::min(a[0],b[0])<x && std::max(a[0],b[0])>=x)) continue;
        if(!(a[1]>y || b[1]>=y)) continue;
        const float dx=b[0]-a[0];
        if(std::fabs(dx)<1e-6f) return false;
        if(std::fma(x-a[0],(b[1]-a[1])/dx,a[1])>=y) odd=!odd;
    }
    return odd;
}

// Triangle/axis-aligned box separating axes. Preserve the guest's choice of
// endpoints, inclusivity, and FP32 multiply-add order at tangent contacts.
using Triple=std::array<Point,3>;
using Box=std::array<Point,2>;
static Triple trianglePoints(const Cpu& cpu,u64 triangle) {
    const auto ptr=cpu.load<std::array<u64,3>>(triangle+16);
    return {cpu.load<Point>(ptr[0]),cpu.load<Point>(ptr[1]),cpu.load<Point>(ptr[2])};
}
static bool encloses(const Triple& p,const Box& box,bool outer) {
    for(unsigned i=0;i<3;++i) {
        float a=std::min({p[0][i],p[1][i],p[2][i]});
        float b=std::max({p[0][i],p[1][i],p[2][i]});
        if(outer ? a>box[0][i] || b<box[1][i] : a<box[0][i] || b>box[1][i]) return false;
    }
    return true;
}
static bool triangleOverlap(Triple v,const Point& mid,const Point& high) {
    Point r;
    Triple edges;
    for(unsigned k=0;k<3;++k) {
        r[k]=high[k]-mid[k];
        for(auto& point:v) point[k]-=mid[k];
        if(std::min({v[0][k],v[1][k],v[2][k]})>r[k] ||
           std::max({v[0][k],v[1][k],v[2][k]})< -r[k]) return false;
        for(unsigned i=0;i<3;++i) edges[i][k]=v[(i+1)%3][k]-v[i][k];
    }
    const auto separate=[](float a,float b,float radius) {
        return std::min(a,b)>radius || std::max(a,b)< -radius;
    };
    for(unsigned i=0;i<3;++i) {
        const auto [x,y,z]=edges[i];
        auto px=[&](const Point& q){return std::fma(q[1],z,-(q[2]*y));};
        auto py=[&](const Point& q){return std::fma(x,q[2],-(q[0]*z));};
        auto pz=[&](const Point& q){return std::fma(q[0],y,-(q[1]*x));};
        const auto& b=v[i==2?1:2];
        if(separate(px(v[0]),px(b),std::fma(r[2],std::fabs(y),r[1]*std::fabs(z)))) return false;
        if(separate(py(v[0]),py(b),std::fma(r[0],std::fabs(z),r[2]*std::fabs(x)))) return false;
        if(separate(pz(v[i==1?0:1]),pz(v[i==1?1:2]),std::fma(r[0],std::fabs(y),r[1]*std::fabs(x)))) return false;
    }
    Point n,nearPlane,farPlane;
    for(unsigned i=0;i<3;++i) {
        const auto j=(i+1)%3,k=(i+2)%3;
        n[i]=std::fma(edges[0][j],edges[1][k],-(edges[0][k]*edges[1][j]));
        nearPlane[i]=n[i]>0?-r[i]:r[i];
        farPlane[i]=-nearPlane[i];
    }
    auto dot=[&](const Point& q){return std::fma(q[2],n[2],std::fma(q[1],n[1],q[0]*n[0]));};
    const auto offset=dot(v[0]);
    return dot(nearPlane)+offset<=0 && dot(farPlane)+offset>=0;
}

static bool triangleBox(const Triple& p,const Box& box) {
    const auto& [lo,hi]=box;
    Point center,mid;
    double extentSq=0;
    for(size_t i=0;i<3;++i) {
        center[i]=((p[0][i]+p[1][i])+p[2][i])*(1.f/3.f);
        mid[i]=(lo[i]+hi[i])*0.5f;
        const double delta=hi[i]-lo[i];
        extentSq=std::fma(delta,delta,extentSq);
    }
    auto sq=[&](const Point& q) {
        const auto x=q[0]-center[0],y=q[1]-center[1],z=q[2]-center[2];
        return std::fma(z,z,std::fma(y,y,x*x));
    };
    const float r=std::sqrt(std::max({sq(p[0]),sq(p[1]),sq(p[2])}));
    const float b=float(std::sqrt(extentSq))*0.5f;
    if(sq(mid)>=std::fma(std::fma(b,2.f,r),r,b*b)) return false;
    for(auto& v:p) {
        bool inside=true;
        for(size_t i=0;i<3;++i) inside&=v[i]>=lo[i] && v[i]<=hi[i];
        if(inside) return true;
    }
    return triangleOverlap(p,mid,hi);
}

#include "collect.inl"
using Vec=std::array<float,4>;
using Matrix=std::array<float,16>;
struct Skin {
    std::array<std::vector<Vec>,3> out;
    std::vector<u64> bones;
    u64 table{};
    unsigned streams{};
    u64 weighted=0;
    static Vec transform(const Matrix& m,const Vec& v,bool position,bool rigid) {
        Vec result{};
        for(unsigned i=0;i<3;++i) {
            auto n=std::fma(m[4+i],v[1],m[i]*v[0]);
            n=std::fma(m[8+i],v[2],n);
            if(position) n=rigid?n+m[12+i]:std::fma(m[12+i],v[3],n);
            result[i]=n;
        }
        result[3]=position && rigid?1.f:0.f;
        return result;
    }
    void compute(Cpu& cpu,u64 mesh,u32 count) {
        require(count<=1000000,"skin vertex count");
        auto flags=cpu.load<u32>(cpu.load<u64>(mesh+8)+0x14);
        require((flags&6)!=4,"invalid skin attributes");
        streams=(flags&4)?3:(flags&2)?2:1;
        for(unsigned k=0;k<streams;++k) out[k].resize(count);
        auto index=arrayInfo(cpu,mesh+0x80,2);
        if(index.bytes) {
            require(index.bytes<=2ull*count,"rigid index count");
            auto ids=cpu.bytes(index.data,index.bytes);
            auto matrix=cpu.load<Matrix>(cpu.load<u64>(mesh+0x138));
            for(unsigned k=0;k<streams;++k) {
                auto input=arrayInfo(cpu,mesh+0xa0+32*k,12);
                require(input.bytes>=6*index.bytes,"rigid vector extent");
                auto src=cpu.bytes(input.data,index.bytes*6);
                for(u64 i=0;i<index.bytes/2;++i) {
                    const auto dst=read<u16>(ids,2*i);
                    require(dst<count,"rigid vertex outside mesh");
                    Vec v{};
                    std::memcpy(v.data(),src.data()+12*i,12);
                    out[k][dst]=transform(matrix,v,k==0,true);
                }
            }
        }
        auto joints=arrayInfo(cpu,mesh+0x140,8);
        require(joints.bytes<=65536*8,"joint count");
        table=joints.data;
        bones.resize(joints.bytes/8);
        fetchArray(cpu,table,bones);
        auto groups=cpu.load<u64>(mesh+0x120);
        for(size_t j=0;j<bones.size();++j) {
            struct Group {u16 n,stride;u32 reserved;u64 data;};
            const auto g=cpu.load<Group>(groups+16*j);
            if(!g.n) continue;
            const auto matrix=cpu.load<Matrix>(bones[j]);
            const u32 size=16*streams+4;
            require(g.stride>=size && weighted+g.n<=16000000,"joint data extent");
            weighted+=g.n;
            auto data=cpu.bytes(g.data,u64(g.stride)*(g.n-1)+size);
            for(u32 i=0;i<g.n;++i) {
                const auto p=u64(i)*g.stride;
                const auto vertex=read<u32>(data,p+size-4);
                require(vertex<count,"joint vertex outside mesh");
                for(unsigned k=0;k<streams;++k) {
                    const auto v=read<Vec>(data,p+k*16);
                    const auto contribution=transform(matrix,v,k==0,false);
                    for(unsigned l=0;l<3;++l) out[k][vertex][l]+=contribution[l];
                }
            }
        }
        // The original consumes the temporary array of matrix pointers.
        std::fill(bones.begin(),bones.end(),0);
    }
    bool verify(Cpu& cpu,const std::array<u64,3>& dst) {
        if(!cpu.equalsBytes(table,raw(bones))) return false;
        for(unsigned k=0;k<streams;++k)
            if(!cpu.equalsBytes(dst[k],raw(out[k]))) return false;
        return true;
    }
    void commit(Cpu& cpu,const std::array<u64,3>& dst) {
        for(unsigned k=0;k<streams;++k) cpu.put(dst[k],raw(out[k]));
        cpu.put(table,raw(bones));
    }
};
} // namespace

// The two synthesis channels share no history. The worker only sees copied
// float arrays. All Unicorn operations stay on the emulation thread.
struct Android::Dsp {
    struct Channel {
        std::array<float,3264> history{};
        std::array<float,1152> input{};
        std::array<float,1152> output{};
    };
    std::array<Channel,2> channels;
    std::array<float,512> window;
    std::array<float,std::size(coeffOffsets)> coeff;
    std::array<float,2304> interleaved{};
    std::mutex lock;
    std::condition_variable ready;
    u64 stereoBlocks=0;
    bool work=false,quit=false;
    std::thread worker;
    Dsp(Cpu& cpu,u64 base) {
        fetch(cpu,base+0x153b5c0,window);
        for(size_t i=0;i<coeff.size();++i) coeff[i]=cpu.load<float>(base+coeffOffsets[i]);
        worker=std::thread([this] {
            std::unique_lock guard(lock);
            for(;;) {
                ready.wait(guard,[&]{return quit || work;});
                if(quit) return;
                guard.unlock();
                channel(channels[1]);
                guard.lock();
                work=false;
                ready.notify_one();
            }
        });
    }
    ~Dsp() {
        {std::lock_guard guard(lock);quit=true;}
        ready.notify_one();
        worker.join();
    }
    void channel(Channel& ch) const {
        for(unsigned t=0;t<36;++t) {
            auto* v=ch.history.data()+64*(35-t);
            synthesis32(ch.input.data()+t*32,v,coeff.data());
            for(unsigned j=0;j<32;++j) {
                const auto* w=window.data()+16*j;
                float sample=w[0]*v[j];
                for(unsigned i=1;i<16;++i)
                    sample=std::fma(w[i],v[j+128*(i/2)+96*(i%2)],sample);
                ch.output[t*32+j]=sample;
            }
        }
    }
    void run(Cpu& cpu,u64 state,u32 n) {
        require(n==1 || n==2,"unsupported audio channel count");
        for(u32 i=0;i<n;++i) {
            auto& ch=channels[i];
            cpu.get(state+0x1790+0x3300*i,{reinterpret_cast<u8*>(ch.history.data()+2304),0xf00});
            fetch(cpu,state+0x7d90+0x1200*i,ch.input);
        }
        if(n==2) {
            ++stereoBlocks;
            {std::lock_guard guard(lock);work=true;}
            ready.notify_one();
        }
        channel(channels[0]);
        if(n==2) {
            std::unique_lock guard(lock);
            ready.wait(guard,[&]{return !work;});
        }
        for(u32 j=0;j<1152;++j) for(u32 i=0;i<n;++i)
            interleaved[j*n+i]=channels[i].output[j];
    }
    bool output(Cpu& cpu,u64 state,u64 dest,u32 n,bool check) {
        auto apply=[&](u64 p,Bytes b) {
            if(check) return cpu.equalsBytes(p,b);
            cpu.put(p,b);
            return true;
        };
        for(u32 i=0;i<n;++i)
            if(!apply(state+0x1790+0x3300*i,raw(channels[i].history))) return false;
        return apply(dest,raw(interleaved).first(1152*n*sizeof(float)));
    }
};

#include "decoder.inl"

// Match only the already pinned game build. Keep the true entry point for
// differential execution. No APK or code pages are changed.
void Android::bindCalls(u64 pcm) {
    traceRecords=hostOption("SG_DISPATCH_TRACE")=="1";
    recordKinds.clear();
    scalarSet={};
    scalarErase={};
    arc::initialize(cpu);
    std::vector<Cpu::Direct> calls;
    // Local 2.9.9a controller and tutorial only. Each BL is checked against
    // its original target by bindGameImage before enabling the desktop path.
    if(kernels.contains("native.pc.Stick")) {
        auto pcCall=[&](const char* id,u64 site,u64 target,u64 original=0) {
            const auto gate=resolve(id);
            kernels.emplace(id,Native{original?original:target,gate});
            calls.push_back({site,target,gate,true});
        };
        pcCall("native.pc.Tick",0x30a2d030,0x30a2fc74);
        // The two local movement readers use direct calls rather than
        // the imported methods used by the camera. Keep JoystickHW intact.
        pcCall("native.pc.WalkInput",0x30b318dc,0x30b313e4);
        pcCall("native.pc.WalkAxes",0x30b3197c,0x30b31754);
        pcCall("native.pc.WalkExtended",0x30b3198c,0x30b313ec);
        pcCall("native.pc.WalkDirection",0x30b31c18,0x30b313e4);
        // Player::UpdateHorizontalMovement, after scaling the animation
        // delta and before applying external forces and collision response.
        pcCall("native.pc.Stride",0x30a22914,0x308ec700,0x309fb304);
        // Only the right-stick path inside PlayerCtrl::UpdateFreeCamera.
        // Keep scripted rotations, controller transitions and other clamps native.
        pcCall("native.pc.MouseX",0x30a30a88,0x308b0d80,0x309a71dc);
        pcCall("native.pc.MouseY",0x30a30aa8,0x308b0d80,0x309a71dc);
        pcCall("native.pc.MouseRotation",0x30a30b4c,0x308ac900,0x30cee708);
        pcCall("native.pc.CancelCamera",0x30a3afb0,0x308aeca0,0x30cef8a0);
        pcCall("native.pc.WorldCamera",0x30a318b8,0x308aeca0,0x30cef8a0);
        pcCall("native.pc.ExitCamera",0x30a2699c,0x308aeca0,0x30cef8a0);
        pcCall("native.pc.BlendFov",0x30ceef9c,0x3091adc0,0x30cf00c4);
        pcCall("native.pc.Lesson",0x30bc2e0c,0x308c4a40,0x309f8478);
        // Render calls only. Leave GUI layout, availability and action state
        // intact, including the original ammo counter, scope and horse stamina.
        pcCall("native.pc.HudFire",0x30a322a4,0x30a331e0);
        pcCall("native.pc.HudUse",0x30a322ac,0x30a3342c);
        // RenderInteractionButton also paints the fixed roll/cover slot.
        pcCall("native.pc.HudCover",0x30a33510,0x308d7320,0x30b3f714);
        pcCall("native.pc.HudSpin",0x30a32304,0x30a33808);
        pcCall("native.pc.HudAim",0x30a3231c,0x30a33948);
        pcCall("native.pc.HudPause",0x30a324f0,0x30a34fe0);
        pcCall("native.pc.HudRide",0x30a3278c,0x30a33d70);
        pcCall("native.pc.HudPad",0x30a328e0,0x30a340a0);
        pcCall("native.pc.HudHorse",0x30a326dc,0x308d7320,0x30b3f714);
        pcCall("native.pc.HudHorseDown",0x30a32738,0x308d7320,0x30b3f714);
        pcCall("native.pc.HudBoost",0x30a32350,0x308aeb00,0x30c2c940);
        pcCall("native.pc.HudArrows",0x30a3470c,0x308d7320,0x30b3f714);
        pcCall("native.pc.HudVip",0x30a34fb4,0x308d7320,0x30b3f714);
    }
    if(kernels.contains("native.store.open")) {
        // GetTimeLong already returns local wall time offline. Only the VIP
        // calendar, its icon and its countdown may use that fallback.
        const auto gate=resolve("native.store.clock");
        kernels.emplace("native.store.clock",Native{0x309eadf0,gate});
        for(u64 site:{0x30bc5e08,0x30bc6258,0x30c89110,0x30c89158,0x30c8919c})
            calls.push_back({site,0x308a83b0,gate,true});
        calls.push_back({0x30a35d64,0x308a83b0,gate,false});
        // Only the native shop's card builder and release handler use the
        // desktop catalogue. Other callers keep their original behaviour.
        auto shop=[&](const char* id,u64 original,u64 target,std::initializer_list<u64> sites,bool link=true) {
            const auto entry=resolve(id);
            kernels.emplace(id,Native{original,entry});
            for(auto site:sites) calls.push_back({site,target,entry,link});
        };
        shop("native.store.label",0x30b2f4a8,0x308d9040,{0x30b948c8,0x30b94c4c});
        shop("native.store.select",0x30b95c18,0x30b95c18,{0x30b95978,0x30b959cc,0x30b95b0c});
        shop("native.store.refresh",0x30b93ddc,0x30b93ddc,{0x30b959c0,0x30b95b00,0x30b95bb0});
        shop("native.store.buy",0x30b2e034,0x309051a0,{0x30b95bd8});
        shop("native.store.promotion",0x30c89c94,0x30c89c94,{0x30c89f5c},false);
    }
    auto bind=[&](const char* name,u64 pc,bool link) {
        if(auto it=kernels.find(name);it!=kernels.end())
            calls.push_back({pc,it->second.original,it->second.gate,link});
    };
    for(u64 pc:{0x30c6c7b0,0x30c6c7e4,0x30c6c850,0x30c6c8f0,0x30c6c94c,0x30c6d0dc,
                0x30c6d154,0x30c6d174,0x30c6d1b0}) bind("native.bidi",pc,true);
    for(u64 pc:{0x30d01fa0,0x30d02800,0x30d02ccc}) bind("native.glyph",pc,true);
    bind("native.groups",0x30a08db8,false);
    if(arc::dispatchEnabled() && kernels.contains("native.isShown")) {
        // Only the BL inside the actor loop uses the prefix scanner.
        const auto gate=resolve("native.elasticPrefix");
        kernels.emplace("native.elasticPrefix",Native{0x309faba0,gate});
        calls.push_back({0x309f38b4,0x30891ec0,gate,true});
    }
    // ResetInventory uses local branches, so ELF symbol substitution alone
    // cannot intercept these calls. bindGameImage verifies each BL/B.
    if(kernels.contains("native.moduleAt")) {
        auto inventory=[&](u32 site,u32 target,const char* symbol,bool link=true) {
            const auto pc=0x30000000ull+target;
            if(auto h=arc::bind(pc,symbol)) calls.push_back({0x30000000ull+site,pc,h,link});
        };
        inventory(0xb7557c,0xb75dd0,"_ZN18Menu_IGM_Inventory15TouchOnTableTabEi");
        inventory(0xb75dcc,0xb75dd0,"_ZN18Menu_IGM_Inventory15TouchOnTableTabEi",false);
        inventory(0xb78d4c,0xb7cee4,"_ZN18Menu_IGM_Inventory11ResetExtrasEv");
        inventory(0xb78d64,0xb7d9e4,"_ZN18Menu_IGM_Inventory12ResetClothesEv");
        inventory(0xb78d70,0xb7e0a0,"_ZN18Menu_IGM_Inventory12ResetWeaponsEv");
    }
    bind("native.polygon",0x30ace93c,true);
    bind("native.polygon",0x30acf54c,true);
    bind("native.polygon",0x30ad0d74,false);
    bind("native.state",0x30d144f0,true);
    if(kernels.contains("native.retire")) {
        sceneBatch={};
        auto begin=resolve("native.scene"),test=resolve("native.cull");
        const auto visible=resolve("native.visible");
        require(kernels.emplace("native.visible",Native{0x31253024,visible}).second,
                "scene visibility handler already bound");
        calls.push_back({0x31252330,0x308922f0,visible,true});
        kernels.emplace("native.scene",Native{0x3125300c,begin});
        kernels.emplace("native.cull",Native{0x3125277c,test});
        calls.push_back({0x31252314,0x308a4a80,begin,true});
        calls.push_back({0x3125236c,0x3125277c,test,true});
    }
    if(kernels.contains("native.zip")) {
        auto stream=resolve("native.stream");
        kernels.emplace("native.stream",Native{0x309dc948,stream});
        calls.push_back({0x31259480,0x309dc948,stream,true});
        auto copy=resolve("native.copyloop");
        kernels.emplace("native.copyloop",Native{0x309936c0,copy});
        calls.push_back({0x309a130c,0x309936c0,copy,true});
        saves={};
        recordBatch={};
        if(kernels.contains("native.moduleAt")) {
            auto clip=resolve("native.spriteClip");
            kernels.emplace("native.spriteClip",Native{0x30d0450c,clip}).first->second.candidate=true;
            calls.push_back({0x30d04994,0x30d0450c,clip,true});
            calls.push_back({0x30d04220,0x30d0450c,clip,true});
        }
        const auto gate=resolve("native.save");
        kernels.emplace("native.save",Native{0x3128dc7c,gate});
        calls.push_back({0x3128db54,0x3128dc7c,gate,true});
    }
    if(hostOption("SG_CONTACT")!="off" && kernels.contains("native.bounds") && kernels.contains("native.contained") &&
       kernels.contains("native.contains")) {
        auto gate=resolve("native.collect");
        kernels.emplace("native.collect",Native{0x30d1b1dc,gate});
        calls.push_back({0x30d1b29c,0x3090ad30,gate,true});
        ContactBatch::count={};
    }
    if(kernels.contains("native.audio")) {
        auto mono=resolve("native.mono");
        kernels.emplace("native.mono",Native{0x31322208,mono});
        calls.push_back({0x31321998,0x31322208,mono,true});
        auto gate=resolve("native.stereo");
        kernels.emplace("native.stereo",Native{0x313224f0,gate});
        calls.push_back({0x313219c0,0x313224f0,gate,true});
    }
    if(kernels.contains("native.retire") && cpu.load<u32>(0x30a30818)==
       (0x94000000u|(((0x30911470u-0x30a30818u)>>2)&0x03ffffffu))) {
        // Only the camera's primary query. All UI, aim and joystick touch
        // ownership stays with the game's original TouchManager.
        auto gate=resolve("native.viewFeed");
        kernels.emplace("native.viewFeed",Native{0x30911470,gate});
        calls.push_back({0x30a30818,0x30911470,gate,true});
        viewFeed.enabled=true;
    }
    std::cout<<format("AOT linked={} key={} vectors={} logic={}\n",aot::functions,aot::key,
        kernels.contains("native.aotTransform3"),kernels.contains("native.moveRecord"));
    nativeByGate.resize(gates.size());
    for(auto& [id,k]:kernels) {
        const auto slot=(k.gate-Cpu::gates)/8;
        require(slot<gates.size() && gates[slot]==id && !nativeByGate[slot],"ambiguous native gate");
        nativeByGate[slot]=&k;
        if(id.starts_with("native.saveStream") || id=="native.arrayForSave" || id=="native.setArray" || id=="native.decoSave" ||
           id=="native.entitySave" || id=="native.destroyRecord" || id=="native.pointerKey" ||
           (arc::dispatchEnabled() && (id=="native.heapNew" || id=="native.eraseArray" ||
                                        id=="native.pointerErase")))
            arc::allowLeaf(k.gate);
        k.threshold=id=="native.rotateVector"?512:id.starts_with("native.saveStream") || id.starts_with("native.heap") || id=="native.widgetPush"?256:id=="native.fontCode" || id=="native.decoSave"?512:k.arcSlot?128:id=="native.recordBatch"?2:id=="native.cull"?4096:
            id=="native.spriteClip" || id=="native.entitySave" || id=="native.eraseArray" ||
            id=="native.assignText" || id=="native.readKey" || id=="native.arrayForSave" || id=="native.setArray"?256:
            id=="native.spriteBegin" || id=="native.pointerKey" || id=="native.pointerErase" ||
            id=="native.placeRecord" || id=="native.placePointer"?128:
            id.starts_with("native.aot") || id.ends_with("Record") || id=="native.updateNode" ||
            id=="native.isShown" || id=="native.copyKey"?128:
            id=="native.makeBuckets" || id.starts_with("native.drop") || id=="native.mono"?64:
            id=="native.record" || id=="native.recordBucket"?256:
            id=="native.audio" || id=="native.skin"?24:16;
    }
    cpu.bindGameImage(pcm,calls);
}
u64 Android::substitute(string_view key,u64 pc) {
    struct Binding {u32 offset;string_view symbol;const char* id;};
    static constexpr Binding entries[]={
        {0xb3071c,"_ZN8Joystick6UpdateEv","pc.Stick"},
        {0xb30734,"_ZN8Joystick14UpdateMovementEf","pc.Move"},
        {0xb313e4,"_ZNK10JoystickHW11IsConnectedEv","pc.Connected"},
        {0xb31754,"_ZNK10JoystickHW5StateEv","pc.Axes"},
        {0xb107a4,"_ZN15CommonGameState15StartInAppStoreEi","store.open"},
        {0xb10954,"_ZN15CommonGameState15StartInAppStoreEii","store.shortfall"},
        {0xc33878,"_ZN15Menu_MainMenu3D8RenderUIEii","homeRender"},
        {0xb8bef0,"_ZN16Menu_IGM_Options8RenderUIEii","optionsRender"},
        {0xd0f4c4,"_ZN7FontMgr9LoadFontsEN9StringMgr12LanguageEnumEb","loadFonts"},
        {0xda8ae0,"FT_New_Memory_Face","memoryFace"},
        {0x9dd010,"_ZNK5boost9unordered6detail5tableINS1_3mapINSt6__ndk19allocatorINS4_4pairIKN3pig6StringEN5clara6RecordEEEEES8_SB_NS_4hashIS8_EENS4_8equal_toIS8_EEEEE9find_nodeERS9_","record"},
        {0x9dd058,"_ZNK5boost9unordered6detail10table_implINS1_3mapINSt6__ndk19allocatorINS4_4pairIKN3pig6StringEN5clara6RecordEEEEES8_SB_NS_4hashIS8_EENS4_8equal_toIS8_EEEEE14find_node_implIS8_SH_EENS0_15iterator_detail8iteratorINS1_8ptr_nodeISC_EEEEmRKT_RKT0_","recordBucket"},
        {0x9ff694,"_ZNK5clara6Entity8IsHiddenEv","hidden"},
        {0xa43a54,"_ZNK5clara6Entity9IsEnabledEv","enabled"},
        {0x1245ca8,"_ZN3pig6StringD1Ev","releaseString"},
        {0x1245ca8,"_ZN3pig6StringD2Ev","releaseString"},
        {0x125944c,"_ZN3pig6stream10FileStream5WriteEPKvj","fileWrite"},
        {0x125aa0c,"_ZN3pig6stream12MemoryStream5WriteEPKvj","memoryWrite"},
        {0xd09668,"_ZN9StringMgr14GetStringIndexERKN3pig6StringE","label"},
        {0xd027ac,"_ZN4Font12GetCharWidthEi","advance"},
        {0xd029e0,"_ZN4Font15SetCurrentAlphaEi","alpha"},
        {0xb0a15c,"_ZN9GameLevel17RegisterForUpdateEP10GameEntityb","updateList"},
        {0xb0a294,"_ZN9GameLevel17RegisterForRenderEP10GameEntityb","renderList"},
        {0x124b78c,"_ZN3pig5scene5Model16UnloadUnusedDataEi","retire"},
        {0x12615d4,"_ZN3pig5video6Driver13GetDeviceTypeEv","device"},
        {0xd00854,"_ZN7ASprite11PaintAFrameEiiffiii","tile"},
        {0xc6c6f4,"_ZN4bidi13get_char_typeEi","bidi"},
        {0xd021a0,"_ZN4Font7MapCharEi","glyph"},
        {0xb43280,"_ZN9BasicPage6RenderEii","page"},
        {0xa08e48,"_ZN13ActorStateSet15InitEqualStatesEv","groups"},
        {0xcdf1a8,"_ZN5clara9ClaraFile16FindTemplateByIdEj","template"},
        {0xcf65c4,"_ZNK17CollisionTriangle11GetRadiusSqEPN3pig4core9TVector3DIfEE","radius"},
        {0xd0776c,"_ZN9SpriteMgr11getNewScaleENSt6__ndk112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEEi","scale"},
        {0xd079e0,"_ZN9SpriteMgr12getNewOffsetENSt6__ndk112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEEiii","offset"},
        {0xd01380,"_ZN7ASprite12GetFrameRectEiiRiS0_S0_S0_","rect"},
        {0x1256528,"_ZN3pig5scene14SkinnedSubMesh4SkinEPNS_4core9TVector4DIfEES5_S5_j","skin"},
        {0x1251a1c,"_ZN3pig4core8TMatrix4IfE17RowMatrixProductFEPfPKfS5_","matrix"},
        {0x1245fac,"_ZN3pig4core8StringDB9GetStringEPKcRS3_S4_RPiRj","intern"},
        {0x1245e44,"_ZN3pig6StringaSERKS0_","assign"},
        {0x131236c,"_ZN3vox17DecoderMPC8Cursor19ConvertFloatToShortEPsPfi","pcm16"},
        {0x13446f4,"mpc_decoder_decode_frame","decode"},
        {0x134627c,"mpc_decoder_synthese_filter_float","audio"},
        {0x12916d8,"_ZNK3pig6stream13ZipFileSystem15FindEntryByNameEjRKNS_6StringEb","zip"},
        {0x9f9a28,"_ZNK5clara6Entity15FindParamByNameEPKc","param"},
        {0xd14550,"_ZNK12StateSetData18FindStateIdxByNameERKN3pig6StringE","state"},
        {0xace998,"_ZN11ProcObjGrid17IsPointInsidePolyEPNSt6__ndk16vectorIN3pig4core9TVector3DIfEENS0_9allocatorIS5_EEEEff","polygon"},
        {0xcf643c,"_ZNK17CollisionTriangle13IsContainedInEPK14CollisionSpaceIS_E","contained"},
        {0xcf6494,"_ZNK17CollisionTriangle8ContainsEPK14CollisionSpaceIS_E","contains"},
        {0xcf635c,"_ZNK17CollisionTriangle7TouchesEPK14CollisionSpaceIS_E","bounds"},
        {0xb14d14,"_ZNK3pig4core8StringDB16CStrHashFunctionclEPKc","stringid"},
        {0xa5c910,"_ZN3pig6detail7stristrEPKcS2_","substring"},
        {0x9fe560,"_ZN3pig6detail7stricmpEPKcS2_","icmp"}
    };
    static constexpr Binding candidates[]={
        {0x125a870,"_ZN3pig6stream12MemoryStreamC1ERKNS_6StringE","saveStreamOpen"},
        {0x125a958,"_ZN3pig6stream12MemoryStreamD1Ev","saveStreamClose"},
        {0x9a7364,"_Znwm","heapNew"},
        {0x9a7368,"_ZdlPv","heapDelete"},
        {0x9bf0f4,"_ZdaPv","heapDeleteArray"},
        {0xb55064,"_ZNSt6__ndk16vectorIP15InterfaceObjectNS_9allocatorIS2_EEE21__push_back_slow_pathIS2_EEvOT_","widgetPush"},
        {0xd02a40,"_ZN4Font11GetUTF8CharEPPKc","fontCode"},
        {0x1245ee0,"_ZN3pig6StringaSEPKc","assignText"},
        {0x9f8fbc,"_ZN3pig6streamrsERNS0_7IStreamERNS_6StringE","readKey"},
        {0x9dd374,"_ZN5boost9unordered6detail5tableINS1_3mapINSt6__ndk19allocatorINS4_4pairIKN3pig6StringEN5clara6RecordEEEEES8_SB_NS_4hashIS8_EENS4_8equal_toIS8_EEEEE11delete_nodeEPNS1_10ptr_bucketE","eraseArray"},
        {0x9f88c4,"_ZN5clara8RecordDB3SetERKN3pig6StringERKNS_6RecordE","setArray"},
        {0xab58a4,"_ZN4Deco9SerializeERN3pig6stream12MemoryStreamE","decoSave"},
        {0xcda7f8,"_ZN5clara6Entity9SerializeERN3pig6stream12MemoryStreamE","entitySave"},
        {0xa41af0,"_ZN5clara6Record10GetAsArrayEv","arrayForSave"},
        {0xd01b54,"_ZN4ustl6vectorI10ModuleInfoE2atEm","moduleAt"},
        {0xd03b68,"_ZN6Sprite10PaintBeginEv","spriteBegin"},
        {0xa45754,"_ZN5boost9unordered6detail10table_implINS1_3mapINSt6__ndk19allocatorINS4_4pairIKN3pig6StringEPvEEEES8_SA_NS_4hashIS8_EENS4_8equal_toIS8_EEEEEixERS9_","pointerKey"},
        {0xa45504,"_ZN5boost9unordered6detail5tableINS1_3mapINSt6__ndk19allocatorINS4_4pairIKN3pig6StringEPvEEEES8_SA_NS_4hashIS8_EENS4_8equal_toIS8_EEEEE11delete_nodeEPNS1_10ptr_bucketE","pointerErase"},
        {0xa46124,"_ZN5boost9unordered6detail10table_implINS1_3mapINSt6__ndk19allocatorINS4_4pairIKN3pig6StringEPvEEEES8_SA_NS_4hashIS8_EENS4_8equal_toIS8_EEEEE15place_in_bucketERNS1_5tableISH_EEPNS1_10ptr_bucketE","placePointer"},
        {0x9fdbc4,"_ZN5boost9unordered6detail10table_implINS1_3mapINSt6__ndk19allocatorINS4_4pairIKN3pig6StringEN5clara6RecordEEEEES8_SB_NS_4hashIS8_EENS4_8equal_toIS8_EEEEE15place_in_bucketERNS1_5tableISI_EEPNS1_10ptr_bucketE","placeRecord"},
        {0x9fc324,"_ZNK17CollisionTriangle30GetIntersectionOfPlaneWithLineEPKN3pig4core9TVector3DIfEES5_PS3_b","aotPlane"},
        {0x9ffdf0,"_ZNK17CollisionTriangle17IsPointInsideFastEPKN3pig4core9TVector3DIfEE","aotInside"},
        {0xce6314,"_ZN5clara8RecordDB4SaveERN3pig6stream8IStreamWE","recordBatch"},
        {0x1251214,"_ZN3pig5scene4Node12SetTransformERKNS_4core9TVector3DIfEERKNS2_10QuaternionES6_","updateNode"},
        {0xa17a90,"_ZNK3pig4core8TMatrix4IfE13TransformVectERNS0_9TVector3DIfEERKS4_","aotTransform3"},
        {0xd06210,"_ZNK3pig4core8TMatrix4IfE13TransformVectERNS0_9TVector3DIfEE","aotInPlace"},
        {0x12499e8,"_ZNK3pig4core8TMatrix4IfE10RotateVectERNS0_9TVector3DIfEERKS4_","aotRotate3"},
        {0x1256d3c,"_ZNK3pig4core8TMatrix4IfE13TransformVectERNS0_9TVector4DIfEERKNS0_9TVector3DIfEE","aotTransform4"},
        {0x1256dcc,"_ZNK3pig4core8TMatrix4IfE10RotateVectERNS0_9TVector4DIfEERKNS0_9TVector3DIfEE","aotRotate4"},
        {0x126da64,"_ZNK3pig4core8TMatrix4IfE13GetTransposedERS2_","aotTranspose"},
        {0x128f354,"_ZNK3pig4core8TMatrix4IfE18TransformVectArrayEiPNS0_9TVector3DIfEEPKS4_","aotArray"},
        {0x9fd9b8,"_ZN5boost9unordered6detail17array_constructorINSt6__ndk19allocatorINS1_10ptr_bucketEEEE9constructIS5_EEvRKT_m","makeBuckets"},
        {0x9dd2ec,"_ZN5boost9unordered6detail5tableINS1_3mapINSt6__ndk19allocatorINS4_4pairIKN3pig6StringEN5clara6RecordEEEEES8_SB_NS_4hashIS8_EENS4_8equal_toIS8_EEEEE15destroy_bucketsEv","dropRecords"},
        {0xa4547c,"_ZN5boost9unordered6detail5tableINS1_3mapINSt6__ndk19allocatorINS4_4pairIKN3pig6StringEPvEEEES8_SA_NS_4hashIS8_EENS4_8equal_toIS8_EEEEE15destroy_bucketsEv","dropPointers"},
        {0x9dd1d0,"_ZN5clara6RecordD2Ev","destroyRecord"},
        {0x9fd790,"_ZN5clara6RecordC2EOS0_","moveRecord"},
        {0x9fdc68,"_ZN5clara6RecordC2ERKS0_","copyRecord"},
        {0x9f9d64,"_ZNK5clara6Entity9IsVisibleEv","isShown"},
        {0x9fa208,"_ZNK3pig4core10QuaternionmlERKNS0_9TVector3DIfEE","rotateVector"},
        {0x9f62c0,"_ZN5Actor7IsActorEPN5clara6EntityE","actorType"},
        {0x9a8220,"_ZN3pig6StringC2ERKS0_","copyKey"},
    };
    static const unsigned mode=[] {
        const auto option=hostOption("SG_AOT");
        return option=="off"?0u:option=="math"?1u:option=="logic"?2u:3u;
    }();
    if(mode&2u) if(auto gate=arc::bind(pc,key)) return gate;
    for(const auto& binding:candidates) if(pc==0x30000000ull+binding.offset && key==binding.symbol) {
        const string_view id=binding.id;
        if(id.starts_with("saveStream") && !arc::callbacks()) return pc;
        if((id=="rotateVector" || id=="actorType") && !arc::dispatchEnabled()) return pc;
        if(!arc::active() && (id.starts_with("heap") || id=="widgetPush" ||
           id=="fontCode" || id=="decoSave")) return pc;
        const bool math=id.starts_with("aot");
        if(!(mode & (math?1u:2u))) return pc;
        auto name=string("native.")+binding.id;
        auto gate=resolve(name);
        auto [it,inserted]=kernels.emplace(name,Native{pc,gate});
        require(inserted || it->second.original==pc,"ambiguous AOT binding");
        it->second.candidate=true;
        return gate;
    }
    if(mode&1u) for(unsigned i=0;i<std::size(aot::arcLeaves);++i) {
        const auto& leaf=aot::arcLeaves[i];
        if(pc!=0x30000000ull+leaf.pc || key!=leaf.symbol) continue;
        const auto gate=resolve(leaf.name);
        auto [it,inserted]=kernels.emplace(leaf.name,Native{pc,gate});
        require(inserted || it->second.original==pc,"ambiguous static function");
        it->second.arcSlot=i+1;
        it->second.threshold=128;
        return gate;
    }
    for(const auto& binding:entries) if(pc==0x30000000ull+binding.offset && key==binding.symbol) {
        auto name=string("native.")+binding.id;
        auto gate=resolve(name);
        kernels.emplace(name,Native{pc,gate});
        return gate;
    }
    return pc;
}

// FontMgr creates the dynamic glyph provider before reading the profile.
// Its first FTGlyphSource outlives every language pack, including switches
// made in Options. Change its face only when the regional variant changes.
void Android::loadFontLanguage(u64 manager,u32 id) {
    // A new language pack may reuse the previous allocation.
    desktopControl.textPack=0;
    video.language=uiLanguage(id);
    const bool tc=video.language==UiLanguage::Traditional;
    if(screen.graphics && (tc || video.language==UiLanguage::Simplified))
        screen.graphics->prepareFonts(cpu,tc);
    std::cout<<format("FONT language={} video={}\n",id,tc?"zh-Hant":video.language==UiLanguage::Simplified?"zh-Hans":"en");
    if(!cjk.source || tc==cjk.traditional || cpu.load<u64>(manager+0x38)!=cjk.source) return;
    const auto selected=tc?zh::Face::TC:zh::Face::SC;
    const auto& bytes=zh::outline(selected);
    const auto mapped=cpu.mapFile(bytes);
    const auto previous=cpu.load<u64>(cjk.source);
    const auto result=cpu.call(0x30da8ae0,{cjk.library,mapped,bytes.size(),0,cjk.source}); // FT_New_Memory_Face
    const auto replacement=cpu.load<u64>(cjk.source);
    if(result || cpu.call(0x30da9cf0,{replacement,0x756e6963})) { // FT_Select_Charmap(UNICODE)
        cpu.store(cjk.source,previous);
        if(!result) cpu.call(0x30da901c,{replacement});
        cpu.unmapFile(mapped,bytes.size());
        std::cout<<"FONT keeping previous CJK outline after load failure\n";
        return;
    }
    // SC and TC share the same outlines and glyph IDs in this TTC, but
    // character-to-glyph mappings differ. Discard cached text layouts.
    cpu.call(0x30d1ed28,{cjk.source+0x38}); // FTGlyphSource glyph table cache::clear
    if(!cpu.call(0x30da901c,{previous})) // FT_Done_Face releases the old mapping
        cpu.unmapFile(cjk.mapping,zh::outline(tc?zh::Face::SC:zh::Face::TC).size());
    cjk.mapping=mapped;
    cjk.traditional=tc;
    std::cout<<format("FONT CJK outline={} bytes={} result=0\n",zh::name(selected),bytes.size());
}

u64 Android::accelerated(const string& name,Native& k) {
    if(name.starts_with("native.pc.")) {
        ++k.calls;
        return pcDispatch(name,k.original);
    }
    if(name.starts_with("native.store.")) return storeService(name,k);
    if(name=="native.loadFonts") {
        ++k.calls;
        const u64 manager=cpu.arg(0),flags=cpu.arg(2);
        const auto id=u32(cpu.arg(1));
        loadFontLanguage(manager,id);
        const auto result=cpu.call(k.original,{manager,id,flags});
        // Non-Latin packs replace even the ASCII title glyphs. Load the
        // original English sprites once into independent tables. Only the
        // two added buttons and their panels borrow these tables.
        menuFontManager=video.language==UiLanguage::English && cpu.load<u32>(manager+0x28)?manager:0;
        if(menuFontManager && !latinFonts) {
            const auto saved=cpu.load<FontTables>(manager+8);
            cpu.store(manager+0x10,std::array<u64,3>{0,0,allocate(0x30)});
            cpu.store<u32>(manager+0x28,~0u);
            cpu.call(k.original,{manager,0,flags});
            latinFonts=cpu.load<FontTables>(manager+8);
            cpu.store(manager+8,saved);
        }
        return result;
    }
    if(name=="native.memoryFace") {
        ++k.calls;
        // Only redirect the game's CJK outline face. Arabic and Thai have
        // separate providers. FreeType retains the data until FT_Done_Face.
        if(cpu.arg(2)==16421624 && !cpu.arg(3) && cpu.load<u32>(cpu.arg(1))==0x4f54544f && zh::enabled()) {
            const auto variant=video.language==UiLanguage::Traditional?zh::Face::TC:zh::Face::SC;
            const auto& face=zh::outline(variant);
            const auto mapped=cpu.mapFile(face);
            auto result=cpu.call(k.original,{cpu.arg(0),mapped,face.size(),0,cpu.arg(4)});
            if(!result) cjk={cpu.arg(0),cpu.arg(4),mapped,variant==zh::Face::TC};
            else cpu.unmapFile(mapped,face.size());
            std::cout<<format("FONT CJK outline={} bytes={} result={}\n",zh::name(variant),face.size(),result);
            return result;
        }
        return cpu.forward(k.original);
    }
    if(name=="native.homeRender" || name=="native.optionsRender") {
        ++k.calls;
        return drawDesktopMenu(k.original,cpu.arg(0),u32(cpu.arg(1)),u32(cpu.arg(2)));
    }
    if(name=="native.viewFeed") {
        ++k.calls;
        if(!viewFeed.moving || running!=mainId || cpu.arg(1)!=19 || u32(cpu.arg(2))!=~0u || cpu.arg(3))
            return cpu.forward(k.original);
        ++k.units;
        ++viewFeed.samples;
        return viewFeed.contact;
    }
    if(name=="native.decode") return decodeFrame(k);
    ++k.calls;
    const u64 a=cpu.arg(0),b=cpu.arg(1),c=cpu.arg(2),d=cpu.arg(3),e=cpu.arg(4);
    auto original=[&]{return cpu.call(k.original,{a,b,c,d,e,cpu.arg(5)});};
    if(k.disabled) return cpu.forward(k.original);
    static const bool verifyAll=hostOption("SG_NATIVE")=="verify";
    const unsigned threshold=k.threshold;
    const bool checking=verifyAll || k.checks<threshold;
    auto fallback=[&](string_view reason) {
        k.disabled=true;
        std::cout<<format("KERNEL_FALLBACK {} call={} reason={} a={:x} b={:x} c={:x} d={:x} e={:x}\n",
                         name,k.calls,reason,a,b,c,d,e)<<std::flush;
    };
    auto checked=[&](bool ok,u64 actual) {
        if(!ok) fallback("mismatch");
        else if(++k.checks==threshold) {
            std::cout<<format("KERNEL_VERIFIED {} checks={}\n",name,k.checks)<<std::flush;
            if(!verifyAll && name!="native.groups" && name!="native.mono" && name!="native.recordBatch")
                cpu.leafGates[(k.gate-Cpu::gates)/8]=true;
        }
        return actual;
    };

    // Handle frequent level-loading services before the unrelated draw,
    // animation and scene dispatch. Keep the same guest validation quota.
    if(name=="native.param") {
        u64 result;
        try {result=findParameter(cpu,a,b);}
        catch(const std::runtime_error& error) {fallback(error.what());return cpu.forward(k.original);}
        ++k.units;
        if(!checking) return result;
        const auto actual=original();
        return checked(result==actual,actual);
    }
    if(name=="native.releaseString") {
        // Only the non-final reference. Retain the original database release
        // path for the last owner and unusual storage.
        const auto ref=cpu.load<u64>(a+16);
        const auto count=ref?cpu.load<u32>(ref):0;
        if(ref && (count<2 || (ref<a+24 && ref+4>a))) return cpu.forward(k.original);
        ++k.units;
        if(checking) {
            auto actual=original();
            return checked(actual==a && (!ref || cpu.load<u32>(ref)==count-1),actual);
        }
        if(ref) cpu.store(ref,count-1);
        return a;
    }
    if(name=="native.heapNew") {
        if(!a || a>capacity) return cpu.forward(k.original);
        ++k.units;
        if(checking) {
            const auto actual=original();
            return checked(actual && allocations.matches(actual,a),actual);
        }
        return allocate(a);
    }
    if(name=="native.heapDelete" || name=="native.heapDeleteArray") {
        if(!a) return 0;
        ++k.units;
        if(checking) {
            if(!allocations.find(a)) return cpu.forward(k.original);
            const auto actual=original();
            return checked(!actual && !allocations.find(a),actual);
        }
        deallocate(a);
        return 0;
    }
    if(k.candidate) {
#include "text_batch.inl"
    }

    if(name=="native.rotateVector") {
        const auto dst=cpu.reg(UC_ARM64_REG_X8);
        if(!dst || !a || !b) return cpu.forward(k.original);
        const auto result=dispatch::rotate(cpu.load<dispatch::Quat>(a),cpu.load<dispatch::Vec>(b));
        if(!std::isfinite(result[0]) || !std::isfinite(result[1]) || !std::isfinite(result[2]))
            return cpu.forward(k.original);
        ++k.units;
        if(checking) {
            const auto actual=original();
            return checked(actual==dst && cpu.equalsBytes(dst,raw(result)),actual);
        }
        cpu.store(dst,result);
        return dst;
    }
    if(name=="native.actorType") {
        const auto vt=a?cpu.load<u64>(a):0;
        if(a && vt!=dispatch::Elastic::npc && vt!=dispatch::Elastic::player &&
           vt!=dispatch::Elastic::vehicle) return cpu.forward(k.original);
        ++k.units;
        if(checking) {auto v=original();return checked(v==u64(a!=0),v);}
        return a!=0;
    }
    if(name=="native.elasticPrefix") {
        if(cpu.reg(UC_ARM64_REG_LR)!=0x309f38b8 || a!=cpu.reg(UC_ARM64_REG_X24))
            return cpu.forward(k.original);
        const u64 i=cpu.reg(UC_ARM64_REG_X22);
        const auto n=dispatch::Elastic::prefix(cpu,cpu.reg(UC_ARM64_REG_X19),
            cpu.reg(UC_ARM64_REG_X28),cpu.reg(UC_ARM64_REG_X21),i,a,
            cpu.reg(UC_ARM64_REG_FP),!(cpu.reg(UC_ARM64_REG_X23)&1));
        if(!n) return cpu.forward(k.original);
        k.units+=n;
        cpu.set(UC_ARM64_REG_X22,i+n-1);
        return cpu.forward(0x309f3dd8);
    }
    if(k.arcSlot) {
        const auto index=k.arcSlot-1;
        const auto& leaf=aot::arcLeaves[index];
        // Keep the host ABI private. No mapped guest pointer escapes to the
        // lifter and overlapping objects use the original aliasing rules.
        if(!a || (leaf.sizeB && (!b || (a<b ? b-a<leaf.sizeA : a-b<leaf.sizeB))))
            return cpu.forward(k.original);
        alignas(16) std::array<u8,64> left,right;
        const std::span<u8> lhs(left.data(),leaf.sizeA),rhs(right.data(),leaf.sizeB);
        cpu.get(a,lhs);
        if(!rhs.empty()) cpu.get(b,rhs);
        const auto ret=arc::leaf(index,left.data(),right.data(),checking);
        const auto result=leaf.result==2?ret:a;
        ++k.units;
        if(checking) {
            auto actual=original();
            return checked(actual==result && cpu.equalsBytes(a,lhs) &&
                (rhs.empty() || cpu.equalsBytes(b,rhs)),actual);
        }
        if(leaf.result==0) cpu.put(a,lhs);
        if(leaf.result==1) cpu.put(b,rhs);
        return result;
    }

    if(name=="native.widgetPush") {
        const auto layout=cpu.load<std::array<u64,3>>(a);
        const auto first=layout[0],end=layout[1],bytes=end-first;
        if(end!=layout[2] || bytes>65536 || (bytes&7) ||
           (first?!allocations.matches(first,bytes):bytes!=0)) return cpu.forward(k.original);
        const auto item=cpu.load<u64>(b);
        const auto reserve=std::max<u64>(8,2*bytes);
        ++k.units;
        if(checking) {
            const auto data=bytes?cpu.bytes(first,bytes):Buffer{};
            const auto actual=original();
            const auto out=cpu.load<std::array<u64,3>>(a);
            return checked(!actual && out[0] && out[1]==out[0]+bytes+8 && out[2]==out[0]+reserve &&
                           (!first || !allocations.find(first)) && allocations.matches(out[0],reserve) &&
                           (!bytes || cpu.equalsBytes(out[0],data)) && cpu.load<u64>(out[0]+bytes)==item,actual);
        }
        const auto next=allocate(reserve);
        if(bytes) cpu.move(next,first,bytes);
        cpu.store(next+bytes,item);
        cpu.store<std::array<u64,3>>(a,{next,next+bytes+8,next+reserve});
        if(first) deallocate(first);
        return 0;
    }
    if(name=="native.fontCode") {
        const auto address=cpu.load<u64>(a);
        if(!address) return cpu.forward(k.original);
        std::array<u8,3> local{};
        local[0]=cpu.load<u8>(address);
        const u32 bytes=local[0]<192?1:local[0]<224?2:3;
        if(bytes>1) cpu.get(address+1,std::span<u8>(local).subspan(1,bytes-1));
        u32 used{};
        const auto point=arc::utf8(local.data(),used);
        if(used!=bytes) return cpu.forward(k.original);
        ++k.units;
        if(checking) {
            const auto actual=original();
            return checked(point==actual && cpu.load<u64>(a)==address+bytes,actual);
        }
        cpu.store(a,address+bytes);
        return point;
    }
    if(k.candidate) {
#include "settlement.inl"
#include "ui_batch.inl"
#include "entity_batch.inl"
#include "index_batch.inl"
#include "aot.inl"
        return cpu.forward(k.original);
    }

    if(name=="native.record" || name=="native.recordBucket") {
        // StringDB interns keys. Only use this specialization for the pinned
        // Record map, whose nodes carry the bucket hash beside the chain link.
        const bool prehashed=name=="native.recordBucket";
        const u64 key=cpu.load<u64>(prehashed?c:b);
        if(!key) return cpu.forward(k.original);
        u64 hash=b;
        if(!prehashed) {
            hash=(~key)+(key<<21);
            hash^=hash>>24;hash*=265;hash^=hash>>14;hash*=21;
            hash^=hash>>28;hash+=hash<<31;
        }
        u64 result=0;
        if(cpu.load<u64>(a+16)) {
            const u64 count=cpu.load<u64>(a+8),buckets=cpu.load<u64>(a+40);
            if(!std::has_single_bit(count) || count>(1ull<<26) || !buckets) return cpu.forward(k.original);
            const u64 index=hash&(count-1);
            const u64 previous=cpu.load<u64>(buckets+index*8);
            u64 link=previous?cpu.load<u64>(previous):0;
            for(unsigned steps=0;link;++steps) {
                if(steps==128 || link<0x68 || (link&7)) return cpu.forward(k.original);
                const u64 node=link-0x68,stored=cpu.load<u64>(node+0x70);
                if((stored&(count-1))!=index) break;
                if(stored==hash && cpu.load<u64>(node)==key) {result=node;break;}
                link=cpu.load<u64>(link);
            }
        }
        k.units+=result!=0;
        // Exercise positive lookups as well as the initial empty table.
        if(checking) {
            const auto actual=original();
            return checked(actual==result,actual);
        }
        return result;
    }

    if(name=="native.hidden" || name=="native.enabled") {
        // Hot GameLevel update and render predicates. Dynamic entity classes
        // may override IsEnabledByDevice. Keep those and the 0x80 path on ARM.
        const auto flags=cpu.load<u32>(a+0x20);
        const bool hidden=name=="native.hidden";
        const bool result=(flags & (hidden?0x40u:0x10u))!=0;
        if(result!=hidden && ((flags&0x80) ||
            cpu.load<u64>(cpu.load<u64>(a)+0x88)!=0x309fca98)) return cpu.forward(k.original);
        ++k.units;
        if(checking) {
            auto actual=original();
            return checked(actual==u64(result),actual);
        }
        return result;
    }
    if(recordBatch.tracing && a==recordBatch.stream && (name=="native.fileWrite" || name=="native.memoryWrite"))
        recordBatch.observe(cpu,b,u32(c));
    if(name=="native.fileWrite") {
        // FileStream in output mode. This method returns a bool. Mirror the
        // internal stream sentry checks and only take a contiguous write.
        if(!c || !b || c>65536 || !cpu.load<u8>(a+0x1d8)) return cpu.forward(k.original);
        const auto stream=a+0xd0;
        const auto state=stream+cpu.load<u64>(cpu.load<u64>(stream)-24);
        if(cpu.load<u32>(state+32) || (cpu.load<u8>(state+9)&32) || cpu.load<u64>(state+136))
            return cpu.forward(k.original);
        const auto pos=cpu.load<u64>(state+40);
        if(!pos || cpu.load<u64>(cpu.load<u64>(pos)+96)!=0x3099f03c) return cpu.forward(k.original);
        const auto dest=cpu.load<u64>(pos+48);
        if(!dest || cpu.load<u64>(pos+56)<dest+c || (dest<b+c && b<dest+c))
            return cpu.forward(k.original);
        k.units+=c;
        if(checking) {
            const auto expected=cpu.bytes(b,c);
            auto actual=original();
            return checked(actual==1 && cpu.load<u64>(pos+48)==dest+c && cpu.equalsBytes(dest,expected),actual);
        }
        cpu.move(dest,b,c);
        cpu.store(pos+48,dest+c);
        return 1;
    }
    if(name=="native.stream" || name=="native.memoryWrite") {
        // One checked contiguous transfer in place of sentry construction,
        // virtual dispatch and repeated byte-vector growth. Never elide a
        // refill, stream tie, flush, error state or allocator side effect.
        const bool memory=name=="native.memoryWrite";
        if(!c || c>(8u<<20) || !b) return cpu.forward(k.original);
        u64 pos=0,buffer=0,size=0;
        if(memory) {
            if(cpu.load<u64>(cpu.load<u64>(a)+0x58)!=0x3125a790) return cpu.forward(k.original);
            auto v=cpu.load<std::array<u64,3>>(a+0x60);
            pos=cpu.load<u32>(a+0x78);
            size=v[1];
            if(pos>size || size>v[2] || v[2]>(64u<<20)) return cpu.forward(k.original);
            if(pos+c>size && pos+c>=v[2]) {
                // ustl::vector<byte>::reserve(2*end,true) in this build.
                // Only grow plain, owned, zero-extra-capacity byte buffers.
                const auto end=pos+c,capacityBytes=2*end;
                if(capacityBytes>(8u<<20) || cpu.load<u64>(cpu.load<u64>(a+0x58)+24)!=0x312432d4 ||
                   (v[2] && !allocations.matches(v[0],v[2])) ||
                   (!v[2] && v[0]) || (v[0] && b<v[0]+v[2] && v[0]<b+c) ||
                   (b<a+0x80 && a<b+c)) return cpu.forward(k.original);
                struct Counters {u32 checks{};bool failed{};};
                static thread_local Counters diag{};
                if(diag.failed) return cpu.forward(k.original);
                if(verifyAll || diag.checks<48) {
                    const auto expected=cpu.bytes(b,c);
                    const auto actual=original();
                    const auto after=cpu.load<std::array<u64,3>>(a+0x60);
                    if(actual!=c || cpu.load<u32>(a+0x78)!=end || after[1]!=end ||
                       after[2]!=capacityBytes || !cpu.equalsBytes(after[0]+pos,expected)) {
                        diag.failed=true;
                        std::cout<<"GROW mismatch, keeping original growth\n";
                    } else if(++diag.checks==48) std::cout<<"GROW verified=48\n";
                    return actual;
                }
                v[0]=resizeAllocation(v[0],capacityBytes);
                cpu.store(a+0x60,v[0]);
                cpu.store(a+0x70,capacityBytes);
                cpu.move(v[0]+pos,b,c);
                cpu.store(a+0x68,end);
                cpu.store(a+0x78,u32(end));
                k.units+=c;
                return c;
            }
            buffer=v[0]+pos;
        } else {
            u64 state=a+cpu.load<u64>(cpu.load<u64>(a)-24);
            if(cpu.load<u32>(state+32) || (cpu.load<u8>(state+9)&32) || cpu.load<u64>(state+136))
                return cpu.forward(k.original);
            pos=cpu.load<u64>(state+40);
            if(!pos || cpu.load<u64>(cpu.load<u64>(pos)+96)!=0x3099f03c) return cpu.forward(k.original);
            buffer=cpu.load<u64>(pos+48);
            if(!buffer || cpu.load<u64>(pos+56)<buffer+c) return cpu.forward(k.original);
        }
        if(!buffer || (buffer<b+c && b<buffer+c)) return cpu.forward(k.original);
        k.units+=c;
        if(checking) {
            const auto expected=cpu.bytes(b,c);
            auto actual=original();
            const bool ok=memory?(cpu.load<u32>(a+0x78)==pos+c && cpu.load<u64>(a+0x68)==std::max(size,pos+c)):
                cpu.load<u64>(pos+48)==buffer+c;
            return checked(actual==(memory?c:a) && ok && cpu.equalsBytes(buffer,expected),actual);
        }
        cpu.move(buffer,b,c);
        if(!memory) {cpu.store(pos+48,buffer+c);return a;}
        if(size<pos+c) cpu.store(a+0x68,pos+c);
        cpu.store(a+0x78,u32(pos+c));
        return c;
    }
    if(name=="native.label") {
        auto found=lookupLabel(cpu,a,b);
        if(!found) return cpu.forward(k.original);
        ++k.units;
        if(checking) {
            auto actual=original();
            return checked(*found==actual,actual);
        }
        return *found;
    }
    if(name=="native.alpha") {
        auto value=u32(std::clamp(std::int32_t(b),0,255));
        ++k.units;
        if(checking) {
            auto actual=original();
            return checked(cpu.load<u32>(a+0x1c)==value,actual);
        }
        cpu.store(a+0x1c,value);
        return value;
    }
    if(name=="native.advance") {
        auto width=glyphAdvance(cpu,a,u32(b));
        if(!width || !std::isfinite(*width)) return cpu.forward(k.original);
        ++k.units;
        const u32 result=std::bit_cast<u32>(*width);
        if(checking) {
            auto actual=original();
            cpu.set(UC_ARM64_REG_S0,cpu.lastScalar);
            return checked(result==cpu.lastScalar,actual);
        }
        cpu.set(UC_ARM64_REG_S0,result);
        return 0;
    }
    if(name=="native.copyloop") {
        const u64 end=cpu.reg(UC_ARM64_REG_X19);
        if(checking) {
            const auto byte=cpu.load<u8>(b);
            auto actual=original();
            return checked(actual==a && cpu.load<u8>(a)==byte,actual);
        }
        const u64 size=end-b;
        if(!size || size>(8u<<20) || (a>b && a<end) ||
           cpu.reg(UC_ARM64_REG_X20)!=b || cpu.reg(UC_ARM64_REG_X22)!=a ||
           cpu.reg(UC_ARM64_REG_LR)!=0x309a1310) return cpu.forward(k.original);
        cpu.move(a,b,size);
        cpu.set(UC_ARM64_REG_X20,end-1);
        cpu.set(UC_ARM64_REG_X22,a+size-1);
        k.units+=size;
        return a+size-1;
    }
    if(name=="native.updateList" || name=="native.renderList") {
        // GameLevel first removes the first occurrence, then optionally
        // appends the entity. Keep reallocations on the game's allocator.
        const u64 vec=a+(name=="native.updateList"?0x238:0x250);
        const auto [first,end,limit]=cpu.load<std::array<u64,3>>(vec);
        if(!b || end-first>(1u<<20) || (end-first)%8 || limit<end || (limit-end)%8)
            return cpu.forward(k.original);
        static thread_local std::vector<u64> entities;
        entities.resize((end-first)/8);
        if(first!=end) fetchArray(cpu,first,entities);
        const auto it=std::find(entities.begin(),entities.end(),b);
        const size_t i=it-entities.begin();
        if(it!=entities.end()) entities.erase(it);
        if(c&1) {
            if(entities.size()==(limit-first)/8) return cpu.forward(k.original);
            entities.push_back(b);
        }
        k.units+=i;
        auto next=first+entities.size()*8;
        if(checking) {
            auto actual=original();
            return checked(cpu.load<u64>(vec)==first && cpu.load<u64>(vec+8)==next &&
                cpu.load<u64>(vec+16)==limit && cpu.equalsBytes(first,raw(entities)),actual);
        }
        if(i<entities.size()) cpu.put(first+8*i,raw(entities).subspan(8*i));
        if(end!=next) cpu.store(vec+8,next);
        return a; // void
    }
    if(name=="native.visible") {
        // Render's invisible branch only restores the same cutoff, then
        // advances the index. The last element always executes the original
        // loop body. Re-read flags after each virtual call or thread switch.
        const auto n=cpu.reg(UC_ARM64_REG_X24);
        if(cpu.reg(UC_ARM64_REG_LR)!=0x31252334 || cpu.reg(UC_ARM64_REG_X21)!=b ||
           cpu.reg(UC_ARM64_REG_X19)+0xb0!=a || b>=n || n>32768)
            return cpu.forward(k.original);
        auto list=cpu.load<VectorInfo>(a+8);
        if(n*8!=list.bytes || !list.data) return cpu.forward(k.original);
        u64 i=b;
        if(checking) {
            auto actual=original();
            return checked(actual==list.data+b*8,actual);
        }
        while(i+1<n) {
            auto ptr=cpu.load<u64>(list.data+8*i);
            if(!ptr || (cpu.load<u8>(ptr+0x35)&1)) break;
            ++i;
        }
        k.units+=i-b;
        if(i!=b) cpu.set(UC_ARM64_REG_X21,i);
        return list.data+8*i;
    }
    if(name=="native.scene") {
        sceneBatch.scene=0;
        if(cpu.reg(UC_ARM64_REG_X19)+0xb0!=a) return cpu.forward(k.original);
        auto list=arrayInfo(cpu,a,8);
        const auto n=list.bytes/8;
        try {sceneBatch.prepare(cpu,a-0xb0,list);}
        catch(const Unsupported&) {
            if(SceneBatch::mode()==GatherMode::Verify) throw;
            return cpu.forward(k.original);
        }
        catch(const std::runtime_error&) {return cpu.forward(k.original);}
        k.units+=n;
        if(checking) {
            auto actual=original();
            return checked(n==actual,actual);
        }
        return n;
    }
    if(name=="native.cull") {
        float distance{};u8 status{};
        if(!sceneBatch.result(cpu,a,b,distance,status)) return cpu.forward(k.original);
        ++k.units;
        if(checking) {
            auto actual=original();
            return checked((status==1)==actual && cpu.load<u8>(b+0x34)==status &&
                          std::bit_cast<u32>(distance)==cpu.load<u32>(b+0x30),actual);
        }
        cpu.store(b+0x30,distance);
        cpu.store(b+0x34,status);
        return status==1;
    }
    if(name=="native.save") {
        if(checking) {
            const auto expected=SaveBatch::encode(cpu.load<SaveBatch::Block>(a),cpu.load<SaveBatch::Params>(b));
            const auto actual=original();
            ++k.units;
            return checked(actual==a && cpu.load<SaveBatch::Block>(a)==expected,actual);
        }
        u64 last{};
        if(!saves.run(cpu,a,b,last)) return cpu.forward(k.original);
        k.units+=(last-a)/8+1;
        return last;
    }
    if(name=="native.mono" || name=="native.stereo") {
        // Verification runs the guest once and compares its writes. Committing
        // the prepared mix too would advance the audio cursor twice.
        auto runMix=[&](auto& mix,auto... extra) -> u64 {
            if(!mix.prepare(cpu,a,b,u32(c),extra...)) return cpu.forward(k.original);
            k.units+=u32(c);
            if(checking) {
                const auto actual=original();
                return checked(mix.equal(cpu),actual);
            }
            mix.commit(cpu);
            return mix.input.size()*2;
        };
        if(name=="native.mono") {
            static thread_local MonoMix mono;
            if(!monoPan) monoPan=allocate(16);
            return runMix(mono,monoPan);
        }
        static thread_local StereoMix stereo;
        return runMix(stereo);
    }
    if(name=="native.collect") {
        const auto node=cpu.reg(UC_ARM64_REG_X19);
        ContactBatch batch;
        if(cpu.reg(UC_ARM64_REG_LR)!=0x30d1b2a0 || cpu.reg(UC_ARM64_REG_X22)!=a ||
           !batch.readInputs(cpu,node,a)) return cpu.forward(k.original);
        if(!batch.solve(cpu)) return cpu.forward(k.original);
        if(checking) {
            if(!batch.verify(cpu,node,verifyAll)) {fallback("triangle verification");return cpu.forward(k.original);}
            ++k.checks;
        }
        batch.commit(cpu,node);
        k.units+=batch.rows.size();
        return cpu.forward(0x30d1b354);
    }
    if(name=="native.device") {
        // Repeated layout queries on the same initialized GLES20 driver.
        // Both the viewport and the local device type can change mid-frame.
        // The original call must have produced this exact state before.
        constexpr u64 global=0x319ef000;
        struct DeviceKey {
            u64 instance{},getter{},guard{},model{};
            std::array<u32,4> rect{};
            std::array<u8,16> value{};
            u32 type{};
            bool operator==(const DeviceKey&) const=default;
        };
        static thread_local DeviceKey previous{};
        DeviceKey key{};
        key.instance=a;key.guard=cpu.load<u8>(global+0x2c0);
        key.getter=cpu.load<u64>(cpu.load<u64>(a)+0x100);
        key.rect=cpu.load<std::array<u32,4>>(a+0x2d0);
        key.model=cpu.load<u64>(global+0x2a8);
        key.type=cpu.load<u32>(global+0x2c8);
        if(k.calls==8)
            std::cout<<format("DISPLAY query getter={:#x} guard={} bounds={},{},{},{} type={}\n",
                key.getter,key.guard,key.rect[0],key.rect[1],key.rect[2],key.rect[3],key.type)<<std::flush;
        if(!(key.guard&1) || key.getter!=0x312697d4) return cpu.forward(k.original);
        if(key.model) {
            auto n=cpu.length(key.model,16);
            if(n>=16) return cpu.forward(k.original);
            cpu.get(key.model,{key.value.data(),n});
        }
        if(checking) {
            auto actual=original();
            if(k.calls==1 || !k.checks || key!=previous) {
                if(actual==key.type) {previous=key;if(!k.checks) ++k.checks;}
                return actual;
            }
            return checked(key.type==actual && cpu.load<u32>(global+0x2c8)==key.type,actual);
        }
        if(key!=previous) return cpu.forward(k.original);
        ++k.units;
        return key.type;
    }
    if(name=="native.tile") {
        if(!verifyAll && !u32(e) && !u32(cpu.arg(5)) && directTile(cpu,a,u32(b),u32(c),u32(d))) {
            ++k.units;
            return cpu.forward(0x30d00d28);
        }
        return cpu.forward(k.original);
    }
    if(name=="native.page") {
        if(!verifyAll && outsideGrid(cpu,a,int(b),int(c))) {++k.units;return 0;}
        return cpu.forward(k.original);
    }
    if(name=="native.groups") {
        StateGroups groups;
        if(!groups.collect(cpu,a)) return cpu.forward(k.original);
        k.units+=groups.links.size();
        if(checking) {
            const auto actual=original();
            return checked(groups.compare(cpu,a),actual);
        }
        groups.apply(cpu,a);
        return 0;
    }
    if(name=="native.radius") {
        const auto p=trianglePoints(cpu,a);
        Point center;
        float radius=0;
        for(unsigned i=0;i<3;++i)
            center[i]=((p[0][i]+p[1][i])+p[2][i])*(1.f/3.f);
        for(auto& point:p) {
            const auto x=point[0]-center[0],y=point[1]-center[1],z=point[2]-center[2];
            const float r=std::fma(z,z,std::fma(y,y,x*x));
            if(!std::isfinite(r)) return cpu.forward(k.original);
            radius=std::max(radius,r);
        }
        ++k.units;
        auto bits=std::bit_cast<u32>(radius);
        if(checking) {
            const auto actual=original();
            cpu.set(UC_ARM64_REG_S0,cpu.lastScalar);
            return checked(cpu.lastScalar==bits && (!b || cpu.equalsBytes(b,raw(center))),actual);
        }
        if(b) cpu.put(b,raw(center));
        cpu.set(UC_ARM64_REG_S0,bits);
        return 0;
    }
    if(name=="native.scale" || name=="native.offset") {
        const bool scale=name=="native.scale";
        SpriteLayout result;
        try {if(!result.compute(cpu,scale,b,u32(c))) return cpu.forward(k.original);}
        catch(const std::runtime_error&) {return cpu.forward(k.original);}
        const auto dst=cpu.reg(UC_ARM64_REG_X8);
        const auto bytes=raw(result.value).first(scale?12:8);
        ++k.units;
        if(checking) {
            const auto actual=original();
            return checked(cpu.equalsBytes(dst,bytes),actual);
        }
        cpu.put(dst,bytes);
        return dst;
    }
    if(name=="native.rect") {
        FrameRect result;
        try {if(!result.get(cpu,a,u32(b),u32(c))) return cpu.forward(k.original);}
        catch(const std::runtime_error&) {return cpu.forward(k.original);}
        std::array<u64,4> ptr={d,e,cpu.arg(5),cpu.arg(6)};
        ++k.units;
        if(checking) {
            const auto actual=cpu.call(k.original,{a,b,c,d,e,ptr[2],ptr[3]});
            bool eq=actual==1;
            for(int i=0;i<4;++i) eq=eq && cpu.load<u32>(ptr[i])==result.out[i];
            return checked(eq,actual);
        }
        for(int i=0;i<4;++i) cpu.store<u32>(ptr[i],result.out[i]);
        return 1;
    }
    if(name=="native.pcm16") {
        const auto n=u32(d);
        if(!n || n>2304 || (b<c+4ull*n && c<b+2ull*n)) return cpu.forward(k.original);
        std::array<float,2304> input;
        std::array<std::int16_t,2304> output;
        cpu.get(c,{reinterpret_cast<u8*>(input.data()),4ull*n});
        // FCVTZS #15 truncates toward zero, then the ARM routine saturates
        // to signed 16-bit PCM. Leave non-finite data to the original.
        for(u32 i=0;i<n;++i) {
            float v=input[i];
            if(!std::isfinite(v)) return cpu.forward(k.original);
            output[i]=std::int16_t(std::clamp(v*32768.f,-32768.f,32767.f));
        }
        const auto bytes=raw(output).first(2ull*n);
        k.units+=n;
        if(checking) {
            auto actual=original();
            return checked(cpu.equalsBytes(b,bytes),actual);
        }
        cpu.put(b,bytes);
        return a;
    }
    if(name=="native.intern") {
        // No other thread can mutate this map while executing this service.
        // If an ARM thread currently holds the game's DB lock, let the guest
        // handle contention normally, including any cooperative wait.
        const auto lock=cpu.load<u64>(0x31999c88);
        if(auto it=mutexes.find(lock);it!=mutexes.end() && it->second.depth) return cpu.forward(k.original);
        Interned hit;
        try {if(!hit.lookup(cpu,a,b)) return cpu.forward(k.original);}
        catch(const std::runtime_error&) {return cpu.forward(k.original);}
        const auto sizeOut=cpu.arg(5);
        ++k.units;
        if(checking) {
            auto actual=original();
            return checked(cpu.load<u64>(c)==hit.canonical && cpu.load<u64>(d)==hit.spelling &&
                cpu.load<u64>(e)==hit.ref && cpu.load<u32>(hit.ref)==hit.next &&
                cpu.load<u32>(sizeOut)==hit.length,actual);
        }
        cpu.store<u32>(sizeOut,hit.length);
        cpu.store<u32>(hit.ref,hit.next);
        cpu.store<u64>(e,hit.ref);cpu.store<u64>(c,hit.canonical);cpu.store<u64>(d,hit.spelling);
        return 0;
    }
    if(name=="native.assign") {
        if(a==b) return a;
        const auto src=cpu.load<std::array<u8,28>>(b);
        const auto add=read<u64>(src,16),drop=cpu.load<u64>(a+16);
        const u32 inc=add?cpu.load<u32>(add)+u32(add!=drop):0;
        const u32 dec=drop?cpu.load<u32>(drop)-u32(add!=drop):0;
        if((drop && !dec) || (add && !inc)) return cpu.forward(k.original);
        ++k.units;
        if(checking) {
            auto actual=original();
            return checked(actual==a && cpu.equalsBytes(a,src) && (!add || cpu.load<u32>(add)==inc) &&
                           (!drop || cpu.load<u32>(drop)==dec),actual);
        }
        if(add && add!=drop) cpu.store<u32>(add,inc);
        if(drop && add!=drop) cpu.store<u32>(drop,dec);
        cpu.put(a,src);
        return a;
    }
    if(name=="native.matrix") {
        Matrix result{};
        const auto left=cpu.load<Matrix>(b),right=cpu.load<Matrix>(c);
        matrixProduct(result.data(),left.data(),right.data());
        ++k.units;
        if(checking) {
            auto actual=original();
            return checked(cpu.equalsBytes(a,raw(result)),actual);
        }
        cpu.put(a,raw(result));
        return 0;
    }
    if(name=="native.skin") {
        Skin skin;
        try {skin.compute(cpu,a,u32(e));}
        catch(const std::runtime_error& error) {fallback(error.what());return cpu.forward(k.original);}
        const std::array<u64,3> dst{b,c,d};
        k.units+=u32(e);
        if(checking) {
            auto actual=original();
            return checked(skin.verify(cpu,dst),actual);
        }
        skin.commit(cpu,dst);
        return 0;
    }
    if(name=="native.audio") {
        if(!dsp) dsp=std::make_shared<Dsp>(cpu,0x30000000);
        try {dsp->run(cpu,a,u32(c));}
        catch(const std::runtime_error& error) {fallback(error.what());return cpu.forward(k.original);}
        k.units+=1152ull*u32(c);
        if(checking) {
            auto actual=original();
            return checked(dsp->output(cpu,a,b,u32(c),true),actual);
        }
        dsp->output(cpu,a,b,u32(c),false);
        return 0;
    }

    u64 result{};
    if(name=="native.icmp") result=cpu.compareAscii(a,b);
    else if(name=="native.bidi") result=bidiType(cpu,u32(a));
    else if(name=="native.glyph") {
        const auto mode=cpu.load<u32>(a+0x38);
        if(mode>8 || (!mode && cpu.load<u8>(a+0x3c)) || u32(b)>65535) return cpu.forward(k.original);
        result=mapGlyph(cpu,mode,u32(b));
    }
    else if(name=="native.stringid") result=stringId(cpu,b);
    else if(name=="native.substring") result=findText(cpu,a,b);
    else try {
        if(name=="native.retire") {
            if(!allMeshesCurrent(cpu,a,u32(b))) return cpu.forward(k.original);
            result=0;
        }
        else if(name=="native.bounds") {
            result=triangleBox(trianglePoints(cpu,a),cpu.load<Box>(b+12));
        }
        else if(name=="native.contained" || name=="native.contains") {
            result=encloses(trianglePoints(cpu,a),cpu.load<Box>(b+12),name=="native.contains");
        }
        else if(name=="native.polygon") result=insidePolygon(cpu,a);
        else if(name=="native.template") result=templateById(cpu,a,u32(b));
        else if(name=="native.zip") result=findEntry(cpu,a,u32(b),c);
        else if(name=="native.state") result=findState(cpu,a,b);
        else throw std::runtime_error("unknown kernel");
    } catch(const std::runtime_error& error) {fallback(error.what());return cpu.forward(k.original);}
    ++k.units;
    if(!checking) return result;
    const auto actual=original();
    return checked(result==actual,actual);
}
void Android::logKernels() {
    for(const auto& [key,n]:recordKinds) if(n>=20)
        std::cout<<format("RECORD_KIND site={:x} kind={} flags={} n={}\n",key[0],key[1],key[2],n);
    std::cout<<format("RECORD_SCALAR sets={} set_checks={} erases={} erase_checks={}\n",scalarSet.hits,scalarSet.checks,scalarErase.hits,scalarErase.checks);
    ContactBatch::count.report();
    auto& s=sceneBatch;
    std::cout<<format("SCENE frames={} jobs={} other_thread={} hits={} changed={}\n",s.frames,s.jobs,s.other,s.hits,s.changed);
    std::cout<<format("SCENE_GATHER parallel={} off_thread={} verified={} invalid={} prepare_ms={:.3f}\n",
        s.gathered,s.offThread,s.verified,s.invalid,s.prepareNs*1e-6);
    recordBatch.report();
    arc::report();
    std::cout<<format("SAVE batches={} jobs={} other_thread={} bytes={}\n",saves.batches,saves.pieces,saves.other,saves.bytes);
    if(decoder) {
        auto& d=*decoder;
        d.close();
        std::cout<<format("DECODER jobs={} parked={} serial={} busy={} stale={} sv7={} sv8={} bytes={} work_us={} a64_samples={} overlapping={} stereo={}\n",
            d.jobs,d.parked,d.serial,d.other,d.discarded,d.seven,d.eight,d.bytesRead,d.vmMicros,
            d.vm.workerSamples,d.vm.concurrentSamples,d.synth->stereoBlocks);
    }
    if(dsp) std::cout<<format("DSP stereo_worker_blocks={}\n",dsp->stereoBlocks);
    for(const auto& [name,k]:kernels)
        std::cout<<format("KERNEL {} calls={} checks={} units={} disabled={}\n",name,k.calls,k.checks,k.units,k.disabled);
}
}

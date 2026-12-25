// Precompile the material subset in the verified main OBB. Workers own the
// source text, parser and FXC blobs. GLES names and linked program tables
// stay on the render thread. No on-disk shader cache.
class ShaderJobs {
    using Stage=glsl::Stage;
    struct Source {u32 type;string text;};
    struct Entry {std::shared_ptr<const Stage> stage;bool prepared=false;};
    std::map<string,Entry,std::less<>> cache;
    std::vector<Source> work;
    std::mutex lock;
    std::atomic<size_t> next{};
    std::atomic<u64> built{},failed{},workerNs{};
    u64 hits{},ready{},misses{},checks{},foregroundNs{},cachedBytes{};
    bool enabled=false,verify=false;
    size_t workers{};
    // Last member so unwinding a partially constructed pool joins workers
    // before any of the data they use is destroyed.
    std::vector<std::jthread> pool;

    static string key(u32 type,string_view source) {
        // The parser consumes precisely these tokens. Newlines, comments
        // and unused macro definitions may differ between XML and GLES.
        string id(1,type==0x8b31?'v':'p');
        for(const auto& word:glsl::preprocess(source)) {
            id.append(word);
            id.push_back('\0');
        }
        return id;
    }
    static bool equal(const Stage& a,const Stage& b) {
        return a.type==b.type && a.bufferSize==b.bufferSize && a.active==b.active &&
            a.attributes==b.attributes && a.samplers==b.samplers && a.uniforms==b.uniforms &&
            a.inputs==b.inputs && a.outputs==b.outputs &&
            a.bytecode->GetBufferSize()==b.bytecode->GetBufferSize() &&
            !std::memcmp(a.bytecode->GetBufferPointer(),b.bytecode->GetBufferPointer(),
                         a.bytecode->GetBufferSize());
    }
    void publish(const string& id,const Stage& s,bool background) {
        auto copy=std::make_shared<Stage>(s);
        string{}.swap(copy->source);
        const u64 bytes=id.size()+s.bytecode->GetBufferSize();
        std::lock_guard guard(lock);
        if(bytes+cachedBytes>(16u<<20) || (cache.size()>=512 && !cache.contains(id))) return;
        auto& value=cache[id];
        if(value.stage) return;
        value={std::move(copy),background};
        cachedBytes+=bytes;
    }
    void execute(std::stop_token stop) noexcept {
        glsl::preparing=true;
        while(!stop.stop_requested()) {
            const auto i=next.fetch_add(1);
            if(i>=work.size()) break;
            const auto begin=Perf::Clock::now();
            try {
                Stage stage;
                stage.type=work[i].type;
                stage.source=std::move(work[i].text);
                const auto id=key(stage.type,stage.source);
                bool own=false;
                {
                    std::lock_guard guard(lock);
                    if(cache.size()<512) own=cache.try_emplace(id).second;
                }
                if(own) {
                    stage.compile();
                    publish(id,stage,true);
                    ++built;
                }
            } catch(...) {
                // Speculative work cannot make a valid game shader fail.
                // On a miss its actual source will be compiled synchronously.
                ++failed;
            }
            workerNs+=Perf::elapsed(begin);
        }
    }
public:
    void start(Bytes main,bool wait) {
        const auto option=hostOption("SG_SHADER_JOBS");
        verify=option=="verify";
        if(option=="off") return;
        const Zip archive(main);
        size_t inputBytes=0;
        for(const auto& path:archive.paths()) {
            if(!path.starts_with("shaders/") || !path.ends_with(".xml")) continue;
            const auto raw=archive.stored(path);
            string_view xml(reinterpret_cast<const char*>(raw.data()),raw.size());
            while(xml.find("<![CDATA[")!=string_view::npos) {
                std::array<string_view,2> pair;
                for(auto& body:pair) {
                    const auto pos=xml.find("<![CDATA[");
                    require(pos!=string_view::npos,"material stage missing");
                    xml.remove_prefix(pos+9);
                    const auto end=xml.find("]]>");
                    require(end!=string_view::npos,"unterminated material stage");
                    body=xml.substr(0,end);
                    xml.remove_prefix(end+3);
                }
                auto enqueue=[&](string defines) {
                    const string prefix=(defines.empty()?"#define BASE_FLAVOR 1\n#define IS_FLAVOR 0\n":
                        "#define BASE_FLAVOR 0\n#define IS_FLAVOR 1\n")+defines;
                    for(unsigned i=0;i<2;++i) {
                        inputBytes+=prefix.size()+pair[i].size();
                        require(inputBytes<=(8u<<20) && work.size()<512,"material preparation budget");
                        work.push_back({i?0x8b30u:0x8b31u,prefix+string(pair[i])});
                    }
                };
                auto uses=[&](string_view k) {
                    return pair[0].find(k)!=string_view::npos || pair[1].find(k)!=string_view::npos;
                };
                enqueue({});
                if(uses("DU_inMeshLod")) for(unsigned i=1;i<=8;++i)
                    enqueue(format("#define DU_inMeshLod {}\n",i));
                if(uses("DU_inShaderLod")) for(unsigned lod:{1u,2u}) for(unsigned rim:{0u,1u})
                    enqueue(format("#define DU_inShaderLod {}\n#define DU_inRimLightEnabled {}\n",lod,rim));
                if(uses("DU_inVision")) for(unsigned i:{0u,1u})
                    enqueue(format("#define DU_inVision {}\n",i));
            }
        }
        workers=std::clamp(std::thread::hardware_concurrency()/3,1u,4u);
        enabled=true;
        for(size_t i=0;i<workers;++i)
            pool.emplace_back([this](std::stop_token stop){execute(stop);});
        if(wait) for(auto& t:pool) t.join();
    }
    void compile(Stage& stage) {
        Perf::Timer timer(&foregroundNs);
        if(!enabled) {++misses;stage.compile();return;}
        const auto id=key(stage.type,stage.source);
        Entry match;
        {
            std::lock_guard guard(lock);
            if(auto it=cache.find(id);it!=cache.end()) match=it->second;
        }
        if(!match.stage) {
            ++misses;
            stage.compile();
            publish(id,stage,false);
            return;
        }
        if(verify) {
            stage.compile();
            require(equal(*match.stage,stage),"shader worker bytecode or reflection mismatch");
            ++checks;
        }
        // Preserve raw shader text for the linker's varying rematch and the
        // program's material checks. Removal is per GLES object, never cached.
        auto source=std::move(stage.source);
        const auto removed=stage.removed;
        stage=*match.stage;
        stage.source=std::move(source);
        stage.removed=removed;
        ++hits;
        ready+=match.prepared;
    }
    void finish() {
        for(auto& t:pool) t.request_stop();
        pool.clear();
        if(hits || misses || workers) std::cout<<format(
            "SHADER_JOBS threads={} sources={} compiled={} failed={} hits={} worker_hits={} misses={} checks={} bytes={} worker_ms={:.3f} owner_ms={:.3f}\n",
            workers,work.size(),built.load(),failed.load(),hits,ready,misses,checks,cachedBytes,
            workerNs.load()*1e-6,foregroundNs*1e-6);
    }
};

// Model::UnloadUnusedData is normally a read-only scan. If any release
// would run, delegate the ENTIRE original iteration before changing state.
static bool allMeshesCurrent(const Cpu& cpu,u64 model,u32 age) {
    const auto base=cpu.load<u64>(model+0x50);
    if(!base) return true;
    auto range=cpu.load<std::array<u64,2>>(base+0xf8);
    auto bytes=range[1]-range[0];
    if(bytes>40*4096 || bytes%40) return false;
    if(!bytes) return true;
    auto system=cpu.load<u64>(cpu.load<u64>(0x3199b600));
    if(!system) return false;
    const auto frame=cpu.load<u32>(cpu.load<u64>(system+8)+0x4c);
    const auto meshes=cpu.load<u64>(model+0x98);
    for(u64 i=0;i<bytes/40;++i) {
        auto entry=cpu.load<u64>(meshes+8*i);
        if(!entry) continue;
        auto instances=cpu.load<std::array<u64,6>>(entry+0x38);
        for(auto m:instances) if(m) {
            const auto count=cpu.load<u32>(cpu.load<u64>(m+16)+24);
            if(count>4096) return false;
            auto jobs=cpu.load<u64>(m+0x48);
            for(u32 j=0;j<count;++j,jobs+=48) {
                const auto last=cpu.load<u32>(jobs+40);
                if(std::int32_t(frame-last)>=std::int32_t(age) && cpu.load<u64>(jobs+24)) return false;
            }
        }
    }
    return true;
}
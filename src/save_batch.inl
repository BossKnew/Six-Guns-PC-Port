// Exact forward operation used by the game's existing save writer.
// The guest prepares the buffer (including any padding) and supplies all
// parameters. Do not change its reader, serialized bytes or validation.
struct SaveBatch {
    using Block=std::array<u32,2>;
    using Params=std::array<u32,4>;
    static Block encode(Block in,const Params& p) noexcept {
        auto [v,w]=in;
        u32 sum=0;
        for(unsigned i=0;i<32;++i) {
            sum+=0x9e3779b9u;
            v+=((w<<4)+p[0])^(w+sum)^((w>>5)+p[1]);
            w+=((v<<4)+p[2])^(v+sum)^((v>>5)+p[3]);
        }
        return {v,w};
    }
    u64 batches{},pieces{},other{},bytes{};
    std::vector<Block> blocks;
    bool run(Cpu& cpu,u64 addr,u64 params,u64& result) {
        // Only enter on the first iteration of the immutable writer loop.
        if(cpu.reg(UC_ARM64_REG_LR)!=0x3128db58 || cpu.reg(UC_ARM64_REG_X21) ||
           cpu.reg(UC_ARM64_REG_X20)!=params) return false;
        const auto base=cpu.reg(UC_ARM64_REG_X19);
        const u8 flags=cpu.load<u8>(base);
        const u64 n=flags&1?cpu.load<u64>(base+8):flags>>1;
        if(n<8 || n%8 || n>(8u<<20) || (!(flags&1) && n>22) ||
           (flags&1?cpu.load<u64>(base+16):base+1)!=addr ||
           (params<addr+n && addr<params+sizeof(Params))) return false;
        auto p=cpu.load<Params>(params);
        blocks.resize(n/sizeof(Block));
        fetchArray(cpu,addr,blocks);
        const auto owner=std::this_thread::get_id();
        struct Piece {size_t begin,end;bool helper;};
        std::array<Piece,12> tasks{};
        const size_t count=std::min(tasks.size(),1+blocks.size()/512);
        for(size_t i=0;i<count;++i) tasks[i]={i*blocks.size()/count,(i+1)*blocks.size()/count};
        auto work=[&](Piece& task) noexcept {
            task.helper=std::this_thread::get_id()!=owner;
            for(size_t i=task.begin;i<task.end;++i) blocks[i]=encode(blocks[i],p);
        };
        if(count>1) std::for_each(std::execution::par,tasks.begin(),tasks.begin()+count,work);
        else work(tasks[0]);
        for(const auto& task:tasks) other+=task.helper;
        pieces+=count;++batches;bytes+=n;
        cpu.put(addr,raw(blocks));
        // Return through the original loop latch and epilogue.
        cpu.set(UC_ARM64_REG_X21,n-8);
        result=addr+n-8;
        return true;
    }
};
static thread_local SaveBatch saves;

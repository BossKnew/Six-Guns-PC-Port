#pragma once
#include "base.hpp"
#include <chrono>
namespace sg {
// Render thread only. Counters are inclusive and may overlap (e.g. GL and fence).
struct Perf {
    using Clock=std::chrono::steady_clock;
    u64 armNs{},leafNs{},submitNs{},gpuNs{},waitNs{},presentNs{},sleepNs{},scheduleNs{},imports{},runs{},submits{},slices{},switches{};
    u64 instructions{};
    std::map<u64,u32> hot;
    struct Gate {u64 count{},ns{};};
    std::map<string,Gate,std::less<>> gates;
    // Sparse stall diagnostics, independent of expensive per-service tracing.
    static inline thread_local u64 fenceNs=0,swapNs=0,peerNs=0;
    struct RenderCosts {
        u64 texture{},upload{},decode{},pipeline{},replayWait{},font{};
        string fields() const {
            return format(" texture_ms={:.3f} upload_ms={:.3f} decode_ms={:.3f} pso_ms={:.3f} replay_wait_ms={:.3f} font_ms={:.3f}",
                texture*1e-6,upload*1e-6,decode*1e-6,pipeline*1e-6,replayWait*1e-6,font*1e-6);
        }
    };
    static thread_local RenderCosts render;
    static inline thread_local bool verbose=true;
    static inline thread_local Perf* active=nullptr;
    static u64 elapsed(Clock::time_point start) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
    }
    struct Timer {
        u64* counter;
        Clock::time_point start;
        explicit Timer(u64* c):counter(c) {if(c) start=Clock::now();}
        ~Timer() {if(counter) *counter+=elapsed(start);}
    };
};
inline thread_local Perf::RenderCosts Perf::render{};
}

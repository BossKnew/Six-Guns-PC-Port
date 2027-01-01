#include "android.hpp"
#include "performance.hpp"
#include <windows.h>

namespace sg {
namespace {
constexpr u64 pool=0x120000000ull,stride=0x1000000ull;
constexpr u32 slots=48;
}
void Android::detachEnv() {
    for(auto& frame:locals) for(auto ref:frame) refs.erase(ref);
    locals.clear();locals.resize(1);
    pendingException.reset();
    env=0;
}

u64 Android::spawn(u64 out,u64 attr,u64 entry,u64 arg) {
    require(out && entry && !(entry&3),"invalid pthread_create arguments");
    u64 stackSize=0x200000;
    bool detached=false;
    if(attr) {
        const auto flags=cpu.load<u32>(attr);
        stackSize=cpu.load<u64>(attr+16);
        if((flags&~1u) || cpu.load<u64>(attr+8) || cpu.load<u64>(attr+24)>65536 ||
           cpu.load<u64>(attr+32) || stackSize<16384 || stackSize>0x800000)
            throw Unsupported("unsupported pthread attributes");
        stackSize=up(stackSize,4096);
        detached=(flags&1)!=0;
    }
    u64 id=0;
    for(u32 i=0;i<slots;++i) {
        u64 candidate=pool+i*stride+0x200;
        if(!tasks.contains(candidate)) {id=candidate;break;}
    }
    if(!id) return 11;
    auto& t=tasks.try_emplace(id).first->second;
    t.tls=id-0x200;
    t.stack=t.tls+0x20000; // leave an unmapped guard below each stack
    t.stackSize=stackSize;
    t.detached=detached;
    t.entry=entry;t.argument=arg;
    cpu.map(t.tls,0x10000);
    cpu.map(t.stack,t.stackSize);
    cpu.store<u64>(t.tls+0x8028,cpu.load<u64>(Cpu::tls+0x8028));
    cpu.store<u64>(t.tls+0x8008,id);
    cpu.store<u64>(out,id);
    ++created;
    std::cout<<format("SCHED create parent={:#x} tid={:#x} entry={:#x} stack={:#x} tp={:#x} bytes={} detached={}\n",
                     running,id,entry,t.stack,t.tls+0x8000,t.stackSize,t.detached);
    cpu.scheduling=true;
    cpu.yield();
    return 0;
}

u64 Android::park(Wait reason,u64 key,u64 deadline,bool retry) {
    auto& t=tasks.at(running);
    require(t.waiting==Wait::Ready,"thread already waiting");
    t.waiting=reason;t.waitKey=key;t.deadline=deadline;t.timedOut=false;
    static constexpr string_view names[]{"ready","mutex","join","epoll","condition","sleep","stopped","decode"};
    if(switched<60) std::cout<<format("SCHED park tid={:#x} reason={} key={:#x}\n",running,names[int(reason)],key);
    ++counts[format("scheduler.wait.{}",names[int(reason)])];
    cpu.scheduling=true;
    cpu.yield(retry);
    return 0;
}

// Context switches happen between guest runs, outside Windows and JNI calls.
bool Android::schedule(bool finished) {
    auto* perf=Perf::active;
    if(perf) ++perf->slices;
    Perf::Timer timing(perf?&perf->scheduleNs:nullptr);
    if(finished && (running==mainId || running==cpu.activeOwner())) return false;
    if(finished) require(!cpu.ownsCall(running),"exiting thread owns active call");
    auto& current=tasks.at(running);
    if(finished) {
        current.result=cpu.arg(0);
        for(int pass=0;pass<4;++pass) {
            bool more=false;
            for(const auto [key,value]:std::map<u32,u64>(current.values)) {
                if(!value || !tlsDestructors.contains(key) || !tlsDestructors.at(key)) continue;
                current.values[key]=0;
                cpu.call(tlsDestructors.at(key),{value});
                more=true;
            }
            if(!more) break;
        }
        if(env) detachEnv();
        current.waiting=Wait::Stopped;
        ++exited;
        std::cout<<format("SCHED exit tid={:#x} result={:#x}\n",running,current.result);
    }
    auto ready=[&](Task& t,u64 now) {
        bool wake=false;
        switch(t.waiting) {
        case Wait::Stopped:return false;
        case Wait::Decode:wake=decoderReady();break;
        case Wait::Ready:return true;
        case Wait::Mutex:wake=!mutexes.contains(t.waitKey) || !mutexes.at(t.waitKey).depth;break;
        case Wait::Join:wake=!tasks.contains(t.waitKey) || tasks.at(t.waitKey).waiting==Wait::Stopped;break;
        case Wait::Event:
            if(!pollers.contains(t.waitKey)) wake=true;
            else for(const auto& [fd,watch]:pollers.at(t.waitKey)) {
                auto value=eventCounters.at(fd);
                u32 bits=watch.mask&((value?1u:0u)|(value<UINT64_MAX-1?4u:0u));
                if(watch.mask&0x80000000u) bits&=~watch.delivered;
                if(bits) {wake=true;break;}
            }
            break;
        case Wait::Sleep:case Wait::Condition:break;
        }
        if(!wake && t.deadline && now>=t.deadline) {
            t.timedOut=t.waiting!=Wait::Sleep;
            wake=true;
        }
        if(wake) {t.waiting=Wait::Ready;t.deadline=0;}
        return wake;
    };
    auto next=tasks.find(running);
    for(;;) {
        u64 now=GetTickCount64(),earliest=UINT64_MAX;
        bool found=false;
        for(size_t i=0;i<tasks.size();++i) {
            if(++next==tasks.end()) next=tasks.begin();
            if(cpu.isPinnedBelow(next->first)) continue;
            auto& task=next->second;
            // Sleep resumes past the timer service. Mutex and condition
            // retries must first re-enter the serialized service path.
            if(ready(task,now)) {found=true;break;}
            if(task.deadline) earliest=std::min(earliest,task.deadline);
        }
        if(found) break;
        if(std::ranges::any_of(tasks,[&](const auto& t){
            return !cpu.isPinnedBelow(t.first) && t.second.waiting==Wait::Decode;
        })) {
            waitDecoder();
            continue;
        }
        if(earliest==UINT64_MAX) throw Unsupported("guest deadlock: no runnable thread or timer");
        if(earliest>now+5000) throw Unsupported("guest idle wait longer than five seconds");
        Perf::Timer paused(perf?&perf->sleepNs:nullptr);
        Sleep(DWORD(earliest-now));
    }
    if(next->first==running) {
        if(tasks.size()==1) cpu.scheduling=false;
        return false;
    }
    if(perf) ++perf->switches;
    auto& to=next->second;
    auto swapJni=[&](Task& t) {
        locals.swap(t.frames);
        pendingException.swap(t.exception);
        std::swap(env,t.jniEnv);
    };
    swapJni(current);swapJni(to);
    const auto previous=running;
    running=next->first;
    tlsBase=to.tls;
    cpu.switchTo(current.registers,to.registers,to.entry,to.argument,to.stack+to.stackSize-256,to.tls);
    ++switched;
    if(!to.started || switched<=24)
        std::cout<<format("SCHED switch from={:#x} to={:#x} pc={:#x} sp={:#x} tp={:#x}\n",
           previous,running,cpu.reg(UC_ARM64_REG_PC),cpu.reg(UC_ARM64_REG_SP),cpu.reg(UC_ARM64_REG_TPIDR_EL0));
    require(cpu.reg(UC_ARM64_REG_TPIDR_EL0)==tlsBase+0x8000,"incorrect worker TLS after restore");
    to.started=true;
    if(finished) {
        cpu.release(current.stack,current.stackSize);
        cpu.release(current.tls,0x10000);
        current.registers={};
        if(current.detached) tasks.erase(previous);
        cpu.scheduling=tasks.size()>1;
    }
    return true;
}

}

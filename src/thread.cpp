#include "android.hpp"
#include <windows.h>

namespace sg {
// Synchronization happens at guest import boundaries on the shared virtual CPU.
u64 Android::threadCall(const string& name) {
    auto a=cpu.arg(0),b=cpu.arg(1);
    auto& task=tasks.at(running);
    auto error=[&](u32 code) {cpu.store<u32>(tlsBase+0x100,code);return ~0ull;};
    if(name=="epoll_create1") {
        if(u32(a)&~0x80000u) return error(22);
        require(pollers.size()<32,"poller limit");
        auto fd=nextFd++;
        pollers.try_emplace(fd);
        return fd;
    }
    if(name=="close" && pollers.erase(a)) return 0;
    if(name=="epoll_ctl") {
        const auto fd=cpu.arg(2),event=cpu.arg(3);
        if(!pollers.contains(a)) return error(9);
        if(!eventCounters.contains(fd)) throw Unsupported(format("epoll unsupported descriptor {}",fd));
        auto& watches=pollers.at(a);
        if(b==2) return watches.erase(fd)?0:error(2);
        if(b!=1 && b!=3) return error(22);
        if(b==1 && watches.contains(fd)) return error(17);
        if(b==3 && !watches.contains(fd)) return error(2);
        const auto mask=cpu.load<u32>(event);
        if(mask&~0x8000001du) throw Unsupported(format("epoll mask {:#x}",mask));
        watches[fd]={mask,cpu.load<u64>(event+8)};
        std::cout<<format("THREAD epoll watch fd={} mask={:#x}\n",fd,mask);
        return 0;
    }
    if(name=="epoll_wait") {
        if(!pollers.contains(a)) return error(9);
        const auto limit=u32(cpu.arg(2));
        if(!limit || limit>INT32_MAX) return error(22);
        u32 count=0;
        for(auto& [fd,watch]:pollers.at(a)) {
            const auto value=eventCounters.at(fd);
            u32 ready=watch.mask&((value?1u:0u)|(value<UINT64_MAX-1?4u:0u));
            if(watch.mask&0x80000000u) ready&=~watch.delivered;
            if(!ready) continue;
            // bionic arm64 epoll_event is 16 bytes with the data field at offset 8.
            const auto address=b+16ull*count;
            cpu.store<u64>(address,ready);
            cpu.store<u64>(address+8,watch.data);
            watch.delivered|=ready;
            if(++count==limit) break;
        }
        if(task.timedOut) {task.timedOut=false;return count;}
        const auto timeout=std::int32_t(cpu.arg(3));
        if(!count && timeout) return park(Wait::Event,a,timeout<0?0:GetTickCount64()+timeout);
        return count;
    }
    if(name=="eventfd") {
        // The offline engine requests non-blocking, non-semaphore event counters.
        if((u32(b)&~0x80000u)!=0x800) throw Unsupported(format("eventfd flags {:#x}",u32(b)));
        require(eventCounters.size()<64,"event counter limit");
        const auto fd=nextFd++;
        eventCounters[fd]=u32(a);
        std::cout<<format("THREAD eventfd={} nonblocking initial={}\n",fd,u32(a));
        return fd;
    }
    if(name=="read" || name=="write" || name=="close") {
        auto& counter=eventCounters.at(a);
        if(name=="close") {
            for(auto& [_,watches]:pollers) watches.erase(a);
            eventCounters.erase(a);return 0;
        }
        if(cpu.arg(2)<8) return error(22);
        if(name=="read") {
            if(!counter) return error(11);
            cpu.store<u64>(b,counter);
            counter=0;
        } else {
            const auto n=cpu.load<u64>(b);
            if(n==UINT64_MAX) return error(22);
            if(n>UINT64_MAX-1-counter) return error(11);
            counter+=n;
        }
        for(auto& [_,watches]:pollers) if(watches.contains(a)) watches.at(a).delivered=0;
        return 8;
    }
    if(name=="pthread_create") return spawn(a,b,cpu.arg(2),cpu.arg(3));
    // bionic LP64 pthread_attr_t. Only guest stack sizes and detach state are configurable.
    if(name=="pthread_attr_init") {
        cpu.put(a,Buffer(56));
        cpu.store<u64>(a+16,0x200000);
        cpu.store<u64>(a+24,4096);
        return 0;
    }
    if(name=="pthread_attr_destroy") {cpu.put(a,Buffer(56,0x42));return 0;}
    if(name=="pthread_attr_setstacksize") {
        if(b<16384 || b>0x800000) return 22;
        cpu.store<u64>(a+16,b);
        return 0;
    }
    if(name=="pthread_attr_setdetachstate") {
        if(u32(b)>1) return 22;
        cpu.store<u32>(a,(cpu.load<u32>(a)&~1u)|u32(b));
        return 0;
    }
    if(name=="sched_get_priority_min" || name=="sched_get_priority_max") {
        if(a==0) return 0;
        if(a==1 || a==2) return name.ends_with("_min")?1:99;
        return error(22);
    }
    if(name=="pthread_getschedparam" || name=="pthread_setschedparam") {
        if(!tasks.contains(a) || tasks.at(a).waiting==Wait::Stopped) return 3;
        if(name=="pthread_getschedparam") {
            cpu.store<u32>(b,0); // SCHED_OTHER, normal priority
            cpu.store<u32>(cpu.arg(2),0);
            return 0;
        }
        // The guest has no real-time priority privilege.
        if(b==1 || b==2) return 1;
        return b || cpu.load<u32>(cpu.arg(2))?22:0;
    }
    if(name=="pthread_exit") {
        require(running!=mainId && !cpu.ownsCall(running),"invalid worker exit");
        cpu.exitWorker();
        return a;
    }
    if(name=="pthread_join" || name=="pthread_detach") {
        auto it=tasks.find(a);
        if(it==tasks.end()) return 3;
        auto& target=it->second;
        if(target.detached) return 22;
        if(name=="pthread_join") {
            if(a==running) return 35;
            if(target.waiting!=Wait::Stopped) return park(Wait::Join,a);
            if(b) cpu.store<u64>(b,target.result);
        } else if(target.waiting!=Wait::Stopped) {
            target.detached=true;return 0;
        }
        tasks.erase(it);
        cpu.scheduling=tasks.size()>1;
        return 0;
    }
    if(name=="sched_yield") {if(cpu.scheduling) cpu.yield();return 0;}
    if(name=="gettid") return 1000+(running==mainId?0:1+((running-0x120000000ull)>>24));
    if(name=="pthread_setname_np") {
        if(!tasks.contains(a)) return 3;
        auto s=cpu.text(b,256);
        if(s.size()>15) return 34;
        tasks.at(a).name=s;
        std::cout<<format("SCHED name tid={:#x} name={}\n",a,s);
        return 0;
    }
    if(name=="usleep" || name=="nanosleep") {
        u64 ms=(u32(a)+999ull)/1000;
        if(name=="nanosleep") {
            const u64 sec=cpu.load<u64>(a),ns=cpu.load<u64>(a+8);
            if(sec>86400 || ns>=1000000000) return error(22);
            ms=sec*1000+(ns+999999)/1000000;
        }
        return park(Wait::Sleep,0,GetTickCount64()+ms,false);
    }
    constexpr u64 clockTicks=100;
    if(name=="sysconf" && a==6) return clockTicks;
    if(name=="times") {
        if(a) {
            FILETIME start{},end{},kernel{},user{};
            require(GetProcessTimes(GetCurrentProcess(),&start,&end,&kernel,&user),"process time query");
            auto ticks=[](FILETIME t){return ((u64(t.dwHighDateTime)<<32)|t.dwLowDateTime)/(10000000/clockTicks);};
            cpu.store<u64>(a,ticks(user));
            cpu.store<u64>(a+8,ticks(kernel));
            cpu.store<u64>(a+16,0); // No guest child processes.
            cpu.store<u64>(a+24,0);
        }
        return GetTickCount64()/(1000/clockTicks);
    }
    if(name=="pthread_self") return running;
    if(name=="pthread_equal") return a==b;
    if(name=="pthread_key_create") {
        if(nextKey>=128) return 11;
        cpu.store<u32>(a,nextKey);
        tlsDestructors[nextKey]=b;
        ++nextKey;
        return 0;
    }
    if(name=="pthread_key_delete") {
        if(!tlsDestructors.erase(u32(a))) return 22;
        for(auto& [_,t]:tasks) t.values.erase(u32(a));
        return 0;
    }
    if(name=="pthread_getspecific") return task.values.contains(u32(a))?task.values.at(u32(a)):0;
    if(name=="pthread_setspecific") {
        if(!tlsDestructors.contains(u32(a))) return 22;
        task.values[u32(a)]=b;
        return 0;
    }
    if(name=="pthread_once") {
        const auto state=cpu.load<u32>(a);
        if(state==2) return 0;
        if(state==1) {
            if(onceOwners.contains(a) && onceOwners.at(a)==running)
                throw Unsupported("recursive pthread_once deadlock");
            return park(Wait::Sleep,0,GetTickCount64()+1,true);
        }
        if(state!=0) throw Unsupported("corrupt pthread_once state");
        cpu.store<u32>(a,1);
        onceOwners[a]=running;
        struct ClearOnce {std::unordered_map<u64,u64>& map;u64 key;~ClearOnce(){map.erase(key);}} clear{onceOwners,a};
        cpu.call(b);
        cpu.store<u32>(a,2);
        return 0;
    }
    if(name=="pthread_mutexattr_init" || name=="pthread_mutexattr_destroy") {
        cpu.store<u32>(a,0);return 0;
    }
    if(name=="pthread_condattr_init" || name=="pthread_condattr_destroy") {
        cpu.store<u32>(a,0);return 0;
    }
    if(name=="pthread_condattr_setclock") {
        if(b>1) return 22;
        cpu.store<u32>(a,(cpu.load<u32>(a)&1u)|u32(b<<1));return 0;
    }
    if(name=="pthread_cond_init") {
        auto flags=b?cpu.load<u32>(b):0;
        if(flags>3) return 22;
        cpu.store<u32>(a,flags);
        return 0;
    }
    if(name=="pthread_cond_signal" || name=="pthread_cond_broadcast" || name=="pthread_cond_destroy") {
        for(auto& [_,t]:tasks) if(t.waiting==Wait::Condition && t.waitKey==a) {
            if(name=="pthread_cond_destroy") return 16;
            t.waiting=Wait::Ready;t.deadline=0;
            if(name=="pthread_cond_signal") break;
        }
        const auto state=cpu.load<u32>(a);
        if(state==0xffffffff) return 22;
        cpu.store<u32>(a,name=="pthread_cond_destroy"?0xffffffff:state+4);
        return 0;
    }
    if(name=="pthread_cond_wait" || name=="pthread_cond_timedwait") {
        auto& lock=mutexes.at(b);
        if(!task.cond) {
            if(lock.owner!=running || lock.depth!=1) return 1;
            u64 deadline=0;
            if(name=="pthread_cond_timedwait") {
                const auto ts=cpu.arg(2);
                u64 target=cpu.load<u64>(ts)*1000+(cpu.load<u64>(ts+8)+999999)/1000000;
                u64 now;
                if(cpu.load<u32>(a)&2) {
                    u64 ticks=0;QueryUnbiasedInterruptTimePrecise(&ticks);now=ticks/10000;
                } else {
                    FILETIME ft{};GetSystemTimePreciseAsFileTime(&ft);
                    now=(((u64(ft.dwHighDateTime)<<32)|ft.dwLowDateTime)-116444736000000000ull)/10000;
                }
                deadline=GetTickCount64()+(target>now?target-now:0);
            }
            task.cond=a;
            lock.owner=0;lock.depth=0;
            cpu.store<u16>(b,u16(lock.type<<14));
            return park(Wait::Condition,a,deadline);
        }
        require(task.cond==a,"condition wait mismatch");
        if(lock.depth) {
            bool timed=task.timedOut;
            park(Wait::Mutex,b);task.timedOut=timed;
            return 0;
        }
        lock.owner=running;lock.depth=1;
        cpu.store<u16>(b,u16((lock.type<<14)|1));
        task.cond=0;
        bool timed=task.timedOut;task.timedOut=false;
        return timed?110:0;
    }
    if(name=="pthread_mutexattr_settype") {
        if(u32(b)>2) return 22;
        cpu.store<u32>(a,u32(b));return 0;
    }
    if(name=="pthread_mutex_init") {
        auto type=b?cpu.load<u32>(b):0;
        if(type>2) throw Unsupported("unsupported mutex attribute");
        if(mutexes.contains(a) && mutexes.at(a).depth) return 16;
        cpu.store<u32>(a,type<<14);
        mutexes[a]={type,0};
        return 0;
    }
    if(name=="pthread_mutex_lock" || name=="pthread_mutex_trylock" ||
       name=="pthread_mutex_unlock" || name=="pthread_mutex_destroy") {
        auto state=cpu.load<u16>(a);
        if(state==0xffff) return 22;
        auto& lock=mutexes.try_emplace(a,Mutex{unsigned(state>>14),0}).first->second;
        if(name=="pthread_mutex_destroy") {
            if(lock.depth) return 16;
            mutexes.erase(a);cpu.store<u16>(a,0xffff);return 0;
        }
        if(name=="pthread_mutex_unlock") {
            if(!lock.depth || lock.owner!=running) return 1;
            if(!--lock.depth) lock.owner=0;
        } else {
            if(lock.depth && lock.owner!=running) {
                if(name=="pthread_mutex_trylock") return 16;
                return park(Wait::Mutex,a);
            }
            if(lock.depth && lock.type!=1) {
                if(name=="pthread_mutex_trylock") return 16;
                if(lock.type==2) return 35;
                throw Unsupported(format("nonrecursive mutex would block at {:#x}",a));
            }
            lock.owner=running;
            ++lock.depth;
        }
        cpu.store<u16>(a,u16((lock.type<<14)|(lock.depth?1:0)));
        return 0;
    }
    if(name=="clock_gettime" || name=="gettimeofday") {
        u64 ticks{};
        const bool tv=name=="gettimeofday";
        const auto out=tv?a:b;
        if(tv || u32(a)==0 || u32(a)==5) {
            FILETIME ft{};
            GetSystemTimePreciseAsFileTime(&ft);
            ticks=(u64(ft.dwHighDateTime)<<32|ft.dwLowDateTime)-116444736000000000ull;
        } else if(u32(a)==1 || u32(a)==4 || u32(a)==6) {
            QueryUnbiasedInterruptTimePrecise(&ticks);
        } else if(u32(a)==2) {
            FILETIME started{},ended{},kernel{},user{};
            require(GetProcessTimes(GetCurrentProcess(),&started,&ended,&kernel,&user),"process clock");
            ticks=((u64(user.dwHighDateTime)<<32)|user.dwLowDateTime)+((u64(kernel.dwHighDateTime)<<32)|kernel.dwLowDateTime);
        } else if(u32(a)==7) {
            QueryInterruptTimePrecise(&ticks);
        } else throw Unsupported(format("clock_gettime clock={}",a));
        cpu.store<u64>(out,ticks/10000000);
        cpu.store<u64>(out+8,tv?ticks%10000000/10:ticks%10000000*100);
        return 0;
    }
    throw Unsupported(format("{} LR={:#x}",name,cpu.reg(UC_ARM64_REG_LR)));
}
}

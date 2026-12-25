// Pace only frames that reach DXGI. Use absolute deadlines so fractional
// 60 Hz periods and timer wake-up jitter don't accumulate as lost game time.
// This clock never writes the guest's elapsed time or simulation step.
class FrameLimit {
    using Clock=std::chrono::steady_clock;
    Clock::time_point next{};
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_MODIFY_STATE|SYNCHRONIZE);
public:
    ~FrameLimit() {if(timer) CloseHandle(timer);}
    void reset() {next={};}
    void wait(int fps) {
        using namespace std::chrono;
        const auto period=nanoseconds(1'000'000'000/fps);
        auto now=Clock::now();
        if(next==Clock::time_point{} || now>=next+period) next=now;
        while(now<next) {
            const auto remaining=duration_cast<nanoseconds>(next-now);
            if(remaining>microseconds(350)) {
                LARGE_INTEGER due{};
                due.QuadPart=-(remaining.count()-250000)/100;
                if(timer && SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE))
                    WaitForSingleObject(timer,100);
                else std::this_thread::sleep_for(remaining);
            } else YieldProcessor();
            now=Clock::now();
        }
        // A late frame must not start a burst of catch-up presents.
        next=std::max(next,now-period/4)+period;
    }
};

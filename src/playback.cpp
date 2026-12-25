#include "playback.hpp"
#include <windows.h>
#include <xaudio2.h>
#include <wrl/client.h>
#include <atomic>

namespace sg {
// Only the host thread accesses the voice. XAudio2 retains a pointer to
// each submitted slab until it leaves the FIFO, including during pause.
struct Playback::Device final : IXAudio2VoiceCallback {
    Microsoft::WRL::ComPtr<IXAudio2> system;
    IXAudio2MasteringVoice* master{};
    IXAudio2SourceVoice* voice{};
    std::array<Buffer,32> slots;
    unsigned next{},rate{},align{},bits{},peak{},maxQueue{},dry{},submitted{},retries{};
    u64 frames{},played{},discarded{};
    u64 blockedSince{};
    static constexpr unsigned baseMs=148;
    unsigned recoveryUntil{};
    // The first device/texture setup has the largest producer gaps.
    // Let the initial reserve drain to baseMs after the loading screen.
    unsigned targetMs=212;
    u64 startedAt{},lastPacket{},gapMax{},nearEmpty{};
    bool co{},active{},started{};
    std::atomic<HRESULT> failure{S_OK};
    void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) override {}
    void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() override {}
    void STDMETHODCALLTYPE OnStreamEnd() override {}
    void STDMETHODCALLTYPE OnBufferStart(void*) override {}
    void STDMETHODCALLTYPE OnBufferEnd(void*) override {}
    void STDMETHODCALLTYPE OnLoopEnd(void*) override {}
    void STDMETHODCALLTYPE OnVoiceError(void*,HRESULT hr) override {failure.store(hr);}
    HRESULT init(u32 frequency,u32 mask,u32 format,bool mute) {
        rate=frequency;
        bits=format==2?16:8;
        align=(mask==12?2:1)*bits/8;
        auto hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        co=SUCCEEDED(hr);
        if(FAILED(hr) && hr!=RPC_E_CHANGED_MODE) return hr;
        hr=XAudio2Create(system.GetAddressOf());
        if(FAILED(hr)) return hr;
        hr=system->CreateMasteringVoice(&master);
        if(FAILED(hr)) return hr;
        if(mute) {
            // This voice belongs only to this XAudio2 engine. It survives
            // source voice flushes and does not touch the OS session volume.
            hr=master->SetVolume(0.f);
            if(FAILED(hr)) return hr;
            float gain=1.f;
            master->GetVolume(&gain);
            if(gain!=0.f) return E_FAIL;
            std::cout<<"AUDIO muted=true master_gain=0\n"<<std::flush;
        }
        WAVEFORMATEX wave{WAVE_FORMAT_PCM,WORD(mask==12?2:1),rate,rate*align,WORD(align),WORD(bits),0};
        return create(wave);
    }
    HRESULT create(const WAVEFORMATEX& wave) {
        return system->CreateSourceVoice(&voice,&wave,XAUDIO2_VOICE_NOPITCH,1.f,this);
    }
    XAUDIO2_VOICE_STATE state() {
        XAUDIO2_VOICE_STATE v{};
        voice->GetState(&v);
        return v;
    }
    void stop(bool flush) {
        active=false;
        blockedSince=0;
        if(!voice) return;
        voice->Stop();
        started=false;
        if(flush) {
            // A stopped voice may retain its current buffer. Recreate it
            // before reusing any slots, so a second play cannot replay it.
            const auto n=state().SamplesPlayed;
            played+=n;
            discarded=frames-played;
            voice->DestroyVoice();voice=nullptr;
            WAVEFORMATEX wave{WAVE_FORMAT_PCM,WORD(align*8/bits),rate,rate*align,WORD(align),WORD(bits),0};
            failure.store(create(wave));
        }
    }
    ~Device() {
        if(voice) {
            played+=state().SamplesPlayed;
            voice->DestroyVoice();
        }
        if(master) master->DestroyVoice();
        system.Reset();
        if(co) CoUninitialize();
        std::cout<<format("AUDIO flow gap_ms={} near_empty={} target_ms={}\n",gapMax,nearEmpty,targetMs);
        std::cout<<format("PLAYBACK buffers={} submitted_frames={} played_frames={} peak={} empty={} full={} max_queue={} error={:#x}\n",
            submitted,frames,played,peak,dry,retries,maxQueue,u32(failure.load()))<<std::flush;
    }
    int queue(string_view data) {
        if(!voice || FAILED(failure.load()) || data.size()>1024*1024 || data.size()%align) return -1;
        if(data.empty()) return 0;
        auto v=state();
        if(v.BuffersQueued>=slots.size()) {
            if(!active || !started) return -1;
            const auto now=GetTickCount64();
            if(!blockedSince) blockedSince=now;
            if(now-blockedSince>=500) {
                failure.store(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
                std::cout<<"AUDIO device stalled, switching to paced output\n"<<std::flush;
                stop(false);
                return -1;
            }
            ++retries;
            return -2;
        }
        blockedSince=0;
        const auto now=GetTickCount64();
        if(started && lastPacket) gapMax=std::max<u64>(gapMax,now-lastPacket);
        if(!started) startedAt=now;
        lastPacket=now;
        // Reserve headroom before the last packet is consumed. Recover
        // toward the normal queue length gradually after a burst.
        if(started && v.BuffersQueued<=1) {
            if(!v.BuffersQueued) {
                ++dry;
                if(dry<=20) std::cout<<format("AUDIO dry t_ms={} packet={}\n",now-startedAt,submitted);
            } else ++nearEmpty;
            // Buffer near misses across the next zone transition rather
            // than dropping the cushion while new assets are streaming.
            targetMs=std::min(264u,targetMs+(v.BuffersQueued?24u:48u));
            recoveryUntil=submitted+768;
        } else if(submitted>=1024 && submitted>=recoveryUntil && !(submitted%128) && targetMs>baseMs) {
            targetMs=std::max(baseMs,targetMs-8);
        }
        auto& bytes=slots[next];
        bytes.resize(data.size());
        std::memcpy(bytes.data(),data.data(),data.size());
        if(bits==16) {
            for(size_t i=0;i<bytes.size();i+=2) {
                std::int16_t sample;
                std::memcpy(&sample,bytes.data()+i,2);
                peak=std::max(peak,unsigned(std::abs(int(sample))));
            }
        } else for(auto byte:bytes) peak=std::max(peak,unsigned(std::abs(int(byte)-128)));
        XAUDIO2_BUFFER packet{};
        packet.AudioBytes=UINT32(bytes.size());
        packet.pAudioData=bytes.data();
        auto hr=voice->SubmitSourceBuffer(&packet);
        if(FAILED(hr)) {failure.store(hr);return -1;}
        next=(next+1)%slots.size();
        ++submitted;
        maxQueue=std::max(maxQueue,v.BuffersQueued+1);
        frames+=data.size()/align;
        const u64 queued=frames-discarded-played-v.SamplesPlayed;
        if(active && !started && (queued*1000>=u64(std::min(targetMs,164u))*rate || v.BuffersQueued>=9)) {
            hr=voice->Start();
            if(FAILED(hr)) {failure.store(hr);return -1;}
            started=true;
        }
        if(!active) return -1;
        // Backpressure belongs to this guest mixer, never to the renderer.
        // Increase the cushion after a dropout. Decay it during steady play.
        auto buffered=queued*1000/rate;
        return buffered>targetMs?int(std::min<u64>(buffered-targetMs,100)):0;
    }
};
Playback::Playback(u32 rate,u32 mask,u32 fmt,bool mute):device(std::make_unique<Device>()) {
    const auto hr=device->init(rate,mask,fmt,mute);
    if(FAILED(hr)) {
        std::cout<<format("AUDIO output unavailable hr={:#x} paced fallback\n",u32(hr))<<std::flush;
        device.reset();
    } else std::cout<<format("AUDIO XAudio2 rate={} channels={} bits={}\n",rate,mask==12?2:1,fmt==2?16:8)<<std::flush;
}
Playback::~Playback()=default;
void Playback::play() {
    if(!device || !device->voice) return;
    device->active=true;
    if(!device->started && device->state().BuffersQueued) {
        const auto hr=device->voice->Start();
        device->started=SUCCEEDED(hr);
        if(FAILED(hr)) device->failure.store(hr);
    }
}
void Playback::pause(bool flush) {if(device) device->stop(flush);}
int Playback::write(string_view data) {return device?device->queue(data):-1;}
}
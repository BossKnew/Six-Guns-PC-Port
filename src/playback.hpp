#pragma once
#include "base.hpp"

namespace sg {
class Playback {
    struct Device;
    std::unique_ptr<Device> device;
public:
    Playback(u32 rate,u32 mask,u32 format,bool mute);
    ~Playback();
    void play();
    void pause(bool flush);
    // A negative result selects the original silent pacing.
    int write(string_view pcm);
};
}

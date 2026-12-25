#pragma once
#include <future>
#include "base.hpp"
#include "display.hpp"

namespace sg {
class Cpu;
// Available before the swap chain and the guest texture loader exist.
struct StartupArt {
    static constexpr int width=1024,height=576;
    Buffer background,spinner,alpha,pixels;
    void load(Bytes main);
    void frame(unsigned phase);
};
// D3D12 render target with optional presentation to a Win32 child window.
class Graphics {
    struct State;
    std::unique_ptr<State> gpu;
public:
    Graphics(u32 width,u32 height);
    ~Graphics();
    void configure(const DisplaySettings&,u64 scene,GraphicsMenu* menu=nullptr);
    void finishDisplay(const GraphicsMenu&);
    void prepareMaterials(Bytes main,bool wait=false);
    void prepareFonts(const Cpu& cpu,bool traditional);
    string query(u32 token) const;
    u32 integer(u32 token) const;
    void resourceCommand(Cpu& cpu,string_view name);
    std::optional<u64> shaderCommand(Cpu& cpu,string_view name);
    u32 drawCount() const;
    void finishFrame(bool wait=false);
    bool startScene(bool eligible,u32 tick,u32 ageMs,bool newPose,bool cinematic);
    void finishScene(bool skipped);
    struct XeStats {
        u64 sr{},fg{},generated{};
        u32 inputWidth{},inputHeight{};
        bool srAvailable{},fgAvailable{};
    };
    XeStats xeStats() const;
    u64 motionFrames() const;
    void present(void* window);
    u32 characterDrawCount() const;
    void setState(string_view name,u32 a,u32 b,u32 c,u32 d);
    u32 readPixel(u32 x,u32 y);
    void clearAndVerify(bool testPattern);
};
}

// Modern world post-processing pass: FP16 HDR -> ACES Filmic, GTAO, and SSCS.
// Compiled via fxc into enhance/*.inc and never aliases guest descriptor tables.
namespace enhance_data {
#include "DepthPrefilterCS.inc"
#include "GtaoSscsCS.inc"
#include "DenoiseAoCS.inc"
#include "CompositeTonemapCS.inc"
}

namespace enh {
struct Params {
    u32 width, height;
    float invWidth, invHeight;
    float projSX, projSY, projP22, projW, projIntercept;
    float aoRadius, aoStrength;
    u32 flags;
    float viewLightX, viewLightY, viewLightZ;
    float denoiseDirX, denoiseDirY;
    float shadowStrength, exposure, pad0;
};
static_assert(sizeof(Params) == 80);

inline std::array<float, 3> extractViewLightDir(const motion::Scene& scene,
                                                const motion::Scene& old,
                                                float alpha,
                                                const xefg_swapchain_frame_constant_data_t& cam) {
    auto transform = [&](float wx, float wy, float wz) -> std::array<float, 3> {
        const float len = std::sqrt(wx * wx + wy * wy + wz * wz);
        if (!(len > 1e-4f && std::isfinite(len))) return {0.35f, 0.72f, 0.60f};
        wx /= len; wy /= len; wz /= len;
        const auto& v = cam.viewMatrix;
        float vx = wx * v[0] + wy * v[4] + wz * v[8];
        float vy = wx * v[1] + wy * v[5] + wz * v[9];
        float vz = wx * v[2] + wy * v[6] + wz * v[10];
        const float vlen = std::sqrt(vx * vx + vy * vy + vz * vz);
        if (!(vlen > 1e-4f && std::isfinite(vlen))) return {0.35f, 0.72f, 0.60f};
        return {vx / vlen, vy / vlen, vz / vlen};
    };
    auto read3 = [](const Buffer& buf, int off, std::array<float, 3>& out) {
        if (off < 0 || size_t(off) + 12 > buf.size()) return false;
        std::memcpy(out.data(), buf.data() + off, 12);
        return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
    };
    const size_t world = scene.worldEnd();
    size_t idx = xe::cameraDraw(scene);
    if (idx >= world || scene.draws[idx].lightPos < 0) {
        idx = world;
        for (size_t i = 0; i < world; ++i) {
            if (scene.draws[i].lightPos >= 0 && scene.draws[i].cameraPos >= 0) {
                idx = i;
                break;
            }
        }
    }
    if (idx < world) {
        const auto& d = scene.draws[idx];
        std::array<float, 3> lp{}, cp{};
        if (read3(d.constants, d.lightPos, lp) && read3(d.constants, d.cameraPos, cp)) {
            if (d.match >= 0 && alpha < 1.f && size_t(d.match) < old.draws.size()) {
                const auto& prev = old.draws[d.match];
                std::array<float, 3> lp0{}, cp0{};
                if (read3(prev.constants, prev.lightPos, lp0) && read3(prev.constants, prev.cameraPos, cp0)) {
                    motion::lerp(lp.data(), lp0.data(), lp.data(), 3, alpha);
                    motion::lerp(cp.data(), cp0.data(), cp.data(), 3, alpha);
                }
            }
            const float dx = lp[0] - cp[0], dy = lp[1] - cp[1], dz = lp[2] - cp[2];
            const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (len > 1e-2f && std::isfinite(len)) return transform(dx, dy, dz);
        }
    }
    return transform(0.45f, 0.78f, 0.42f);
}

inline bool extractCamera(const motion::Scene& scene,
                          const motion::Scene& old,
                          float alpha,
                          size_t worldLimit,
                          float targetAspect,
                          xefg_swapchain_frame_constant_data_t& cam,
                          std::array<float, 3>& lightDir,
                          const xefg_swapchain_frame_constant_data_t* lastCam,
                          const std::array<float, 3>& lastLightDir,
                          bool hasLastCam) {
    const size_t limit = std::min(worldLimit, scene.draws.size());
    auto tryDraw = [&](size_t idx, bool checkAspect) {
        if (idx >= limit) return false;
        const auto& d = scene.draws[idx];
        if (d.matrix < 0) return false;
        xe::Pose pose;
        pose.sample(d, old, alpha);
        xefg_swapchain_frame_constant_data_t cand{};
        if (!xe::camera(pose.matrix, cand)) return false;
        if (checkAspect && targetAspect > 0.f) {
            const float sx = cand.projectionMatrix[0];
            const float sy = cand.projectionMatrix[5];
            if (!(sx > 0.1f && sy > 0.1f)) return false;
            if (std::abs(sy / sx - targetAspect) > 0.25f) return false;
        }
        cam = cand;
        lightDir = extractViewLightDir(scene, old, alpha, cam);
        return true;
    };
    if (tryDraw(xe::cameraDraw(scene), false)) return true;
    for (size_t i = 0; i < limit; ++i) {
        const auto& d = scene.draws[i];
        if (d.matrix < 0 || !d.depthTest) continue;
        if (tryDraw(i, true)) return true;
    }
    if (hasLastCam && lastCam) {
        cam = *lastCam;
        lightDir = lastLightDir;
        return true;
    }
    lightDir = {0.35f, 0.72f, 0.60f};
    return false;
}
} // namespace enh

void Graphics::State::prepareEnhance() {
    using namespace enhance_data;
    auto& e = enhance;
    if (!e.root) {
        D3D12_DESCRIPTOR_RANGE ranges[] = {
            {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 5, 0, 0, 0},
            {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 4, 0, 0, 5}
        };
        D3D12_ROOT_PARAMETER args[2]{};
        args[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        args[0].DescriptorTable = {2, ranges};
        args[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        args[1].Constants = {0, 0, sizeof(enh::Params) / 4};
        D3D12_ROOT_SIGNATURE_DESC sig{2, args, 0, nullptr};
        ComPtr<ID3DBlob> layout, error;
        auto hr = D3D12SerializeRootSignature(&sig, D3D_ROOT_SIGNATURE_VERSION_1, &layout, &error);
        if (FAILED(hr) && error) throw Unsupported(static_cast<const char*>(error->GetBufferPointer()));
        checked(hr, "enhance signature");
        checked(device->CreateRootSignature(0, layout->GetBufferPointer(), layout->GetBufferSize(),
                                            IID_PPV_ARGS(&e.root)), "enhance root");
        const D3D12_SHADER_BYTECODE csBytecode[] = {
            {DepthPrefilterCS, sizeof(DepthPrefilterCS)},
            {GtaoSscsCS, sizeof(GtaoSscsCS)},
            {DenoiseAoCS, sizeof(DenoiseAoCS)},
            {CompositeTonemapCS, sizeof(CompositeTonemapCS)}
        };
        for (size_t i = 0; i < 4; ++i) {
            D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
            desc.pRootSignature = e.root.Get();
            desc.CS = csBytecode[i];
            checked(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&e.pipeline[i])), "enhance pipeline");
        }
    }
}

void Graphics::State::ensureEnhanceTargets(u32 w, u32 h) {
    prepareEnhance();
    auto& e = enhance;
    if (e.w == w && e.h == h && e.hdrColor && e.outColor) return;
    e.releaseTargets();
    e.w = w;
    e.h = h;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    auto makeTex = [&](ComPtr<ID3D12Resource>& res, DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags,
                       D3D12_RESOURCE_STATES initial) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.SampleDesc.Count = 1; d.Format = fmt; d.Flags = flags;
        checked(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, initial, nullptr,
                                                IID_PPV_ARGS(&res)), "enhance surface");
    };
    makeTex(e.hdrColor, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
            D3D12_RESOURCE_STATE_RENDER_TARGET);
    makeTex(e.linearDepth, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    makeTex(e.viewNormal, DXGI_FORMAT_R8G8B8A8_SNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    makeTex(e.aoRaw, DXGI_FORMAT_R8G8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    makeTex(e.aoTemp, DXGI_FORMAT_R8G8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    makeTex(e.aoFinal, DXGI_FORMAT_R8G8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    makeTex(e.outColor, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto makeDummy = [&](ComPtr<ID3D12Resource>& res, DXGI_FORMAT fmt) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        d.Width = 1; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
        d.SampleDesc.Count = 1; d.Format = fmt; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        checked(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d,
                                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                IID_PPV_ARGS(&res)), "enhance dummy");
    };
    makeDummy(e.dummyF, DXGI_FORMAT_R32_FLOAT);
    makeDummy(e.dummyN, DXGI_FORMAT_R8G8B8A8_SNORM);
    makeDummy(e.dummyRG, DXGI_FORMAT_R8G8_UNORM);
    makeDummy(e.dummyRgba, DXGI_FORMAT_R8G8B8A8_UNORM);
    makeDummy(e.dummySrvF, DXGI_FORMAT_R32_FLOAT);
    makeDummy(e.dummySrvN, DXGI_FORMAT_R8G8B8A8_SNORM);
    makeDummy(e.dummySrvRG, DXGI_FORMAT_R8G8_UNORM);
    for (auto* s : {e.dummySrvF.Get(), e.dummySrvN.Get(), e.dummySrvRG.Get()}) {
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {s, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
        commands->ResourceBarrier(1, &b);
    }
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
    checked(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&e.hdrRtvHeap)), "enhance HDR RTV");
    e.hdrRtv = e.hdrRtvHeap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(e.hdrColor.Get(), nullptr, e.hdrRtv);
}

void Graphics::State::enhancePass(ID3D12Resource* srcColor, D3D12_RESOURCE_STATES srcState,
                                  ID3D12Resource* srcDepth, D3D12_RESOURCE_STATES srcDepthState,
                                  ID3D12Resource* dstColor, D3D12_RESOURCE_STATES dstState,
                                  u32 w, u32 h,
                                  const xefg_swapchain_frame_constant_data_t* cam,
                                  const std::array<float, 3>& lightDir,
                                  bool hdrInput, bool useTonemap, bool enhancedShadows) {
    const bool doAo = cam != nullptr && enhancedShadows;
    const bool doSscs = doAo;
    const u32 flags = (doAo ? 1u : 0u) | (doSscs ? 2u : 0u) | (hdrInput ? 4u : 0u) | (useTonemap ? 8u : 0u);
    if (!flags) return;
    const u32 passes = doAo ? 5u : 1u;
    begin(passes * 9u);
    ensureEnhanceTargets(w, h);
    auto& e = enhance;
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    constexpr auto copySrc = D3D12_RESOURCE_STATE_COPY_SOURCE;
    constexpr auto copyDst = D3D12_RESOURCE_STATE_COPY_DEST;

    enh::Params p{};
    p.width = w; p.height = h;
    p.invWidth = 1.f / float(w); p.invHeight = 1.f / float(h);
    if (cam) {
        p.projSX = cam->projectionMatrix[0];
        p.projSY = cam->projectionMatrix[5];
        p.projP22 = cam->projectionMatrix[10];
        p.projW = -cam->projectionMatrix[11];
        p.projIntercept = cam->projectionMatrix[14];
    }
    p.aoRadius = 0.65f;
    p.aoStrength = 0.70f;
    p.flags = flags;
    p.viewLightX = lightDir[0]; p.viewLightY = lightDir[1]; p.viewLightZ = lightDir[2];
    p.shadowStrength = 0.38f;
    p.exposure = 1.24f;

    auto barrier = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        if (from == to) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {res, 0, from, to};
        commands->ResourceBarrier(1, &b);
    };
    ensureDescriptors();
    auto& batchRef = batch();
    const auto stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto bindAndDispatch = [&](u32 psoIdx, ID3D12Resource* t0, ID3D12Resource* t1, ID3D12Resource* t2,
                               ID3D12Resource* t3, ID3D12Resource* t4,
                               ID3D12Resource* u0, ID3D12Resource* u1, ID3D12Resource* u2, ID3D12Resource* u3) {
        auto cpu = batchRef.descriptors->GetCPUDescriptorHandleForHeapStart();
        auto table = batchRef.descriptors->GetGPUDescriptorHandleForHeapStart();
        cpu.ptr += size_t(batchRef.entries) * stride;
        table.ptr += u64(batchRef.entries) * stride;
        batchRef.entries += 9;
        auto makeSrv = [&](ID3D12Resource* res, DXGI_FORMAT fmt) {
            D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = fmt;
            sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            sd.Texture2D.MipLevels = 1;
            device->CreateShaderResourceView(res, &sd, cpu);
            cpu.ptr += stride;
        };
        auto makeUav = [&](ID3D12Resource* res, DXGI_FORMAT fmt) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
            ud.Format = fmt;
            ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            device->CreateUnorderedAccessView(res, nullptr, &ud, cpu);
            cpu.ptr += stride;
        };
        makeSrv(t0, DXGI_FORMAT_R32_FLOAT);
        makeSrv(t1, DXGI_FORMAT_R32_FLOAT);
        makeSrv(t2, DXGI_FORMAT_R8G8B8A8_SNORM);
        makeSrv(t3, DXGI_FORMAT_R8G8_UNORM);
        makeSrv(t4, hdrInput ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM);
        makeUav(u0, DXGI_FORMAT_R32_FLOAT);
        makeUav(u1, DXGI_FORMAT_R8G8B8A8_SNORM);
        makeUav(u2, DXGI_FORMAT_R8G8_UNORM);
        makeUav(u3, DXGI_FORMAT_R8G8B8A8_UNORM);
        commands->SetComputeRootDescriptorTable(0, table);
        commands->SetComputeRoot32BitConstants(1, sizeof(enh::Params) / 4, &p, 0);
        commands->SetPipelineState(e.pipeline[psoIdx].Get());
        commands->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    };

    hold(srcColor);
    hold(srcDepth);
    hold(dstColor);
    hold(e.outColor.Get());
    ID3D12DescriptorHeap* heaps[] = {batchRef.descriptors.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetComputeRootSignature(e.root.Get());
    barrier(srcColor, srcState, read);
    if (doAo) {
        barrier(srcDepth, srcDepthState, read);
        barrier(e.linearDepth.Get(), read, uav);
        barrier(e.viewNormal.Get(), read, uav);
        bindAndDispatch(0, srcDepth, e.dummySrvF.Get(), e.dummySrvN.Get(), e.dummySrvRG.Get(), srcColor,
                        e.linearDepth.Get(), e.viewNormal.Get(), e.dummyRG.Get(), e.dummyRgba.Get());
        barrier(e.linearDepth.Get(), uav, read);
        barrier(e.viewNormal.Get(), uav, read);
        barrier(e.aoRaw.Get(), read, uav);
        bindAndDispatch(1, srcDepth, e.linearDepth.Get(), e.viewNormal.Get(), e.dummySrvRG.Get(), srcColor,
                        e.dummyF.Get(), e.dummyN.Get(), e.aoRaw.Get(), e.dummyRgba.Get());
        barrier(e.aoRaw.Get(), uav, read);
        barrier(e.aoTemp.Get(), read, uav);
        p.denoiseDirX = 1.f; p.denoiseDirY = 0.f;
        bindAndDispatch(2, srcDepth, e.linearDepth.Get(), e.viewNormal.Get(), e.aoRaw.Get(), srcColor,
                        e.dummyF.Get(), e.dummyN.Get(), e.aoTemp.Get(), e.dummyRgba.Get());
        barrier(e.aoTemp.Get(), uav, read);
        barrier(e.aoFinal.Get(), read, uav);
        p.denoiseDirX = 0.f; p.denoiseDirY = 1.f;
        bindAndDispatch(2, srcDepth, e.linearDepth.Get(), e.viewNormal.Get(), e.aoTemp.Get(), srcColor,
                        e.dummyF.Get(), e.dummyN.Get(), e.aoFinal.Get(), e.dummyRgba.Get());
        barrier(e.aoFinal.Get(), uav, read);
        barrier(srcDepth, read, srcDepthState);
        bindAndDispatch(3, e.dummySrvF.Get(), e.linearDepth.Get(), e.dummySrvN.Get(), e.aoFinal.Get(), srcColor,
                        e.dummyF.Get(), e.dummyN.Get(), e.dummyRG.Get(), e.outColor.Get());
    } else {
        bindAndDispatch(3, e.dummySrvF.Get(), e.dummySrvF.Get(), e.dummySrvN.Get(), e.dummySrvRG.Get(), srcColor,
                        e.dummyF.Get(), e.dummyN.Get(), e.dummyRG.Get(), e.outColor.Get());
    }
    barrier(srcColor, read, srcState);
    barrier(e.outColor.Get(), uav, copySrc);
    barrier(dstColor, dstState, copyDst);
    commands->CopyResource(dstColor, e.outColor.Get());
    barrier(dstColor, copyDst, dstState);
    barrier(e.outColor.Get(), copySrc, uav);
}

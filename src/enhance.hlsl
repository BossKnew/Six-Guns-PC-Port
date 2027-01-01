// Modern world post-processing for Six-Guns PC v1.3.0:
// - DepthPrefilterCS: linearize Reversed-Z depth + silhouette-preserving view normals
// - GtaoSscsCS: Ground-Truth Ambient Occlusion + Screen-Space Contact Shadows
// - DenoiseAoCS: separable depth/normal-aware bilateral filter
// - CompositeTonemapCS: multi-bounce colored AO, contact shadows, ACES Filmic fit
//
// ACESFitted matrices & curve by Stephen Hill (@self_shadow) / MJP & David Neubelt (MIT).
// PBR Neutral curve by Khronos Group (Apache-2.0).

cbuffer EnhanceParams : register(b0) {
    uint width;
    uint height;
    float invWidth;
    float invHeight;
    float projSX;
    float projSY;
    float projP22;
    float projW;
    float projIntercept;
    float aoRadius;
    float aoStrength;
    uint flags; // bit0=GTAO, bit1=SSCS, bit2=HDR input, bit3=ACES tonemap
    float3 viewLightDir;
    float denoiseDirX;
    float denoiseDirY;
    float shadowStrength;
    float exposure;
    float pad0;
};

Texture2D<float> rawDepth : register(t0);
Texture2D<float> linearDepthTex : register(t1);
Texture2D<float4> viewNormalTex : register(t2);
Texture2D<float2> aoInputTex : register(t3);
Texture2D<float4> worldColorTex : register(t4);

RWTexture2D<float> outLinearDepth : register(u0);
RWTexture2D<float4> outViewNormal : register(u1);
RWTexture2D<float2> outAo : register(u2);
RWTexture2D<float4> outColor : register(u3);

float linearizeReversedZ(float z) {
    if (z <= 1e-6) return 1e6;
    return projIntercept / max(projW * z + projP22, 1e-6);
}

float3 reconstructViewPos(uint2 p, float d) {
    float2 uv = (float2(p) + 0.5) * float2(invWidth, invHeight);
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return float3(ndc.x * d * projW / projSX, ndc.y * d * projW / projSY, -d);
}

float2 projectToUv(float3 vp) {
    float d = max(-vp.z, 1e-4);
    float2 ndc = float2((vp.x * projSX) / (d * projW), (vp.y * projSY) / (d * projW));
    return float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
}

float sampleLinearDepthClamped(int2 p) {
    p = clamp(p, int2(0, 0), int2(int(width) - 1, int(height) - 1));
    return linearizeReversedZ(rawDepth.Load(int3(p, 0)));
}

float ign(float2 p) {
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

float3 srgbToLinear(float3 c) {
    c = max(c, 0.0);
    return lerp(c / 12.92, pow((c + 0.055) / 1.055, 2.4), step(0.04045, c));
}

float3 linearToSrgb(float3 c) {
    c = max(c, 0.0);
    return lerp(c * 12.92, 1.055 * pow(c, 1.0 / 2.4) - 0.055, step(0.0031308, c));
}

float3 multiBounceAO(float visibility, float3 albedo) {
    float3 a =  2.0404 * albedo - 0.3324;
    float3 b = -4.7951 * albedo + 0.6417;
    float3 c =  2.7552 * albedo + 0.6903;
    float v = saturate(visibility);
    return max(v, ((v * a + b) * v + c) * v);
}

static const float3x3 ACESInputMat = {
    {0.59719, 0.35458, 0.04823},
    {0.07600, 0.90834, 0.01566},
    {0.02840, 0.13383, 0.83777}
};
static const float3x3 ACESOutputMat = {
    { 1.60475, -0.53108, -0.07367},
    {-0.10208,  1.10813, -0.00605},
    {-0.00327, -0.07276,  1.07602}
};
float3 pbrNeutralTonemap(float3 color) {
    color = max(color, 0.0);
    const float startCompression = 0.8 - 0.04;
    const float desaturation = 0.15;
    float x = min(color.r, min(color.g, color.b));
    float offset = (x < 0.08 ? x - 6.25 * x * x : 0.04) * 0.40;
    color -= offset;
    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression) return saturate(color);
    const float d = 1.0 - startCompression;
    float newPeak = 1.0 - d * d / (peak + d - startCompression);
    color *= newPeak / peak;
    float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return saturate(lerp(color, newPeak.xxx, g));
}
float3 acesTonemap(float3 color) {
    float expScale = exposure / 1.24;
    float3 neutral = pbrNeutralTonemap(max(color * (1.12 * expScale), 0.0));
    float3 aces = max(color * (1.26 * expScale), 0.0);
    aces = mul(ACESInputMat, aces);
    float3 a = aces * (aces + 0.0245786) - 0.000090537;
    float3 b = aces * (0.983729 * aces + 0.4329510) + 0.238081;
    aces = saturate(mul(ACESOutputMat, a / b));
    return saturate(lerp(neutral, aces, 0.40));
}

[numthreads(8, 8, 1)]
void DepthPrefilterCS(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= width || tid.y >= height) return;
    int2 ip = int2(tid.xy);
    float dC = sampleLinearDepthClamped(ip);
    outLinearDepth[tid.xy] = dC;
    if (dC >= 5e5) {
        outViewNormal[tid.xy] = float4(0, 0, 1, 0);
        return;
    }
    float dL = sampleLinearDepthClamped(ip + int2(-1, 0));
    float dR = sampleLinearDepthClamped(ip + int2(1, 0));
    float dT = sampleLinearDepthClamped(ip + int2(0, -1));
    float dB = sampleLinearDepthClamped(ip + int2(0, 1));

    float3 pC = reconstructViewPos(tid.xy, dC);
    float3 dPdx = (abs(dR - dC) < abs(dC - dL))
        ? (reconstructViewPos(uint2(min(tid.x + 1, width - 1), tid.y), dR) - pC)
        : (pC - reconstructViewPos(uint2(tid.x > 0 ? tid.x - 1 : 0, tid.y), dL));
    float3 dPdy = (abs(dB - dC) < abs(dC - dT))
        ? (reconstructViewPos(uint2(tid.x, min(tid.y + 1, height - 1)), dB) - pC)
        : (pC - reconstructViewPos(uint2(tid.x, tid.y > 0 ? tid.y - 1 : 0), dT));

    float3 N = cross(dPdy, dPdx);
    float nLen = length(N);
    if (nLen < 1e-8) N = float3(0, 0, 1);
    else N /= nLen;
    if (dot(N, -normalize(pC)) < 0.0) N = -N;
    outViewNormal[tid.xy] = float4(N, 1.0);
}

[numthreads(8, 8, 1)]
void GtaoSscsCS(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= width || tid.y >= height) return;
    float dC = linearDepthTex.Load(int3(tid.xy, 0));
    if (dC >= 200.0 || dC <= 0.05) {
        outAo[tid.xy] = float2(1.0, 1.0);
        return;
    }
    float3 P = reconstructViewPos(tid.xy, dC);
    float3 N = viewNormalTex.Load(int3(tid.xy, 0)).xyz;
    float nLen = length(N);
    if (nLen < 1e-4) {
        outAo[tid.xy] = float2(1.0, 1.0);
        return;
    }
    N /= nLen;
    float3 V = normalize(-P);
    float noise = ign(float2(tid.xy));

    float ao = 1.0;
    if ((flags & 1u) != 0u && dC < 160.0) {
        float pixPerMeter = 0.5 * float(height) * projSY / max(dC * projW, 1e-3);
        float radiusPx = clamp(aoRadius * pixPerMeter, 3.0, 44.0);
        float radius2 = aoRadius * aoRadius;
        float invRadius2 = 1.0 / max(radius2, 1e-5);
        float visibility = 0.0;
        const int slices = 3;
        const int steps = 3;
        for (int s = 0; s < slices; ++s) {
            float angle = (float(s) + noise) * (3.14159265 / float(slices));
            float2 omega = float2(cos(angle), sin(angle));
            // Flip y because screen Y goes down while view Y goes up.
            float3 dirVec = float3(omega.x, -omega.y, 0.0);
            float3 orthoDir = dirVec - dot(dirVec, V) * V;
            float3 axis = normalize(cross(V, orthoDir) + float3(0, 0, 1e-5));
            float3 projN = N - axis * dot(N, axis);
            float projNLen = length(projN);
            float cosGamma = clamp(dot(projN / max(projNLen, 1e-5), V), -1.0, 1.0);
            float sgn = dot(orthoDir, projN) >= 0.0 ? 1.0 : -1.0;
            float gamma = sgn * acos(cosGamma);
            float hMax0 = -1.0;
            float hMax1 = -1.0;
            [unroll]
            for (int st = 1; st <= steps; ++st) {
                float fracS = (float(st) - 0.35 + 0.35 * noise) / float(steps);
                float2 off = omega * max(1.0, fracS * fracS * radiusPx);
                [unroll]
                for (int side = 0; side < 2; ++side) {
                    float sgnSide = side == 0 ? 1.0 : -1.0;
                    int2 sp = int2(round(float2(tid.xy) + off * sgnSide));
                    if (sp.x < 0 || sp.y < 0 || sp.x >= int(width) || sp.y >= int(height)) continue;
                    float sd = linearDepthTex.Load(int3(sp, 0));
                    if (sd >= 5e5 || sd <= 0.05) continue;
                    float3 delta = reconstructViewPos(uint2(sp), sd) - P;
                    float dist2 = dot(delta, delta);
                    if (dist2 < 1e-6) continue;
                    float falloff = saturate(1.0 - dist2 * invRadius2 * 0.65);
                    falloff *= falloff;
                    if (falloff <= 0.0) continue;
                    float cosH = dot(delta, V) * rsqrt(dist2) - 0.08;
                    // Suppress thin-occluder foreground halos via gentle falloff weighting.
                    float weighted = lerp(-1.0, cosH, falloff);
                    if (side == 0) hMax0 = max(hMax0, weighted);
                    else hMax1 = max(hMax1, weighted);
                }
            }
            float sinG = sin(gamma);
            float h0 = -acos(clamp(hMax0, -1.0, 1.0));
            float h1 =  acos(clamp(hMax1, -1.0, 1.0));
            h0 = gamma + max(h0 - gamma, -1.5707963);
            h1 = gamma + min(h1 - gamma,  1.5707963);
            float visSlice = 0.25 * projNLen * (
                (-cos(2.0 * h0 - gamma) + cosGamma + 2.0 * h0 * sinG) +
                (-cos(2.0 * h1 - gamma) + cosGamma + 2.0 * h1 * sinG)
            );
            visibility += saturate(visSlice);
        }
        float rawAo = saturate(visibility / float(slices));
        float distFade = 1.0 - smoothstep(70.0, 160.0, dC);
        float shaped = pow(rawAo, 1.0 + aoStrength * 0.45);
        ao = lerp(1.0, max(shaped, 0.34), distFade);
    }

    float shadow = 1.0;
    if ((flags & 2u) != 0u && dC < 65.0) {
        float3 L = normalize(viewLightDir);
        float NdotL = dot(N, L);
        float ndlFade = smoothstep(0.12, 0.35, NdotL);
        if (ndlFade > 0.0) {
            float rayLen = clamp(dC * 0.045, 0.35, 1.8);
            float normalBias = max(0.04, dC * 0.005);
            float depthBias = max(0.035, dC * 0.0055);
            float thickness = max(0.18, dC * 0.032);
            float3 origin = P + N * normalBias;
            const int raySteps = 12;
            float hit = 0.0;
            for (int i = 1; i <= raySteps; ++i) {
                float t = (float(i) + noise * 0.85) / float(raySteps);
                float3 sp = origin + L * (t * rayLen);
                float2 uv = projectToUv(sp);
                if (uv.x < 0.01 || uv.x > 0.99 || uv.y < 0.01 || uv.y > 0.99) break;
                int2 ip = int2(uv * float2(width, height));
                float sd = linearDepthTex.Load(int3(ip, 0));
                if (sd >= 5e5) continue;
                float rayDepth = -sp.z;
                float delta = rayDepth - sd;
                if (delta > depthBias && delta < thickness) {
                    float edgeFade = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
                    edgeFade = smoothstep(0.01, 0.08, edgeFade);
                    float endFade = 1.0 - smoothstep(0.65, 1.0, t);
                    hit = max(hit, edgeFade * endFade * ndlFade);
                }
            }
            float distFade = 1.0 - smoothstep(40.0, 65.0, dC);
            shadow = lerp(1.0, 1.0 - hit * shadowStrength, distFade);
        }
    }
    outAo[tid.xy] = float2(ao, shadow);
}

[numthreads(8, 8, 1)]
void DenoiseAoCS(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= width || tid.y >= height) return;
    int2 ip = int2(tid.xy);
    float dC = linearDepthTex.Load(int3(ip, 0));
    float2 cVal = aoInputTex.Load(int3(ip, 0));
    if (dC >= 5e5) {
        outAo[tid.xy] = float2(1.0, 1.0);
        return;
    }
    float3 nC = viewNormalTex.Load(int3(ip, 0)).xyz;
    int2 dir = int2(int(round(denoiseDirX)), int(round(denoiseDirY)));
    static const float weights[5] = { 0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216 };
    float2 sum = cVal * weights[0];
    float wSum = weights[0];
    float invDepthScale = 1.0 / max(dC * 0.035, 0.04);
    [unroll]
    for (int k = 1; k <= 4; ++k) {
        [unroll]
        for (int sgn = -1; sgn <= 1; sgn += 2) {
            int2 sp = clamp(ip + dir * (k * sgn), int2(0, 0), int2(int(width) - 1, int(height) - 1));
            float sd = linearDepthTex.Load(int3(sp, 0));
            float3 sn = viewNormalTex.Load(int3(sp, 0)).xyz;
            float wD = exp(-abs(sd - dC) * invDepthScale);
            float wN = pow(saturate(dot(nC, sn)), 3.0);
            float w = weights[k] * wD * wN;
            sum += aoInputTex.Load(int3(sp, 0)) * w;
            wSum += w;
        }
    }
    outAo[tid.xy] = sum / max(wSum, 1e-4);
}

[numthreads(8, 8, 1)]
void CompositeTonemapCS(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= width || tid.y >= height) return;
    float4 src = worldColorTex.Load(int3(tid.xy, 0));
    bool hdrIn = (flags & 4u) != 0u;
    bool useTonemap = (flags & 8u) != 0u;
    bool useAo = (flags & 3u) != 0u;
    float3 col = hdrIn ? max(src.rgb, 0.0) : srgbToLinear(src.rgb);
    if (useAo) {
        float dC = linearDepthTex.Load(int3(tid.xy, 0));
        if (dC < 200.0) {
            float2 aoSh = aoInputTex.Load(int3(tid.xy, 0));
            float luma = dot(col, float3(0.2126, 0.7152, 0.0722));
            float emissiveGuard = smoothstep(1.2, 2.5, luma);
            float3 aoFactor = multiBounceAO(aoSh.x, saturate(col)) * aoSh.y;
            col *= lerp(aoFactor, float3(1.0, 1.0, 1.0), emissiveGuard);
        }
    }
    if (useTonemap) col = acesTonemap(col);
    outColor[tid.xy] = float4(linearToSrgb(col), src.a);
}

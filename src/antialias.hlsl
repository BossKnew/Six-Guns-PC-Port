// Screen-space SMAA passes for the PC renderer. Build against the upstream
// shader with explicit D3D12 bindings, independent of FXC sampler pruning.
cbuffer Params : register(b0) {
    float4 metrics;
}
SamplerState linearClamp : register(s0);
SamplerState pointClamp : register(s1);
Texture2D source : register(t0);
Texture2D auxiliary : register(t1);
Texture2D searchTable : register(t2);

#define SMAA_CUSTOM_SL
#define SMAA_PRESET_HIGH
#define SMAA_RT_METRICS metrics
#define SMAATexture2D(tex) Texture2D tex
#define SMAATexturePass2D(tex) tex
#define SMAASampleLevelZero(tex, uv) tex.SampleLevel(linearClamp,uv,0)
#define SMAASampleLevelZeroPoint(tex, uv) tex.SampleLevel(pointClamp,uv,0)
#define SMAASampleLevelZeroOffset(tex, uv, o) tex.SampleLevel(linearClamp,uv,0,o)
#define SMAASample(tex, uv) tex.Sample(linearClamp,uv)
#define SMAASamplePoint(tex, uv) tex.Sample(pointClamp,uv)
#define SMAASampleOffset(tex, uv, o) tex.Sample(linearClamp,uv,o)
#define SMAA_FLATTEN [flatten]
#define SMAA_BRANCH [branch]
#include "../third_party/smaa/SMAA.hlsl"

float4 ScreenVS(uint id : SV_VertexID) : SV_Position {
    return float4(id==1?3:-1,id==2?-3:1,0,1);
}

float2 EdgesPS(float4 position : SV_Position) : SV_Target {
    float2 uv=position.xy*metrics.xy;
    float4 offsets[3];
    SMAAEdgeDetectionVS(uv,offsets);
    return SMAAColorEdgeDetectionPS(uv,offsets,source);
}

float4 WeightsPS(float4 position : SV_Position) : SV_Target {
    float2 uv=position.xy*metrics.xy;
    float2 pixel;
    float4 offsets[3];
    SMAABlendingWeightCalculationVS(uv,pixel,offsets);
    return SMAABlendingWeightCalculationPS(uv,pixel,offsets,source,auxiliary,searchTable,
                                            float4(0,0,0,0));
}

float4 BlendPS(float4 position : SV_Position) : SV_Target {
    float2 uv=position.xy*metrics.xy;
    float4 offset;
    SMAANeighborhoodBlendingVS(uv,offset);
    return SMAANeighborhoodBlendingPS(uv,offset,source,auxiliary);
}

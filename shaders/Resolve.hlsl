// Resolve.hlsl - temporal anti-aliasing / accumulation, or a plain copy when TAA is off.
//
// The ground pass renders into a float scene-colour target with a sub-pixel jitter. Here every pixel is
// reprojected into the previous frame via the depth buffer, the history is clamped to the current 3x3
// neighbourhood (variance clipping in YCoCg) and blended in. Output goes to both the back buffer (sRGB view)
// and the next history buffer.
//
// Besides anti-aliasing the 8 km plane, this is what makes the "stochastic single tap" hex blend usable: each
// frame picks one hex sample per pixel, and the accumulation turns that dither into a smooth blend.

#include "ShaderShared.h"

ConstantBuffer<ResolveConstants> Resolve : register(b0);

Texture2D<float4> SceneColor : register(t0);
Texture2D<float>  Depth      : register(t1);
Texture2D<float4> History    : register(t2);
SamplerState      LinearClamp : register(s0);

struct VSOut
{
    float4 pos : SV_Position;
};

VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    float2 p = float2((id << 1) & 2, id & 2);
    o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

float3 RgbToYCoCg(float3 c)
{
    return float3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}
float3 YCoCgToRgb(float3 c)
{
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

struct PSOut
{
    float4 display : SV_Target0;
    float4 history : SV_Target1;
};

PSOut PSMain(VSOut input)
{
    PSOut o;
    int2   p   = int2(input.pos.xy);
    float3 cur = SceneColor.Load(int3(p, 0)).rgb;

    if (Resolve.taa == 0)
    {
        o.display = float4(cur, 1);
        o.history = float4(cur, 1);
        return o;
    }

    // Neighbourhood statistics for history clipping.
    float3 m1 = 0, m2 = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
    [unroll] for (int x = -1; x <= 1; ++x)
    {
        float3 c = RgbToYCoCg(SceneColor.Load(int3(clamp(p + int2(x, y), int2(0, 0), int2(Resolve.viewportSize) - 1), 0)).rgb);
        m1 += c;
        m2 += c * c;
    }
    m1 /= 9.0;
    float3 sigma = sqrt(max(m2 / 9.0 - m1 * m1, 0.0));
    float3 lo = m1 - 1.25 * sigma, hi = m1 + 1.25 * sigma;

    // Reproject.
    float2 uv = input.pos.xy * Resolve.invViewportSize;
    float  d  = Depth.Load(int3(p, 0));
    float2 prevUV = uv;
    if (d > 0.0)
    {
        float4 ndc   = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0);
        float4 world = mul(Resolve.invViewProj, ndc);
        world /= world.w;
        float4 pc = mul(Resolve.prevViewProj, float4(world.xyz, 1.0));
        float2 pn = pc.xy / pc.w;
        prevUV = float2(pn.x * 0.5 + 0.5, 0.5 - pn.y * 0.5);
    }

    float3 result = cur;
    if (Resolve.historyValid != 0 && all(prevUV >= 0.0) && all(prevUV <= 1.0))
    {
        float3 hist = RgbToYCoCg(History.SampleLevel(LinearClamp, prevUV, 0).rgb);
        hist = YCoCgToRgb(clamp(hist, lo, hi));
        result = lerp(hist, cur, Resolve.currentWeight);
    }
    o.display = float4(result, 1);
    o.history = float4(result, 1);
    return o;
}

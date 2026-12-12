// Ground.hlsl - one huge quad, one texture, several ways of tiling it.
//
// The texture holds Gaussianised, PCA-decorrelated colour in RGB and a "priority" value in A (see TextureBake.h).
// Every mode decodes through the same LUT, so they all use exactly the same texture memory.
//
//   mode 0  naive repeat
//   mode 1  random offset + rotation per square cell (shows why randomising alone gives seams)
//   mode 2  hex tiling, linear blend of colours (seams gone, but contrast washes out / ghosting)
//   mode 3  hex tiling, histogram-preserving blend in Gaussian space (contrast & colour statistics kept)
//   mode 4  mode 3 + priority-weighted blending (features win over background, crisp transitions)
//   mode 5  mode 4 + low-frequency macro variation applied in Gaussian space

cbuffer Frame : register(b0)
{
    row_major float4x4 ViewProj;
    float4 CameraPos;   // xyz camera position, w time
    float4 BasisRow0;   // xyz: row of the PCA basis (decorrelated -> sRGB), w: mean
    float4 BasisRow1;
    float4 BasisRow2;
    float4 FogColor;    // rgb linear, w density
    float4 Params0;     // x metres per texture repeat, y cell density (cells per repeat), z blend sharpness, w priority strength
    float4 Params1;     // x macro strength, y ground half extent, z split position (pixels), w exposure
    uint4  Flags0;      // x mode, y split screen, z overlay, w rotation
    uint4  Flags1;      // x view (0 final, 1 raw Gaussian data, 2 priority), y mip count
};

Texture2D<float4>        Tex  : register(t0);
StructuredBuffer<float4> Lut  : register(t1);
SamplerState             Samp : register(s0);

static const uint  LUT_SIZE  = 256;
static const float HEX_SCALE = 3.4641016; // 2*sqrt(3): one triangle-grid unit per (1/HEX_SCALE) texture repeats
static const float TWO_PI    = 6.2831853;

struct VSOut
{
    float4 pos   : SV_Position;
    float3 world : WORLDPOS;
};

VSOut VSMain(uint id : SV_VertexID)
{
    static const float2 corners[6] = { float2(-1, -1), float2(-1, 1), float2(1, 1),
                                       float2(-1, -1), float2(1, 1),  float2(1, -1) };
    VSOut o;
    float2 c = corners[id] * Params1.y;
    o.world  = float3(c.x, 0.0, c.y);
    o.pos    = mul(ViewProj, float4(o.world, 1.0));
    return o;
}

// ============================================================================================ hashing
uint HashU(uint x)
{
    x ^= x >> 16; x *= 0x7feb352dU;
    x ^= x >> 15; x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}
uint  Hash2(int2 p) { return HashU(asuint(p.x) * 0x8da6b343U ^ HashU(asuint(p.y) * 0xd8163841U + 0x9e3779b9U)); }
float U01(uint h)   { return float(h >> 8) * (1.0 / 16777216.0); }

// ============================================================================================ decode
// Gaussian value -> decorrelated colour for one mip level of the LUT.
float3 LutFetch(float3 g, uint mip)
{
    float3 f  = saturate(g) * (LUT_SIZE - 1);
    uint3  i0 = (uint3)f;
    uint3  i1 = min(i0 + 1, LUT_SIZE - 1);
    float3 t  = f - (float3)i0;
    uint   b  = mip * LUT_SIZE;
    float3 p;
    p.x = lerp(Lut[b + i0.x].x, Lut[b + i1.x].x, t.x);
    p.y = lerp(Lut[b + i0.y].y, Lut[b + i1.y].y, t.y);
    p.z = lerp(Lut[b + i0.z].z, Lut[b + i1.z].z, t.z);
    return p;
}

// Gaussian space -> sRGB. The LUT is per mip because averaging Gaussian values shrinks their variance; a mip-aware
// LUT maps each level back to the histogram of the correctly filtered source.
float3 Decode(float3 g, float lod)
{
    float maxMip = float(Flags1.y) - 1.0;
    lod = clamp(lod, 0.0, maxMip);
    uint  m0 = (uint)lod;
    uint  m1 = min(m0 + 1, (uint)maxMip);
    float3 p = lerp(LutFetch(g, m0), LutFetch(g, m1), lod - (float)m0);
    float3 srgb = float3(dot(BasisRow0.xyz, p), dot(BasisRow1.xyz, p), dot(BasisRow2.xyz, p)) +
                  float3(BasisRow0.w, BasisRow1.w, BasisRow2.w);
    return saturate(srgb);
}

float3 SrgbToLinear(float3 c)
{
    return c <= 0.04045 ? c / 12.92 : pow(abs((c + 0.055) / 1.055), 2.4);
}

// ============================================================================================ per-cell transform
// Samples the texture with a random offset (and optionally rotation) chosen by the cell id. Gradients are
// transformed analytically, so mip selection stays continuous across cell borders.
float4 SampleCell(float2 uv, float2 dx, float2 dy, float2 pivot, int2 cellId, out float3 debugColor)
{
    uint   h      = Hash2(cellId);
    float2 offset = float2(U01(h), U01(HashU(h ^ 0x68bc21ebU)));
    float  angle  = Flags0.w != 0 ? U01(HashU(h ^ 0x02e5be93U)) * TWO_PI : 0.0;
    float  s, c;
    sincos(angle, s, c);
    float2x2 R = float2x2(c, -s, s, c);
    debugColor = float3(U01(HashU(h + 1)), U01(HashU(h + 2)), U01(HashU(h + 3)));
    return Tex.SampleGrad(Samp, mul(R, uv - pivot) + offset, mul(R, dx), mul(R, dy));
}

// ============================================================================================ hex (triangle) grid
// Barycentric weights of the triangle containing st and its three vertices. Each vertex owns a hexagonal region
// where its weight is the largest (Heitz & Neyret 2018, Mikkelsen 2022).
void TriangleGrid(float2 st, out float3 w, out int2 v1, out int2 v2, out int2 v3)
{
    float2 skewed = float2(st.x - 0.57735027 * st.y, 1.15470054 * st.y);
    int2   base   = (int2)floor(skewed);
    float3 t      = float3(frac(skewed), 0.0);
    t.z = 1.0 - t.x - t.y;
    float s  = t.z < 0.0 ? 1.0 : 0.0;
    float s2 = 2.0 * s - 1.0;
    w = float3(-t.z * s2, s - t.y * s2, s - t.x * s2);
    int is = (int)s;
    v1 = base + int2(is, is);
    v2 = base + int2(is, 1 - is);
    v3 = base + int2(1 - is, is);
}

float2 GridVertexToST(int2 v)
{
    float2 f = float2(v);
    return float2(f.x + 0.5 * f.y, 0.8660254 * f.y);
}

struct HexSamples
{
    float4 c[3];      // raw texels: Gaussian rgb + priority
    float3 w;         // barycentric weights
    float3 debug[3];  // per-vertex debug colour
};

HexSamples SampleHex(float2 uv, float2 dx, float2 dy)
{
    HexSamples r;
    float scale = Params0.y * HEX_SCALE;
    int2 v[3];
    TriangleGrid(uv * scale, r.w, v[0], v[1], v[2]);
    [unroll] for (int i = 0; i < 3; ++i)
        r.c[i] = SampleCell(uv, dx, dy, GridVertexToST(v[i]) / scale, v[i], r.debug[i]);
    return r;
}

// Sharpen the barycentric weights and bias them by each sample's priority, like a height blend: where tiles
// overlap, the stone wins over the dirt instead of both fading to a muddy average.
float3 PriorityWeights(HexSamples h)
{
    float3 pri = float3(h.c[0].a, h.c[1].a, h.c[2].a);
    float3 W   = exp2(Params0.z * log2(max(h.w, 1e-4)) + pri * (8.0 * Params0.w));
    return W / (W.x + W.y + W.z);
}

// Histogram-preserving blend. A weighted sum of Gaussians with mean 0.5 is Gaussian with variance sum(W^2)*var;
// dividing by sqrt(sum(W^2)) restores the original variance, so the blend has the same contrast and the same
// histogram (after the LUT) as the source texture - no washed-out zones between tiles.
float4 GaussianBlend(HexSamples h, float3 W)
{
    float4 g = 0;
    [unroll] for (int i = 0; i < 3; ++i)
    {
        g.rgb += W[i] * (h.c[i].rgb - 0.5);
        g.a   += W[i] * h.c[i].a;
    }
    g.rgb = g.rgb * rsqrt(dot(W, W)) + 0.5;
    return g;
}

// ============================================================================================ macro variation
// Four independent gradient-noise channels from one lattice: two hashes per lattice point give eight 8-bit
// gradient components. Much cheaper than four separate noises, plenty for low-frequency variation.
float4 GradientNoise4(float2 p)
{
    int2   i = (int2)floor(p);
    float2 f = frac(p);
    float2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float4 v[4];
    [unroll] for (int c = 0; c < 4; ++c)
    {
        int2   o  = int2(c & 1, c >> 1);
        uint   h0 = Hash2(i + o);
        uint   h1 = HashU(h0);
        float4 gx = float4((h0 >> uint4(0, 8, 16, 24)) & 0xff) * (2.0 / 255.0) - 1.0;
        float4 gy = float4((h1 >> uint4(0, 8, 16, 24)) & 0xff) * (2.0 / 255.0) - 1.0;
        float2 d  = f - float2(o);
        v[c] = gx * d.x + gy * d.y;
    }
    return lerp(lerp(v[0], v[1], u.x), lerp(v[2], v[3], u.x), u.y) * 1.4;
}

float4 Fbm4(float2 p)
{
    const float2x2 rot = float2x2(0.8, -0.6, 0.6, 0.8);
    float4 sum = 0.0;
    float  amp = 0.5;
    [unroll] for (int o = 0; o < 3; ++o)
    {
        sum += amp * GradientNoise4(p);
        p = mul(rot, p) * 2.03 + 17.1;
        amp *= 0.5;
    }
    return sum;
}

// Variation applied in Gaussian space. Shifting a Gaussian channel moves us along the texture's own histogram,
// so regions get darker/lighter or drift in hue *using colours the texture already contains*. Scaling it changes
// local contrast (rougher vs smoother patches). No new texture data is needed.
float3 ApplyMacro(float3 g, float2 worldXZ)
{
    float k  = Params1.x;
    float4 n = Fbm4(worldXZ / 40.0);
    float3 centred = g - 0.5;
    centred *= 1.0 + 0.35 * k * n.w;
    centred += k * float3(0.14 * n.x, 0.10 * n.y, 0.08 * n.z);
    return centred + 0.5;
}

// ============================================================================================ debug helpers
float GridLine(float2 p, float2 fw)
{
    float2 d = abs(frac(p - 0.5) - 0.5) / max(fw, 1e-6);
    return 1.0 - saturate(min(d.x, d.y) - 0.5);
}

// ============================================================================================ pixel shader
float4 PSMain(VSOut input) : SV_Target
{
    float2 uv  = input.world.xz / Params0.x;
    float2 dx  = ddx(uv);
    float2 dy  = ddy(uv);
    float2 fw  = abs(dx) + abs(dy);
    float  lod = Tex.CalculateLevelOfDetail(Samp, uv);

    uint mode = Flags0.x;
    if (Flags0.y != 0 && input.pos.x < Params1.z)
        mode = 0; // split screen: left side is always the naive reference

    float4 g           = 0;     // Gaussian-space rgb + priority
    float3 srgb        = 0;
    bool   decoded     = false;
    float3 overlayTint = 0;
    float  overlayLine = 0;
    bool   hasTint     = false;

    if (mode == 0)
    {
        g = Tex.SampleGrad(Samp, uv, dx, dy);
        overlayLine = GridLine(uv, fw);
    }
    else if (mode == 1)
    {
        float  density = Params0.y * HEX_SCALE * 0.5; // square cells about the size of the hexes in modes 3-6
        float2 p       = uv * density;
        int2   cell    = (int2)floor(p);
        g = SampleCell(uv, dx, dy, (float2(cell) + 0.5) / density, cell, overlayTint);
        hasTint     = true;
        overlayLine = GridLine(p, fw * density);
    }
    else
    {
        HexSamples h = SampleHex(uv, dx, dy);
        float3 W = mode >= 4 ? PriorityWeights(h) : h.w;

        if (mode == 2)
        {
            // What most people try first: decode each sample, then cross-fade colours.
            srgb    = W.x * Decode(h.c[0].rgb, lod) + W.y * Decode(h.c[1].rgb, lod) + W.z * Decode(h.c[2].rgb, lod);
            g       = W.x * h.c[0] + W.y * h.c[1] + W.z * h.c[2];
            decoded = true;
        }
        else
        {
            g = GaussianBlend(h, W);
            if (mode >= 5)
                g.rgb = ApplyMacro(g.rgb, input.world.xz);
        }

        overlayTint = W.x * h.debug[0] + W.y * h.debug[1] + W.z * h.debug[2];
        hasTint     = true;
        float3 w  = h.w;
        float  m1 = max(w.x, max(w.y, w.z));
        float  m2 = w.x + w.y + w.z - m1 - min(w.x, min(w.y, w.z));
        float  edgeWidth = (fw.x + fw.y) * Params0.y * HEX_SCALE * 1.5;
        overlayLine = 1.0 - saturate((m1 - m2) / max(edgeWidth, 1e-6));
    }

    if (!decoded)
        srgb = Decode(g.rgb, lod);

    if (Flags1.x == 1)
        srgb = saturate(g.rgb); // what is actually stored in the texture (after blending)
    else if (Flags1.x == 2)
        srgb = g.aaa;           // priority channel

    if (Flags0.z != 0)
    {
        // Fade grid lines out once cells get too small on screen, otherwise they alias into a solid colour.
        float cellsPerPixel = (fw.x + fw.y) * 0.5 * (mode >= 2 ? Params0.y * HEX_SCALE : (mode == 1 ? Params0.y * HEX_SCALE * 0.5 : 1.0));
        overlayLine *= saturate(1.5 - cellsPerPixel * 12.0);
        if (hasTint)
            srgb = lerp(srgb, overlayTint, 0.45);
        srgb = lerp(srgb, float3(1.0, 0.95, 0.2), overlayLine * 0.9);
    }

    float3 col  = SrgbToLinear(srgb) * Params1.w;
    float  dist = length(input.world - CameraPos.xyz);
    float  fog  = 1.0 - exp(-dist * FogColor.w);
    col = lerp(col, FogColor.rgb, fog);

    if (Flags0.y != 0 && abs(input.pos.x - Params1.z) < 1.5)
        col = float3(1.0, 1.0, 1.0);

    return float4(col, 1.0);
}

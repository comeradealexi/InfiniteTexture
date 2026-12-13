// Ground.hlsl - one huge quad, one texture, many ways of tiling it.
//
// The texture holds Gaussianised, PCA-decorrelated colour in RGB and a "priority" value in A (see TextureBake.h).
// Priority doubles as a height map. Every technique decodes through the same LUT, so they all use exactly the
// same texture memory.
//
// Tiling methods (Frame.method):
//   METHOD_NAIVE         plain repeat
//   METHOD_RANDOM_CELLS  random offset + rotation per square cell (shows why randomising alone gives seams)
//   METHOD_HEX           3 randomly transformed samples blended per pixel (Heitz & Neyret 2018, Mikkelsen 2022)
//   METHOD_WANG          Wang tiles: needs the texture baked as a Wang atlas; one sample, no blending
// Hex blends (Frame.blend): BLEND_LINEAR colour cross-fade, BLEND_HISTOGRAM variance-preserving blend in Gaussian
// space, BLEND_STOCHASTIC one randomly chosen sample per pixel, averaged over frames by TAA.
//
// Layered on top: landmark suppression, texture bombing, macro variation (procedural or from the texture
// itself), height-based lighting, parallax occlusion mapping, puddles and snow.

#include "ShaderShared.h"

ConstantBuffer<GroundConstants>  Frame    : register(b0);
ConstantBuffer<FeatureConstants> Features : register(b1);

Texture2D<float4>        Tex  : register(t0);
StructuredBuffer<float4> Lut  : register(t1);
SamplerState             Samp : register(s0);

static const uint  LUT_SIZE  = 256;
static const float HEX_SCALE = 3.4641016; // 2*sqrt(3)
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
    float2 c = corners[id] * Frame.groundHalfExtent;
    o.world  = float3(c.x, 0.0, c.y);
    o.pos    = mul(Frame.viewProj, float4(o.world, 1.0));
    return o;
}

// ============================================================================================ hashing / noise
uint HashU(uint x)
{
    x ^= x >> 16; x *= 0x7feb352dU;
    x ^= x >> 15; x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}
uint   Hash2(int2 p) { return HashU(asuint(p.x) * 0x8da6b343U ^ HashU(asuint(p.y) * 0xd8163841U + 0x9e3779b9U)); }
float  U01(uint h)   { return float(h >> 8) * (1.0 / 16777216.0); }
float2 Rand2(uint h) { return float2(U01(h), U01(HashU(h ^ 0x68bc21ebU))); }

// Interleaved gradient noise: a cheap, well distributed per-pixel random number for stochastic choices.
float Ign(float2 p) { return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))); }

// Four independent gradient-noise channels from one lattice.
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

// ============================================================================================ decode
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

// Gaussian space -> sRGB, through the LUT of the mip level being sampled.
float3 Decode(float3 g, float lod)
{
    float maxMip = float(Frame.mipCount) - 1.0;
    lod = clamp(lod, 0.0, maxMip);
    uint  m0 = (uint)lod;
    uint  m1 = min(m0 + 1, (uint)maxMip);
    float3 p = lerp(LutFetch(g, m0), LutFetch(g, m1), lod - (float)m0);
    float3 srgb = float3(dot(Frame.basisRow[0].xyz, p), dot(Frame.basisRow[1].xyz, p), dot(Frame.basisRow[2].xyz, p)) +
                  float3(Frame.basisRow[0].w, Frame.basisRow[1].w, Frame.basisRow[2].w);
    return saturate(srgb);
}

float3 SrgbToLinear(float3 c)
{
    return c <= 0.04045 ? c / 12.92 : pow(abs((c + 0.055) / 1.055), 2.4);
}

// ============================================================================================ cell transforms
struct Xform
{
    float2   offset; // where the cell's pivot lands in the texture
    float2x2 R;      // rotation uv -> texture
    float3   dbg;    // debug colour
    float    suppress; // 1 if landmark control hides the landmarks of this cell
};

// Random rotation angle: uniform in [-maxRotation, maxRotation], plus an optional random 180 degree turn.
// Directional textures (ripples, planks, tracks) keep their direction with a small range and/or flips only.
float RandomAngle(uint h)
{
    float angle = (U01(h) * 2.0 - 1.0) * Frame.maxRotation;
    if (Frame.flip180 != 0 && (HashU(h ^ 0x1b873593U) & 1) != 0)
        angle += TWO_PI * 0.5;
    return angle;
}

// Random transform for a cell. With landmark control on, each cell keeps the texture's landmarks only with
// probability Frame.landmarkKeep; otherwise they are suppressed in that cell (see LandmarkFactors).
Xform CellXform(int2 id, uint salt, bool landmarks)
{
    uint h = Hash2(id) ^ salt;
    Xform x;
    x.offset   = Rand2(h);
    x.suppress = (landmarks && Features.landmarkCount > 0 && U01(HashU(h ^ 0x5bd1e995U)) >= Frame.landmarkKeep) ? 1.0 : 0.0;
    float s, c;
    sincos(RandomAngle(HashU(h ^ 0x02e5be93U)), s, c);
    x.R   = float2x2(c, -s, s, c);
    x.dbg = float3(U01(HashU(h + 1)), U01(HashU(h + 2)), U01(HashU(h + 3)));
    return x;
}

float2 XformUV(Xform x, float2 uv, float2 pivot)
{
    return mul(x.R, uv - pivot) + x.offset;
}

float4 SampleXform(Xform x, float2 uv, float2 pivot, float2 dx, float2 dy, out float2 tuv)
{
    tuv = XformUV(x, uv, pivot);
    return Tex.SampleGrad(Samp, tuv, mul(x.R, dx), mul(x.R, dy));
}

// d(height)/d(texture uv) by finite differences one texel (at the current mip) apart.
float2 TexHeightGrad(float2 tuv, float h0, float2 tdx, float2 tdy, float lod)
{
    float e  = exp2(max(lod, 0.0)) * Frame.invTextureWidth;
    float hx = Tex.SampleGrad(Samp, tuv + float2(e, 0.0), tdx, tdy).a;
    float hy = Tex.SampleGrad(Samp, tuv + float2(0.0, e), tdx, tdy).a;
    return float2(hx - h0, hy - h0) / e;
}

bool InLandmark(float2 tuv)
{
    for (uint i = 0; i < Features.landmarkCount; ++i)
    {
        float2 d = tuv - Features.landmarks[i].xy;
        d -= round(d);
        if (length(d) < Features.landmarks[i].z)
            return true;
    }
    return false;
}

// Soft 0..1 mask of the landmark regions (radius scaled by the influence slider).
float LandmarkMask(float2 tuv)
{
    float m = 0.0;
    for (uint i = 0; i < Features.landmarkCount; ++i)
    {
        float2 d = tuv - Features.landmarks[i].xy;
        d -= round(d);
        float r = Features.landmarks[i].z * Frame.landmarkRadiusScale;
        m = max(m, smoothstep(r * 1.35, r, length(d))); // fully hidden out to the landmark's radius
    }
    return m;
}

// ============================================================================================ hex (triangle) grid
struct HexGrid
{
    float3 w;        // barycentric weights
    int2   v[3];     // vertex ids
    float2 pivot[3]; // vertex positions in uv
};

HexGrid MakeHexGrid(float2 uv, float scale)
{
    HexGrid g;
    float2 st     = uv * scale;
    float2 skewed = float2(st.x - 0.57735027 * st.y, 1.15470054 * st.y);
    int2   base   = (int2)floor(skewed);
    float3 t      = float3(frac(skewed), 0.0);
    t.z = 1.0 - t.x - t.y;
    float s  = t.z < 0.0 ? 1.0 : 0.0;
    float s2 = 2.0 * s - 1.0;
    g.w = float3(-t.z * s2, s - t.y * s2, s - t.x * s2);
    int is = (int)s;
    g.v[0] = base + int2(is, is);
    g.v[1] = base + int2(is, 1 - is);
    g.v[2] = base + int2(1 - is, is);
    [unroll] for (int i = 0; i < 3; ++i)
    {
        float2 f = float2(g.v[i]);
        g.pivot[i] = float2(f.x + 0.5 * f.y, 0.8660254 * f.y) / scale;
    }
    return g;
}

float3 PriorityWeights(float3 w, float3 pri)
{
    float3 W = exp2(Frame.sharpness * log2(max(w, 1e-4)) + pri * (8.0 * Frame.priorityStrength));
    return W / (W.x + W.y + W.z);
}

float3 SharpWeights(float3 w)
{
    float3 W = exp2(Frame.sharpness * log2(max(w, 1e-4)));
    return W / (W.x + W.y + W.z);
}

// Landmark control for hex tiling. A cell that rolled "suppress" gets ~zero blend weight inside landmark regions,
// so the two overlapping neighbour cells fill the hole (the variance-preserving blend keeps contrast). Moving the
// offset instead cannot work: a hex cell spans a large part of the texture, so no offset avoids every landmark.
// Returns per-vertex weight multipliers; 'amount' = how much suppression happened (debug).
float3 LandmarkFactors(Xform xf[3], float2 tuv[3], out float3 amount)
{
    [unroll] for (int i = 0; i < 3; ++i)
    {
        amount[i] = 0.0;
        [branch] if (xf[i].suppress > 0.0)
            amount[i] = LandmarkMask(tuv[i]);
    }
    return lerp(1.0, 1e-4, amount);
}

float3 ApplyFactors(float3 W, float3 f)
{
    W *= f;
    return W / max(W.x + W.y + W.z, 1e-8);
}

// ============================================================================================ surface
struct Surface
{
    float4 g;        // Gaussian rgb + height (priority)
    float2 hgrad;    // d height / d world (per metre)
    float3 srgb;     // decoded colour, only when decoded == true
    bool   decoded;
    float3 tint;     // debug: random transform colour
    float  edge;     // debug: cell borders
    float  landmark; // debug: fraction of this pixel taken from a landmark region
    float  suppressed; // debug: weight moved away from landmarks by landmark control
    float  bomb;     // debug: fraction from texture bombing
    float2 tuv;      // debug: texture coordinate read (the dominant sample's, where samples blend)
};

struct Ctx
{
    uint   method;
    uint   blend;
    bool   priority;
    bool   landmarks;
    bool   needGrad;
    bool   debugLandmarks;
    float  lod;
    float2 fw;
    float2 pixel;
};

// Wang corner tiles: every lattice vertex gets a colour (0 or 1) from a hash, so the four tiles around a vertex
// agree on it. A tile's four corner colours form a 4-bit code, and a table from the bake says where the tile with
// that code sits in the 4x4 atlas. Tiles are a quarter of the texture across, unless the bake fitted them to a
// regular pattern (a whole number of pattern periods): Features.wangTiles says how many fit in one repeat.
uint CornerColour(int2 vertex) { return (Hash2(vertex ^ int2(0x1d3, 0x2f1)) >> 9) & 1; }

float2 WangAtlasUV(float2 uv, out float2 tileCoord)
{
    tileCoord = uv * Features.wangTiles;
    int2 t    = (int2)floor(tileCoord);
    uint code = CornerColour(t) | CornerColour(t + int2(1, 0)) << 1 | CornerColour(t + int2(0, 1)) << 2 |
                CornerColour(t + int2(1, 1)) << 3;
    // Pick the component explicitly: indexing a constant-buffer vector with a dynamic index (wangTile[i][j])
    // returned wrong entries here and made a few tiles dominate.
    uint4 row  = Features.wangTile[code >> 2];
    uint tile  = (code & 2) != 0 ? ((code & 1) != 0 ? row.w : row.z) : ((code & 1) != 0 ? row.y : row.x);
    float2 cell = float2(tile % WANG_TILES_PER_SIDE, tile / WANG_TILES_PER_SIDE);
    return (cell + frac(tileCoord)) / WANG_TILES_PER_SIDE;
}

float GridLine(float2 p, float2 fw)
{
    float2 d = abs(frac(p - 0.5) - 0.5) / max(fw, 1e-6);
    return 1.0 - saturate(min(d.x, d.y) - 0.5);
}

Surface EvalSurface(Ctx ctx, float2 uv, float2 dx, float2 dy)
{
    Surface s;
    s.g = 0; s.hgrad = 0; s.srgb = 0; s.decoded = false; s.tint = 0; s.edge = 0;
    s.landmark = 0; s.suppressed = 0; s.bomb = 0; s.tuv = uv;
    const float tile = Frame.tileSize;

    if (ctx.method == METHOD_NAIVE)
    {
        s.g = Tex.SampleGrad(Samp, uv, dx, dy);
        if (ctx.needGrad)
            s.hgrad = TexHeightGrad(uv, s.g.a, dx, dy, ctx.lod) / tile;
        s.edge = GridLine(uv, ctx.fw);
        if (ctx.debugLandmarks)
            s.landmark = InLandmark(uv) ? 1.0 : 0.0;
    }
    else if (ctx.method == METHOD_RANDOM_CELLS)
    {
        float  density = Frame.cellDensity * HEX_SCALE * 0.5; // square cells about the size of the hexes
        float2 p       = uv * density;
        int2   cell    = (int2)floor(p);
        Xform  x       = CellXform(cell, 0, false); // one sample per pixel: nothing to fill a hole with
        float2 tuv;
        s.g = SampleXform(x, uv, (float2(cell) + 0.5) / density, dx, dy, tuv);
        if (ctx.needGrad)
            s.hgrad = mul(TexHeightGrad(tuv, s.g.a, mul(x.R, dx), mul(x.R, dy), ctx.lod), x.R) / tile;
        s.tint  = x.dbg;
        s.tuv   = tuv;
        s.edge  = GridLine(p, ctx.fw * density);
        if (ctx.debugLandmarks)
            s.landmark = InLandmark(tuv) ? 1.0 : 0.0;
    }
    else if (ctx.method == METHOD_HEX)
    {
        float   scale = Frame.cellDensity * HEX_SCALE;
        HexGrid hg    = MakeHexGrid(uv, scale);
        Xform   xf[3];
        float2  tuv[3];
        [unroll] for (int i = 0; i < 3; ++i)
        {
            xf[i]  = CellXform(hg.v[i], 0, ctx.landmarks);
            tuv[i] = XformUV(xf[i], uv, hg.pivot[i]);
        }
        // (Not a ?: - HLSL evaluates both sides of it, which would run the landmark loops for every pixel.)
        float3 lmAmount = 0;
        float3 lmFactor = 1;
        [branch] if (ctx.landmarks)
            lmFactor = LandmarkFactors(xf, tuv, lmAmount);

        if (ctx.blend == BLEND_STOCHASTIC)
        {
            // Stochastic: choose ONE vertex per pixel with probability = its (sharpened) weight. One texture
            // fetch instead of three; TAA averages the choices over frames.
            float3 W = ApplyFactors(SharpWeights(hg.w), lmFactor);
            s.suppressed  = dot(W, lmAmount);
            float  r = frac(Ign(ctx.pixel) + Frame.noiseOffset);
            Xform  x = xf[2];
            float2 pv = hg.pivot[2];
            if (r < W.x)            { x = xf[0]; pv = hg.pivot[0]; }
            else if (r < W.x + W.y) { x = xf[1]; pv = hg.pivot[1]; }
            float2 suv;
            s.g = SampleXform(x, uv, pv, dx, dy, suv);
            if (ctx.needGrad)
                s.hgrad = mul(TexHeightGrad(suv, s.g.a, mul(x.R, dx), mul(x.R, dy), ctx.lod), x.R) / tile;
            s.tint  = x.dbg;
            s.tuv   = suv;
            if (ctx.debugLandmarks)
                s.landmark = InLandmark(suv) ? 1.0 : 0.0;
        }
        else
        {
            float4 c[3];
            [unroll] for (int i = 0; i < 3; ++i)
                c[i] = SampleXform(xf[i], uv, hg.pivot[i], dx, dy, tuv[i]);
            float3 W = ctx.priority ? PriorityWeights(hg.w, float3(c[0].a, c[1].a, c[2].a)) : hg.w;
            W = ApplyFactors(W, lmFactor);
            s.suppressed = dot(W, lmAmount);
            s.tuv = W.x >= W.y && W.x >= W.z ? tuv[0] : (W.y >= W.z ? tuv[1] : tuv[2]);

            if (ctx.blend == BLEND_LINEAR)
            {
                // What most people try first: decode each sample, then cross-fade colours.
                s.srgb    = W.x * Decode(c[0].rgb, ctx.lod) + W.y * Decode(c[1].rgb, ctx.lod) + W.z * Decode(c[2].rgb, ctx.lod);
                s.g       = W.x * c[0] + W.y * c[1] + W.z * c[2];
                s.decoded = true;
            }
            else
            {
                // Histogram-preserving: blend in Gaussian space and restore the variance.
                [unroll] for (int i = 0; i < 3; ++i)
                {
                    s.g.rgb += W[i] * (c[i].rgb - 0.5);
                    s.g.a   += W[i] * c[i].a;
                }
                s.g.rgb = s.g.rgb * rsqrt(dot(W, W)) + 0.5;
            }

            [unroll] for (int j = 0; j < 3; ++j)
            {
                if (ctx.needGrad)
                    s.hgrad += W[j] * mul(TexHeightGrad(tuv[j], c[j].a, mul(xf[j].R, dx), mul(xf[j].R, dy), ctx.lod), xf[j].R);
                s.tint  += W[j] * xf[j].dbg;
                if (ctx.debugLandmarks)
                    s.landmark += W[j] * (InLandmark(tuv[j]) ? 1.0 : 0.0);
            }
            // The height gradient averages to zero like the Gaussian colours, and blending it shrinks it the same
            // way, so it gets the same variance correction. Otherwise the lighting would wash out where samples blend.
            if (ctx.blend != BLEND_LINEAR)
                s.hgrad *= rsqrt(dot(W, W));
            s.hgrad /= tile;
        }

        float3 w  = hg.w;
        float  m1 = max(w.x, max(w.y, w.z));
        float  m2 = w.x + w.y + w.z - m1 - min(w.x, min(w.y, w.z));
        s.edge = 1.0 - saturate((m1 - m2) / max((ctx.fw.x + ctx.fw.y) * scale * 1.5, 1e-6));
    }
    else
    {
        float2 tc;
        float2 auv = WangAtlasUV(uv, tc);
        float2 k   = Features.wangTiles / WANG_TILES_PER_SIDE; // atlas UV per texture UV
        s.g = Tex.SampleGrad(Samp, auv, dx * k, dy * k);
        if (ctx.needGrad)
            s.hgrad = TexHeightGrad(auv, s.g.a, dx * k, dy * k, ctx.lod) * k / tile;
        s.edge = GridLine(tc, ctx.fw * Features.wangTiles);
        s.tuv  = auv; // a position in the atlas
        uint h = Hash2((int2)floor(tc));
        s.tint = float3(U01(HashU(h + 1)), U01(HashU(h + 2)), U01(HashU(h + 3)));
        if (ctx.debugLandmarks)
            s.landmark = InLandmark(auv) ? 1.0 : 0.0;
    }
    return s;
}

// Height only, for the parallax ray march. Same transforms and landmark suppression as EvalSurface.
// (Written with a single return: FXC reports false "uninitialized variable" warnings on early returns.)
float HeightAt(Ctx ctx, float2 uv, float2 dx, float2 dy)
{
    float h = 0.0;
    if (ctx.method == METHOD_NAIVE)
    {
        h = Tex.SampleGrad(Samp, uv, dx, dy).a;
    }
    else if (ctx.method == METHOD_RANDOM_CELLS)
    {
        float density = Frame.cellDensity * HEX_SCALE * 0.5;
        int2  cell    = (int2)floor(uv * density);
        Xform x       = CellXform(cell, 0, false);
        float2 tuv;
        h = SampleXform(x, uv, (float2(cell) + 0.5) / density, dx, dy, tuv).a;
    }
    else if (ctx.method == METHOD_HEX)
    {
        float   scale = Frame.cellDensity * HEX_SCALE;
        HexGrid hg    = MakeHexGrid(uv, scale);
        float3  a;
        Xform   xf[3];
        float2  tuv[3];
        [unroll] for (int i = 0; i < 3; ++i)
        {
            xf[i] = CellXform(hg.v[i], 0, ctx.landmarks);
            a[i]  = SampleXform(xf[i], uv, hg.pivot[i], dx, dy, tuv[i]).a;
        }
        float3 W = ctx.priority ? PriorityWeights(hg.w, a) : (ctx.blend == BLEND_STOCHASTIC ? SharpWeights(hg.w) : hg.w);
        [branch] if (ctx.landmarks)
        {
            float3 amount;
            W = ApplyFactors(W, LandmarkFactors(xf, tuv, amount));
        }
        h = dot(W, a);
    }
    else
    {
        float2 tc;
        float2 k = Features.wangTiles / WANG_TILES_PER_SIDE;
        h = Tex.SampleGrad(Samp, WangAtlasUV(uv, tc), dx * k, dy * k).a;
    }
    return h;
}

// The parallax ray march evaluates the height up to 64 times per pixel. For hex tiling that is the expensive part
// of the whole shader, so Frame.parallaxMode can trade accuracy for speed:
//   PARALLAX_EXACT     re-evaluate the full blend (hex grid, 3 hashed transforms, landmarks) at every step
//   PARALLAX_CACHED    keep the 3 transforms and blend weights from the start of the ray: 3 taps per step. The ray
//                      only moves a few centimetres, much less than a hex cell, so this is nearly identical.
//   PARALLAX_DOMINANT  march only the strongest of the 3 samples: 1 tap per step, wrong where samples blend.
struct HeightProbe
{
    Xform  xf[3];
    float2 pivot[3];
    float3 w;          // geometric weights at the start of the ray
    float3 lm;         // landmark suppression factors at the start of the ray
    Xform  domXf;      // the strongest sample at the start of the ray
    float2 domPivot;
};

HeightProbe MakeHeightProbe(Ctx ctx, float2 uv, float2 dx, float2 dy)
{
    HeightProbe p = (HeightProbe)0;
    HexGrid hg = MakeHexGrid(uv, Frame.cellDensity * HEX_SCALE);
    float3  a;
    float2  tuv[3];
    [unroll] for (int i = 0; i < 3; ++i)
    {
        p.xf[i]    = CellXform(hg.v[i], 0, ctx.landmarks);
        p.pivot[i] = hg.pivot[i];
        a[i]       = SampleXform(p.xf[i], uv, hg.pivot[i], dx, dy, tuv[i]).a;
    }
    p.w  = hg.w;
    p.lm = 1.0;
    [branch] if (ctx.landmarks)
    {
        float3 amount;
        p.lm = LandmarkFactors(p.xf, tuv, amount);
    }
    float3 W = ctx.priority ? PriorityWeights(hg.w, a) : hg.w;
    W = ApplyFactors(W, p.lm);
    p.domXf    = p.xf[2];
    p.domPivot = p.pivot[2];
    if (W.x >= W.y && W.x >= W.z)  { p.domXf = p.xf[0]; p.domPivot = p.pivot[0]; }
    else if (W.y >= W.z)           { p.domXf = p.xf[1]; p.domPivot = p.pivot[1]; }
    return p;
}

float ProbeHeight(Ctx ctx, HeightProbe p, float2 uv, float2 dx, float2 dy)
{
    float  h = 0.0;
    float2 tuv;
    [branch] if (Frame.parallaxMode == PARALLAX_DOMINANT)
    {
        h = SampleXform(p.domXf, uv, p.domPivot, dx, dy, tuv).a;
    }
    else
    {
        float3 a;
        [unroll] for (int i = 0; i < 3; ++i)
            a[i] = SampleXform(p.xf[i], uv, p.pivot[i], dx, dy, tuv).a;
        float3 W = p.w;
        if (ctx.priority)
            W = PriorityWeights(p.w, a);
        else if (ctx.blend == BLEND_STOCHASTIC)
            W = SharpWeights(p.w);
        h = dot(ApplyFactors(W, p.lm), a);
    }
    return h;
}

float MarchHeight(Ctx ctx, bool useProbe, HeightProbe p, float2 uv, float2 dx, float2 dy)
{
    float h = 0.0;
    [branch] if (useProbe)
        h = ProbeHeight(ctx, p, uv, dx, dy);
    else
        h = HeightAt(ctx, uv, dx, dy);
    return h;
}

// Parallax occlusion mapping on the priority/height channel: march the view ray down through the height field
// and return the uv where it hits. Fades out with distance, where the effect is sub-pixel anyway.
float2 ParallaxUV(Ctx ctx, float2 uv, float2 dx, float2 dy, float3 world)
{
    float3 V    = Frame.cameraPos - world;
    float  dist = length(V);
    V /= dist;
    float  fade   = saturate(1.0 - dist / Frame.parallaxFadeDistance);
    float2 result = uv;
    [branch] if (fade > 0.0)
    {
        float2 dir   = -V.xz / max(V.y, 0.1) * (Frame.parallaxDepth * fade / Frame.tileSize); // uv shift at full depth
        int    steps = (int)lerp(Frame.parallaxSteps, Frame.parallaxSteps * 0.5, V.y);
        float  step  = 1.0 / steps;

        const bool  useProbe = ctx.method == METHOD_HEX && Frame.parallaxMode != PARALLAX_EXACT;
        HeightProbe probe    = (HeightProbe)0;
        [branch] if (useProbe)
            probe = MakeHeightProbe(ctx, uv, dx, dy);

        float2 cur = uv;
        float  layer = 0.0, surf = 1.0 - MarchHeight(ctx, useProbe, probe, cur, dx, dy);
        float  prevLayer = layer, prevSurf = surf;
        [loop] for (int i = 0; i < 64 && i < steps && layer < surf; ++i)
        {
            prevLayer = layer;
            prevSurf  = surf;
            layer += step;
            cur   += dir * step;
            surf   = 1.0 - MarchHeight(ctx, useProbe, probe, cur, dx, dy);
        }
        // Linear interpolation between the last two steps for the intersection.
        float after  = surf - layer;
        float before = prevSurf - prevLayer;
        float t      = (after - before) != 0.0 ? after / (after - before) : 0.0;
        result = lerp(cur, cur - dir * step, saturate(t));
    }
    return result;
}

// Texture bombing: scatter extra copies of the texture's own stones (detected offline) over the surface, with
// random position, rotation and scale, composited by height so they sit on top of lower features.
void ApplyBombs(inout Surface s, Ctx ctx, float2 world, float2 dx, float2 dy)
{
    if (Features.spriteCount == 0)
        return;
    const float cell = Frame.bombCellSize;
    int2  bc   = (int2)floor(world / cell);
    float prob = Frame.bombProbability * saturate(0.55 + 1.5 * GradientNoise4(world / 25.0 + 91.7).x); // stony patches
    [loop] for (int j = -1; j <= 1; ++j)
    [loop] for (int i = -1; i <= 1; ++i)
    {
        int2 id = bc + int2(i, j);
        uint h  = HashU(Hash2(id) ^ 0x0b0b5eedU);
        if (U01(h) >= prob)
            continue;
        uint   h2  = HashU(h);
        float2 pos = (float2(id) + Rand2(h2)) * cell;
        float4 sp  = Features.sprites[HashU(h2 + 3) % Features.spriteCount];
        float  scl = lerp(Frame.bombScaleMin, Frame.bombScaleMax, U01(HashU(h2 + 1)));
        float  rW  = sp.z * Frame.tileSize * scl;
        float2 d   = world - pos;
        float  dl  = length(d);
        if (dl > rW)
            continue;
        float sn, cs;
        sincos(RandomAngle(HashU(h2 + 2)), sn, cs);
        float2x2 R   = float2x2(cs, -sn, sn, cs);
        float    k   = 1.0 / (Frame.tileSize * scl);
        float2   tuv = sp.xy + mul(R, d) * k;
        float2   tdx = mul(R, dx) / scl, tdy = mul(R, dy) / scl;
        float4   c   = Tex.SampleGrad(Samp, tuv, tdx, tdy);
        float    fade = 1.0 - smoothstep(0.6, 1.0, dl / rW);
        float    bh   = c.a * fade;
        float    t    = saturate((bh - s.g.a) * 12.0) * saturate(fade * 4.0);
        if (t <= 0.0)
            continue;
        float blod = ctx.lod - log2(scl);
        if (s.decoded)
            s.srgb = lerp(s.srgb, Decode(c.rgb, blod), t);
        if (ctx.needGrad)
            s.hgrad = lerp(s.hgrad, mul(TexHeightGrad(tuv, c.a, tdx, tdy, blod), R) * k * fade, t);
        s.g    = lerp(s.g, float4(c.rgb, max(bh, s.g.a)), t);
        s.bomb = max(s.bomb, t);
    }
}

// ============================================================================================ macro variation
// Low-frequency signal, 4 channels, roughly +-0.3.
float4 MacroSignal(uint mode, float2 world)
{
    float4 signal = 0;
    if (mode == MACRO_NOISE)
    {
        signal = Fbm4(world / 40.0);
    }
    else
    {
        // "Self" macro: the same texture, hex-tiled at a huge scale and read from a coarse mip, so the large-scale
        // variation has the texture's own character (its dirt patches become the macro patches). Normalised by the
        // mip's standard deviation so it has a predictable range. Three fetches, no procedural noise.
        float   mlod  = min(5.0, float(Frame.mipCount) - 3.0);
        float2  muv   = world / Frame.selfMacroScale;
        HexGrid hg    = MakeHexGrid(muv, 0.6 * HEX_SCALE);
        float4  g     = 0;
        [unroll] for (int i = 0; i < 3; ++i)
        {
            Xform x = CellXform(hg.v[i], 0x3c6ef372U, false);
            g += hg.w[i] * (Tex.SampleLevel(Samp, XformUV(x, muv, hg.pivot[i]), mlod) - 0.5);
        }
        g *= rsqrt(dot(hg.w, hg.w));
        signal = g / max(Features.mipStd[(uint)mlod], 1e-3) * 0.3;
    }
    return signal;
}

// Variation applied in Gaussian space: shifting moves along the texture's own histogram (only colours the
// texture already contains), scaling changes local contrast.
float3 ApplyMacro(float3 g, float4 n)
{
    float  k = Frame.macroStrength;
    float3 centred = g - 0.5;
    centred *= 1.0 + 0.35 * k * n.w;
    centred += k * float3(0.14 * n.x, 0.10 * n.y, 0.08 * n.z);
    return centred + 0.5;
}

// ============================================================================================ pixel shaders
// Wireframe view: drawn over the ground with the same vertex shader and FILL_MODE_WIREFRAME. The ground is one
// quad, two triangles: everything else on screen comes from the pixel shader.
float4 PSWire(VSOut input) : SV_Target
{
    return float4(1.0, 0.85, 0.1, 1.0);
}

float4 PSMain(VSOut input) : SV_Target
{
    float2 uv0 = input.world.xz / Frame.tileSize;
    float2 dx  = ddx(uv0);
    float2 dy  = ddy(uv0);

    Ctx ctx;
    ctx.method         = Frame.method;
    ctx.blend          = Frame.blend;
    ctx.priority       = Frame.priority != 0;
    ctx.landmarks      = Frame.landmarks != 0;
    ctx.needGrad       = Frame.lighting != 0 || Frame.view == VIEW_NORMALS;
    ctx.debugLandmarks = Frame.view == VIEW_LANDMARKS;
    ctx.lod            = Tex.CalculateLevelOfDetail(Samp, uv0);
    ctx.fw             = abs(dx) + abs(dy);
    ctx.pixel          = input.pos.xy;

    bool bombs = Frame.bombing != 0;
    uint macro = Frame.macroMode;
    bool pom   = Frame.parallax != 0;

    bool left = Frame.split != 0 && input.pos.x < Frame.splitX;
    if (left)
    {
        // Split screen: the left side is the naive reference; lighting and materials stay the same.
        ctx.method = METHOD_NAIVE; ctx.landmarks = false; bombs = false; macro = 0; pom = false;
    }

    float2 uv = uv0;
    [branch] if (pom) // not ?: which would evaluate the ray march either way
        uv = ParallaxUV(ctx, uv0, dx, dy, input.world);
    float2 world = uv * Frame.tileSize;

    Surface s = EvalSurface(ctx, uv, dx, dy);
    if (bombs)
        ApplyBombs(s, ctx, world, dx, dy);
    if (macro != 0 && !s.decoded)
        s.g.rgb = ApplyMacro(s.g.rgb, MacroSignal(macro, world));

    float3 srgb = s.decoded ? s.srgb : Decode(s.g.rgb, ctx.lod);
    float  h    = s.g.a;

    // ---- normal from the height gradient
    float3 up = float3(0.0, 1.0, 0.0);
    float3 n  = up;
    if (ctx.needGrad)
        n = normalize(float3(-s.hgrad.x * Frame.bumpHeight, 1.0, -s.hgrad.y * Frame.bumpHeight));

    // ---- materials driven by height
    float3 albedo = SrgbToLinear(srgb);
    float4 wn     = GradientNoise4(world / 28.0 - 17.3);
    float  puddle = 0.0;
    if (Frame.puddles > 0.0)
    {
        float wet     = saturate(0.5 + wn.x * 1.2);
        float level   = Frame.puddles * (0.1 + 0.6 * wet);
        puddle        = saturate((level - h) / 0.03);
        float wetness = saturate((level + 0.15 - h) / 0.15);
        albedo *= lerp(1.0, 0.45, wetness);
        n = normalize(lerp(n, up, puddle));
    }
    if (Frame.snow > 0.0)
    {
        float thr  = 1.0 - Frame.snow * 1.25 + 0.15 * wn.y;
        float snow = smoothstep(thr - 0.06, thr + 0.06, h * 0.85 + 0.15 * n.y);
        albedo = lerp(albedo, float3(0.80, 0.83, 0.88), snow);
        n      = normalize(lerp(n, up, snow * 0.6));
        puddle *= 1.0 - snow;
    }

    // ---- lighting
    float3 V   = normalize(Frame.cameraPos - input.world);
    float3 col = albedo;
    if (Frame.lighting != 0)
    {
        const float amb = 0.35;
        float ndl = saturate(dot(n, Frame.sunDir));
        col = albedo * (amb + Frame.sunIntensity * ndl) / (amb + Frame.sunIntensity * saturate(Frame.sunDir.y)); // flat ground keeps its brightness
    }
    if (puddle > 0.0)
    {
        float F = 0.02 + 0.98 * pow(1.0 - saturate(V.y), 5.0);
        col = lerp(col * 0.85, Frame.fogColor * 1.1, F * puddle);
        if (Frame.lighting != 0)
            col += pow(saturate(dot(reflect(-V, up), Frame.sunDir)), 400.0) * Frame.sunIntensity * 3.0 * puddle;
    }

    // ---- debug views
    uint view = Frame.view;
    if (view == VIEW_RAW)
        col = SrgbToLinear(saturate(s.g.rgb)); // what is actually stored in the texture (after blending)
    else if (view == VIEW_HEIGHT)
        col = SrgbToLinear(h.xxx);             // priority / height
    else if (view == VIEW_NORMALS)
        col = SrgbToLinear(n * 0.5 + 0.5);
    else if (view == VIEW_LANDMARKS)
    {
        col = lerp(col, float3(1.0, 0.0, 0.8), saturate(s.landmark) * 0.75);
        col = lerp(col, float3(0.0, 0.7, 1.0), saturate(s.suppressed) * 0.35);
    }
    else if (view == VIEW_CELL_BORDERS)
    {
        col = saturate(s.edge).xxx; // where cells or tiles meet: the seam metric measures contrast along these lines
    }
    else if (view == VIEW_UV)
    {
        // Red = u, green = v of the texel read, plus a faint 8x8 checker in blue to show orientation. A smooth
        // ramp repeating every metre is the naive repeat; rotated and offset ramps are the per-cell transforms.
        float2 f       = frac(s.tuv);
        float  checker = (uint(floor(f.x * 8.0)) + uint(floor(f.y * 8.0))) & 1;
        col = SrgbToLinear(float3(f, checker * 0.35));
    }
    else if (view == VIEW_WIREFRAME)
    {
        col *= 0.3; // dimmed, so the triangles drawn on top (PSWire) stand out
    }

    if (Frame.overlay != 0)
    {
        // Fade grid lines out once cells get too small on screen, otherwise they alias into a solid colour.
        float density = ctx.method == METHOD_HEX ? Frame.cellDensity * HEX_SCALE
                      : ctx.method == METHOD_RANDOM_CELLS ? Frame.cellDensity * HEX_SCALE * 0.5
                      : ctx.method == METHOD_WANG ? max(Features.wangTiles.x, Features.wangTiles.y) : 1.0;
        float cellsPerPixel = (ctx.fw.x + ctx.fw.y) * 0.5 * density;
        if (ctx.method != METHOD_NAIVE)
            col = lerp(col, SrgbToLinear(s.tint), 0.45);
        col = lerp(col, float3(1.0, 1.0, 1.0), s.bomb * 0.6);
        col = lerp(col, float3(1.0, 0.9, 0.1), s.edge * saturate(1.5 - cellsPerPixel * 12.0) * 0.9);
    }

    float dist = length(input.world - Frame.cameraPos);
    col = lerp(col, Frame.fogColor, 1.0 - exp(-dist * Frame.fogDensity));

    if (Frame.split != 0 && abs(input.pos.x - Frame.splitX) < 1.5)
        col = float3(1.0, 1.0, 1.0);

    return float4(col, 1.0);
}

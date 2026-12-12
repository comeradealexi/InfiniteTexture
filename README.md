# InfiniteTexture

A small D3D12 testbed for one question: **how do you tile a single texture across a huge area without the
player being able to see that it repeats?**

The rules:

* One flat quad, 8 km across. One texture.
* The shader can be as complex as it needs to be.
* The texture can be changed offline and can carry extra data, **but we don't add more textures.**

The demo runs six techniques side by side. Each one fixes a problem the previous one had. All six sample the
**same** 1024² RGBA8 texture. The only other data is a 44 KB lookup buffer and a 3×3 colour matrix.

| Naive repeat | Full technique (mode 6) |
|---|---|
| ![](docs/images/topdown_1_naive.jpg) | ![](docs/images/topdown_6_full.jpg) |

## Building and running

Requires Windows 10/11, a D3D12 GPU, Visual Studio 2022 (or any MSVC) and CMake 3.20+.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
```
```powershell
cmake --build build --config Release
```
```powershell
.\build\Release\InfiniteTexture.exe
```

* `InfiniteTexture.exe path\to\texture.png` uses your own texture (PNG, JPG and anything else WIC can decode)
  instead of the built-in procedural one. It should tile.
* `InfiniteTexture.exe --capture <dir>` renders every mode from fixed cameras to PNGs, writes the baked data
  as images, benchmarks each mode's GPU cost, then exits.

The shader is compiled at runtime from `shaders/Ground.hlsl` in the source tree. Edit it and press **F5** to
reload it.

### Controls

| Key | |
|---|---|
| `1`–`6` | technique (shown in the window title) |
| `Tab` | split screen: left = naive repeat, right = current mode. Drag the divider with the left mouse button |
| `G` | debug overlay: tile borders / cells / hexes, each tinted by its random transform |
| `V` | view: final colour / raw stored Gaussian data / priority channel |
| `R` | toggle per-cell rotation |
| `[` `]` | cell density · `-` `=` blend sharpness · `,` `.` macro variation strength |
| `WASD` `QE` | move (`Shift` = fast, mouse wheel = speed); hold right mouse button and drag to look |
| `F1`–`F4` | cameras: ground / mid / aerial / top-down |
| `F5` | recompile the shader |

The window title also shows the GPU time of the ground pass, measured with timestamp queries.

## The default texture

![](docs/images/source.jpg)

The default texture is a procedural "rocky dirt" that tiles seamlessly, generated at startup. Two **landmarks**
are placed in it on purpose: a dark stain and a large pale boulder. A unique feature like these is what makes
repetition easy to spot in real games. Your eye locks onto the boulder and then finds it again every 4 metres.

## The techniques

### 1. Naive repeat

![](docs/images/1_naive_mid.jpg)

`uv = worldPos.xz / 4m`. The boulder, the stain and the moss patches form an obvious lattice. From a distance
the lattice becomes a moiré grid.

### 2. Random offset and rotation per square cell

![](docs/images/2_randomcells_ground.jpg)

This is the first thing most people try. Split the plane into cells and give each cell a random UV offset and
rotation from a hash of its cell id. The texture gradients are rotated analytically and passed to `SampleGrad`,
so mip selection stays continuous across cells. The repetition is gone, but **every cell border is a hard seam**.
To hide the seams, the cells have to overlap and blend.

### 3. Hex tiling, linear colour blend

![](docs/images/3_hex_linear_ground.jpg)

Each pixel takes three samples, one for each vertex of the triangle grid it falls in. Each sample has its own
random offset and rotation. The three are blended with barycentric weights, and the region where a vertex
dominates is a hexagon. This follows Heitz & Neyret 2018 and Mikkelsen 2022 (references at the end).

The seams are gone, but a plain lerp of colours **washes out the contrast**. In the overlap zones you see
see-through, ghosted stones and a blurry, low-contrast blotchiness. That blotchiness is itself a visible pattern
at hexagon frequency.

### 4. Histogram-preserving blend (the offline step pays off here)

![](docs/images/4_hex_histo_ground.jpg)

The overlap zones lose contrast because averaging random values shrinks their variance. Heitz & Neyret's fix
needs the texture in a form where blending is well behaved, and **that is what the offline bake produces**. It
replaces the texture's contents. It does not add a texture.

1. **PCA-decorrelate** the RGB colours. Later steps process channels independently, and decorrelating first
   keeps that from inventing colours.
2. **Gaussianise** each decorrelated channel by rank. The pixel at quantile *q* is stored as
   `0.5 + Φ⁻¹(q)/6`, so every channel becomes a Gaussian with mean 0.5 and standard deviation 1/6.
3. Store an **inverse lookup table** (Gaussian value → original value) in a small structured buffer. This is
   not a texture.

A weighted sum of Gaussians is still Gaussian. In the shader, the three samples are blended as

```
G = 0.5 + Σ wᵢ (gᵢ − 0.5) / sqrt(Σ wᵢ²)
```

Dividing by `sqrt(Σ wᵢ²)` restores the original variance, so after the LUT the blend has **the same histogram
as the source texture everywhere**, including in the transition zones. The contrast stays.

**Mip-aware LUT.** Averaging Gaussian texels in the mip chain also narrows their distribution. One LUT for all
mips would make distant ground drift toward grey. So the bake builds **one LUT per mip level** by rank-matching
that level's stored values against the correctly box-filtered source at the same level. The shader blends
between the two nearest LUTs using `CalculateLevelOfDetail`. That costs 11 levels × 256 entries × 16 B = 44 KB.

The baked texture holds Gaussianised decorrelated colour in RGB and the priority channel in alpha (left: RGB,
right: alpha):

<img src="docs/images/baked_gaussian_rgb.jpg" width="49%"> <img src="docs/images/baked_priority_alpha.jpg" width="49%">

Mode 4 has its own weak spot. Wide soft transitions combine channels from different features. For example,
the luminance of a stone can combine with the chroma of moss, which tints the stone faintly green. Mode 5
handles this.

### 5. Priority-weighted blending (using the alpha channel)

![](docs/images/5_hex_priority_ground.jpg)

Alpha was free, so the bake puts a **priority** value there: luminance minus its local average, rank-normalised
to a uniform 0–1. In practice that is "how much this texel stands out from its surroundings". Stones score high
and the dirt between them scores low. The blend weights become

```
Wᵢ = wᵢ^sharpness · 2^(8 · strength · priorityᵢ)      (then normalised)
```

This works like a height blend. Where two hexes overlap, the stone of one hex is drawn on top of the dirt of the
other. The stones are not cross-faded. Transitions follow the outlines of features instead of the hexagon grid,
so the grid becomes very hard to see. The variance correction from mode 4 still applies, so the dirt between
stones keeps its contrast.

### 6. Macro variation in Gaussian space

| Mode 6, mid distance | Mode 6, ground level |
|---|---|
| ![](docs/images/6_full_mid.jpg) | ![](docs/images/6_full_ground.jpg) |

Up close, modes 4 and 5 already avoid repeating. At a few hundred metres, though, the ground becomes uniformly
the same, and the eye reads that as "texture". Mode 6 adds low-frequency procedural noise, but it applies the
noise **to the Gaussian values before the LUT**, not to the final colour:

* Shifting the first principal component (roughly luminance) moves a region along the texture's **own**
  histogram. That region gets more of the darker dirt or more of the pale stone.
* Shifting the other components moves it toward the texture's own hue variation, such as greener (mossier) or
  warmer.
* Scaling `(G − 0.5)` changes local contrast, giving rougher or smoother patches.

Since everything goes through the LUT, every colour produced is one the texture already contains. A colour
tint multiplied on top would not have that property.

Split screen at 90 m (left: naive, right: mode 6):

![](docs/images/split_6_full_aerial.jpg)

Debug overlay (`G`). Each hex has a random offset and rotation, and the overlay tints each hex by its
transform:

![](docs/images/overlay_6_full_mid.jpg)

## Cost

GPU time of the ground pass on an RTX 5060, full screen at 1600×900 with the top-down camera. Median of 300
frames, produced by `--capture`:

| Mode | GPU ms |
|---|---|
| 1 Naive repeat | 0.061 |
| 2 Random cells | 0.070 |
| 3 Hex, linear blend (3 LUT decodes) | 0.154 |
| 4 Hex, histogram-preserving (1 LUT decode) | 0.124 |
| 5 + priority blend | 0.124 |
| 6 + macro variation | 0.267 |

Notes on the numbers:

* Hex tiling costs about 3 texture fetches plus about 12 LUT fetches per pixel, roughly 2× naive. The
  histogram-preserving blend is *cheaper* than the naive linear blend, because it decodes once after blending
  instead of three times before.
* Most of mode 6's extra cost is the procedural noise, which is already reduced to one 4-channel, 3-octave
  gradient noise. On real terrain it could be computed per vertex, or replaced by sampling the same texture at
  a very coarse mip.

Memory: one 1024² RGBA8 texture with mips (5.6 MB, the same as the original) + a 44 KB LUT buffer + 48 bytes of
constants.

## Limitations and next steps

* **Baked lighting and rotation.** Random rotation is a big help against repetition, but it also rotates any
  baked light direction. The procedural texture uses only non-directional AO for that reason. For photo-sourced
  textures, press `R` to see the difference, or restrict rotation to small angles.
* **Structured textures** (bricks, planks, tiles) can't take random offsets or rotations. Those need Wang
  tiles or offsets snapped to the structure's period. All of that fits in one texture plus a tiny index table.
* **Normal maps.** The rule here is one texture, so there is no normal map. With a normal map, the same
  transform applies and the tangent-space normals get rotated by the cell's rotation. The priority channel could
  just as well come from a height map.
* **Multi-modal textures** (very distinct materials in one texture) still produce some chroma mixing in wide
  blend zones. Sharper priority weights (`=`) reduce it. Heitz & Neyret's full method also handles it better
  with a per-texture-optimised colour space.
* **8-bit Gaussian storage.** The tails of the Gaussian get few code values. The per-mip LUTs absorb most of
  the effect, but a 16-bit texture would be more accurate. That is still one texture, at 2× the memory.
* **Hex size is a trade-off.** Bigger hexes (`[`) keep large features intact. Smaller hexes (`]`) break up
  repetition faster but blend more often.

## Files

* `src/TextureBake.cpp` covers the procedural texture, PCA, Gaussianisation, priority channel, the mip chain
  and the per-mip inverse LUTs. This is the "offline" step. It runs at startup, which takes about 1 s for 1024².
* `shaders/Ground.hlsl` contains all six techniques.
* `src/main.cpp` covers the D3D12 setup, camera, input, capture and benchmark.

## References

* E. Heitz, F. Neyret, *High-Performance By-Example Noise using a Histogram-Preserving Blending Operator*, HPG 2018.
* T. Deliot, E. Heitz, *Procedural Stochastic Textures by Tiling and Blending*, GPU Zen 2, 2019.
* M. Mikkelsen, *Practical Real-Time Hex-Tiling*, JCGT 2022.
* I. Quilez, *Texture repetition* (article on iquilezles.org).

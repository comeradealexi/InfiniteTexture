# InfiniteTexture

**How do you cover kilometres of ground with a single texture without anyone noticing that it repeats?**

This repository is a small D3D12 testbed that answers that question step by step. It starts from the naive
repeat and adds one technique at a time: random cells, hex tiling, histogram-preserving blending, priority
blending, macro variation, Wang corner tiles, landmark control, texture bombing and height-based materials, with
stochastic sampling as a separate TAA mode. Each technique can be switched on live from a GUI, compared against
the naive version in split screen, and scored by objective metrics for repetition, seams and lost detail. The
README doubles as a tutorial and walks through them in order.

![Split screen from 90 m up: the naive repeat on the left, every technique on the right](docs/images/hero_split_aerial.jpg)

![Top-down: naive repeat vs everything on, with the repetition score of each](docs/images/topdown_naive_vs_everything.jpg)

## The challenge

* The world is one flat quad, 8 km across, covered by **one texture**.
* The shader may be as complex as it needs to be.
* The texture may be processed offline and may carry extra data, **but we may not add more textures**.

The last rule is what makes this interesting. Most tricks for hiding repetition (detail textures, variation
masks, blend layers) add textures. Here every technique samples the same 1024² RGBA8 texture. The only other
data is a 44 KB lookup table and a few hundred bytes of constants, all derived offline from the one source
image.

## Quick start

You need Windows 10 or 11, a D3D12 GPU, Visual Studio 2022 (MSVC) and CMake 3.20 or later.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
```
```powershell
cmake --build build --config Release
```
```powershell
.\build\Release\InfiniteTexture.exe
```

The demo starts on preset 9 ("Everything", no TAA) with a procedural texture generated at startup. To try real
textures, download the test suite (32 CC0 textures from [Poly Haven](https://polyhaven.com), about 25 MB) and
pick one under **Texture** at the top of the panel, or step through them with `[` and `]`. Four generated stress
tests are in the list even without the download.

```powershell
powershell -ExecutionPolicy Bypass -File tools\fetch_textures.ps1
```

You can also pass any tileable image on the command line: `InfiniteTexture.exe path\to\texture.png`.

![The GUI](docs/images/gui.jpg)

### Controls

The panel is ordered by what you need most: the texture and the presets at the top, then the tools to compare
(split screen, overlay, debug views, cameras), the tiling settings, and the optional techniques. Their collapsed
headers say whether each one is on. Below them are the measurements and an *Advanced* section with the bake
details, loading your own image, and display settings. Hover over a (?) for an explanation. Keyboard shortcuts
are listed in the panel too:

| Key | Action |
|---|---|
| `1`–`9` | presets 1–9 (the steps of this tutorial), none of which uses TAA |
| `Shift`+`1`, `Shift`+`2` | the TAA modes T1 and T2 |
| `[` `]` | previous / next texture in the library |
| `Tab` | split screen: the naive repeat on the left, the current settings on the right (drag the divider) |
| `G` | cell overlay: cells tinted by their random transform, cell borders, bombed stones in white |
| `V` | cycle the view: final, raw stored data, height, normals, landmark highlight, cell borders, UV, wireframe |
| `I` | show every texture in use, on screen, alongside any view |
| `R` | cycle the rotation limit: any angle, ±15°, none |
| `F` | random 180° flips on / off |
| `L` | height-based lighting on / off |
| `P` | parallax occlusion mapping on / off |
| `K` | landmark control on / off |
| `B` | texture bombing on / off |
| `M` | cycle macro variation: off, noise, self |
| `T` | TAA on / off (off unless you turn it on) |
| `Space` | measure the current settings |
| `W` `A` `S` `D`, `Q` `E` | move (`Shift` is faster, the mouse wheel sets the speed); hold the right mouse button to look |
| `F1`–`F4` | cameras: ground, mid, aerial, top-down |
| `H` | hide / show the panel |
| `F5` | recompile the shaders (they are compiled at runtime from `shaders/`) |
| `Esc` | quit |

The panel shows the GPU time of each pass (ground, TAA resolve, UI) from timestamp queries, under *Advanced*.

### Debug views

Besides the final image, the *View* list shows the raw stored data, the height, the normals, the landmarks, the
cell borders, and two views that explain the renderer itself:

* **UV** colours each pixel by the texture coordinate it reads: red is u, green is v, with a faint 8×8 checker
  for orientation. Where samples blend it shows the dominant one, and for Wang tiles the position in the atlas.
  It is the quickest way to see what each method does to the texture:

  ![](docs/images/uv_views.jpg)

* **Wireframe** draws the ground's triangles over the dimmed image. There are two: the ground is one quad 8 km
  across, and the only line in view is its diagonal. The stones, their relief, the parallax and the lighting are
  all computed per pixel.

  ![](docs/images/wireframe.jpg)

**Textures in use** (`I`) can be shown alongside any view. It draws every texture the frame touches. The ground
pass reads exactly one texture, shown as its rgb (decorrelated, Gaussianised colour) and its alpha (priority and
height), plus the inverse LUT, a small buffer drawn here as curves. Everything else is a render target: the HDR
scene colour, the depth buffer and the TAA history.

![](docs/images/textures_in_use.jpg)

### Command line

| Command | What it does |
|---|---|
| `InfiniteTexture.exe [image]` | interactive demo, with the procedural texture or your own image |
| `InfiniteTexture.exe --capture <dir>` | renders every preset and feature from fixed cameras, saves the baked data as images, measures every preset (`measurements.txt`) and exits |
| `InfiniteTexture.exe --suite <dir>` | runs every preset on every texture in the library: `suite.tsv`, `textures.tsv` and comparison shots |
| `InfiniteTexture.exe --measure [image]` | prints the scores of every preset and the cost of each parallax mode, and exits |

All the images and numbers in this README come from these modes.

## The default texture

![](docs/images/bake_steps.jpg)

The procedural texture (1, above) is a tileable "rocky dirt": cracked earth, pebbles, stones and moss. It also
has two features placed there on purpose: a large pale boulder and a dark stain. Unique features like these are
what give repetition away in real games. Your eye finds the boulder, then finds it again every 4 metres. Images
2–4 are what the offline bake turns it into. They are explained in step 4.

---

# Tutorial

## Step 1: the naive repeat

`uv = worldPosition.xz / tileSize`. Nothing else.

![](docs/images/methods_ground.jpg)

The top-left image is the naive repeat at ground level. The boulder, the stain and the moss patches line up in
an obvious grid, and in the distance the grid turns into a moiré pattern. The rest of this tutorial fixes that.
The other three images are steps 2–4.

## Step 2: give every cell a random transform

Split the plane into square cells. A hash of each cell's id gives it a random UV offset and rotation, so
neighbouring cells show different parts of the texture. The texture gradients are rotated with the UVs and
passed to `SampleGrad`, so mip selection stays continuous across the transform.

Rotation is very effective, but it also turns anything with a direction: ripples, planks, tracks, baked
shadows. So the rotation is a range, *Max rotation* (180° means any angle), plus an option for random 180°
turns, which keep lines parallel. Directional textures in the test suite come with their own defaults, for
example ±15° plus flips for wind ripples (see [the showcase](#showcase-20-real-textures)).

The repetition is gone, but now **every cell border is a hard seam** (top right). One sample per pixel has
nothing to hide a seam with.

## Step 3: blend overlapping cells (hex tiling)

Instead of square cells, use a triangle grid. Every pixel lies in one triangle and takes **three samples**, one
for each vertex of the triangle, each with that vertex's random transform. They are blended with the pixel's
barycentric weights. The area where one vertex dominates is a hexagon, hence "hex tiling" (Heitz & Neyret 2018,
Mikkelsen 2022).

The seams are gone. But a plain linear blend of colours **washes out the contrast** (bottom left): where three
samples mix, the stones turn ghostly and see-through, and the ground gets a blotchy, low-contrast pattern at
hexagon frequency. Averaging random values shrinks their variance, so the blend looks flatter than the texture.

## Step 4: prepare the texture offline

The fix (Heitz & Neyret) needs the texture in a form where blending is well behaved. That is what the offline
bake in [`TextureBake.cpp`](src/TextureBake.cpp) produces. It **replaces** the texture's contents. It does not
add a texture.

1. **Decorrelate the colours with PCA.** The three RGB channels of a texture are strongly correlated. The bake
   rotates them onto their principal axes, so the next steps can treat each channel independently without
   inventing colours that are not in the texture.
2. **Gaussianise each channel by rank.** The texel at quantile *q* of its channel is stored as
   `0.5 + Φ⁻¹(q) / 6`. Whatever the texture's histogram was, every stored channel is now a Gaussian with mean 0.5.
   Image 2 above shows the result: it looks strange, but it holds exactly the same information.
3. **Store the way back.** A lookup table maps each stored value back to the original decorrelated value, and a
   3×3 matrix maps that back to RGB. The LUT lives in a small structured buffer, not a texture.
4. **Compute a priority.** The alpha channel (image 3) stores how much each texel stands out from its
   surroundings: luminance minus its local average, rank-normalised to 0–1. Stones are bright and the dirt
   between them is dark. Step 6 uses it, and so do lighting, parallax, puddles, snow and bombing.

Mip filtering also narrows the Gaussian, so the bake builds **one LUT per mip level**, by matching the ranks of
each stored mip against the correctly filtered source. 11 mip levels × 256 entries × 16 bytes = 44 KB.

## Step 5: blend in Gaussian space and restore the variance

With Gaussian channels, blending is easy to correct. The three samples are combined as

```
G = 0.5 + Σ wᵢ (gᵢ − 0.5) / sqrt(Σ wᵢ²)
```

A weighted sum of Gaussians is a Gaussian. Dividing by `sqrt(Σ wᵢ²)` restores its original spread. After the
LUT, the blended result has **the same histogram as the source texture at every pixel**, so stones keep their
contrast where hexes overlap (bottom right of the step 1 image).

## Step 6: let the important texels win (priority blending)

The histogram is right now, but transitions still follow the hex grid: a stone from one sample fades into the
dirt of another. The fix uses the priority stored in alpha. The blend weights become

```
Wᵢ = wᵢ^sharpness · 2^(8 · strength · priorityᵢ)
```

This works like a height blend. Where hexes overlap, the stone of one sample is drawn on top of the dirt of the
other instead of being cross-faded, so transitions follow the outlines of the features, not the grid.

![](docs/images/priority_compare.jpg)

The cell overlay (`G`) shows the hex cells. Each one is tinted by its random transform, and the yellow lines mark
where one cell takes over from another:

![](docs/images/overlay_hex_vs_wang.jpg)

The right-hand image is step 8.

## Step 7: break up the large scale (macro variation)

From a few hundred metres up, a well-blended texture still looks **too even**. Real ground has patches that are
drier, darker, greener or stonier. The eye reads perfect uniformity as "a texture".

![](docs/images/macro_compare.jpg)

* **Procedural noise.** Low-frequency noise is added to the *Gaussian* values before the LUT. Shifting the first
  principal component moves a region along the texture's own brightness distribution (more dark dirt or more
  pale stone), the other two move it along the texture's own hue variation, and scaling `G − 0.5` changes local
  contrast. Every colour it produces is one the texture already contains.
* **Self macro.** Instead of noise, read **the same texture** at a huge scale (160 m per repeat) from a coarse
  mip, hex-tiled so it doesn't repeat either, and use its normalised Gaussian values as the variation signal. The
  large-scale patches then have the texture's own character: its dirt patches and moss become fields of dirt and
  moss. It is also cheaper than the noise: 3 coarse texture fetches instead of 3 octaves of 4-channel gradient
  noise (0.31 vs 0.39 ms in the [measurement table](#measuring)).

## Step 8: Wang corner tiles inside the same texture

A completely different approach, and an alternative **layout** of the same texture: choosing *Wang tiles* as
the tiling method re-bakes it. The bake re-synthesises the source into **16 corner tiles** (Lagae & Dutré 2006) packed 4×4 (image 4
of the bake). Every tile corner has one of two colours, and the 16 tiles are the 16 combinations of four corner
colours. They are packed along a 4×4 binary torus in which every 2×2 window is different, so neighbouring tiles
in the atlas share their corners and the atlas itself still tiles.

At runtime a hash gives every lattice vertex of the ground a colour, the four corner colours of a cell select its
tile, and the pixel takes **one sample**. There is no blending at all. It is the cheapest technique after the
naive repeat, and the only one that never rotates or cuts features at runtime, so it suits structured textures.

Each tile is assembled from nine regions of the source:

* 4 **corner regions**, one per corner colour, shared by the four tiles around a vertex;
* 4 **edge regions**, chosen by the colours of the edge's two corners, shared by the two tiles along the edge;
* 1 **interior**, unique to the tile.

Shared regions are addressed so that neighbouring tiles continue the same source pixels across the border, and
every region's weight is exactly zero on the borders it is not shared across, so the tiles always match. Compared
with edge-coloured Wang tiles, two edges share content only one time in four instead of one in two, and there are
no mismatches where four tiles meet. The regions are merged with the same priority-weighted, variance-preserving
blend as the shader, plus noise, so the transitions follow stone outlines.

Three details made the difference, each found with the metrics in the [Measuring](#measuring) section:

* **Every mip level is synthesised separately**, from the same mip level of the source. Downsampling the atlas
  instead mixes each tile's unique interior into its border texels, and at a distance the tiles no longer meet.
* **The shared regions are at least 4 texels wide at every mip level.** At mip 4 a tile is 16 texels, and a
  narrower band leaves visible seams there.
* **The blend's statistics are corrected by position.** Where regions overlap, priority blending keeps the
  brightest feature, so the overlaps near the borders came out lighter, as light strips framing every tile. The
  bake groups pixels by their distance to the nearest border and corner and gives each group the source's mean
  and standard deviation.

![](docs/images/topdown_hex_vs_wang.jpg)

The result scores 0.20 on repetition, down from 0.27 for the edge-coloured version this demo used before,
with no measurable seams (1.09). It is still a lattice: 16 tiles of 1 m on a fixed grid repeat often, and the
metric can see it. Even tiles that shared nothing at all would score about 0.18 from this camera. More corner
colours would give more tiles, but each would be smaller in the same texture.

### Regular patterns: tiles in whole periods

A checkerboard, a grate or hexagonal pavers break at every Wang tile border if the tile's source regions start
at arbitrary positions: each region is in a different phase of the pattern. So the bake first looks for a
regular pattern. It correlates the texture's high-passed luminance with itself, shifted along each axis, and
looks for a peak that rises well above the dip before it: any texture correlates over short shifts, but only a
pattern correlates again a period later. Since the texture tiles, the period is rounded so that it divides the
texture a whole number of times. On the test suite the five regular patterns peak at 0.32–0.91 and every other
texture stays at or below 0.30, so the threshold sits there.

When the bake finds a period, two things change:

* every source region starts at a **whole number of periods**, so all nine regions of a tile are in phase and
  blend into the same pattern;
* a tile spans a **whole number of periods** (as close to a quarter of the texture as possible), so the phase also
  carries on into the next tile. The tile is still stored in a quarter of the texture, resampled by the ratio,
  and the shader is told the tile's size along each axis.

Only the irregular part of the texture (stains, wear, colour) then varies from tile to tile. Ground textures
without a pattern are unaffected and bake exactly as before. The panel shows the detected period, and *Match the
pattern period* turns this off for comparison. `checkered_pavement_tiles` and `hexagonal_concrete_paving`,
without and with matching:

![](docs/images/wang_pattern_match.jpg)

## Step 9: control the landmarks

Even with perfect blending, the boulder still appears once in every texture repeat, and it is memorable. The
bake finds such **landmarks** automatically: regions whose blurred, decorrelated colour is a statistical outlier
(z-score), chosen greedily with non-maximum suppression. Their positions and radii go into a constant buffer.

Each hex cell then keeps its landmarks with probability *keep rate* (10% by default). In every other cell, the
landmark regions get almost zero blend weight, so the two overlapping neighbour cells fill the hole, and the
variance-preserving blend keeps the fill from looking washed out.

![](docs/images/landmarks_compare.jpg)

This uses the landmark highlight view (`V`). Magenta marks texels inside a landmark; blue marks where landmark
control replaced them. It lets you choose how often the memorable features appear without touching the rest of
the texture.

An earlier version moved each cell's offset away from the landmarks instead. That cannot work: a hex cell
covers a large part of the texture, so no offset avoids every landmark.

## Step 10: texture bombing with the texture's own stones

The bake also finds **sprites**: compact, high-priority blobs (stones), found by a flood fill that wraps around
the texture's edges. It stores up to 64 of them as a centre and radius. The shader scatters extra copies on a
jittered grid with random rotation and scale, and composites them by height, so a bombed stone sits on top of
the dirt but behind a taller stone. The sprites come from the same texture, so they always match it. Stone
density also varies across the world, which adds macro variation of its own.

![](docs/images/bombing_compare.jpg)

## Step 11: use the height

The priority channel doubles as a height map, which brings a lot of extra realism without extra data.

![](docs/images/height_compare.jpg)

* **Lighting.** The height gradient is taken by finite differences in texture space and rotated back to world
  space through each sample's random rotation, which gives a normal per pixel for sun lighting.
* **Parallax occlusion mapping.** A ray march through the *blended* height, which fades out with distance. It
  is the most expensive feature, because the march reads the height up to 32 times per pixel. The *Parallax
  height* option sets what each step reads:
  * **Exact** re-evaluates the whole hex blend at every step: the triangle grid, three hashed transforms and the
    landmark test.
  * **Cached** (the default) keeps the three transforms and blend weights from the start of the ray and only
    re-reads the three height samples. The ray moves a few centimetres, much less than a hex cell, so the result
    is nearly identical.
  * **Dominant** marches only the strongest of the three samples. It is the cheapest, but wrong where samples
    blend.
* **Puddles and snow.** Water fills everything below a level that varies across the world (with a Fresnel sky
  reflection and a sun glint), and snow settles on the high, flat parts.

![](docs/images/parallax_modes.jpg)

Ground pass at the ground camera (preset 9, 1600×900, RTX 5060), where parallax covers most of the screen:

| Parallax | Ground pass |
|---|---|
| Off | 0.53 ms |
| Exact | 2.07 ms |
| Cached | 1.25 ms |
| Dominant | 0.92 ms |

![](docs/images/materials_compare.jpg)

## Putting it together

Preset 9 combines hex tiling, priority blending, landmark control, bombing, self macro variation, lighting and
parallax. None of it needs TAA:

![](docs/images/everything.jpg)

## TAA modes

Everything above works on a single frame. Temporal anti-aliasing (Halton jitter, depth reprojection, YCoCg
neighbourhood clipping, in [`Resolve.hlsl`](shaders/Resolve.hlsl)) is **off by default** and only switched on by
the two TAA presets, or by hand with `T`. Anything that needs TAA can only be used while it is on.

**T1 Stochastic.** Hex tiling costs three samples per pixel, and in a real material each "sample" may be several
textures. The stochastic blend picks **one** hex vertex per pixel at random, with a probability equal to its
(sharpened) weight, using interleaved gradient noise that changes every frame. TAA averages the choices over
frames into a blend. This is the one technique that needs TAA, so the GUI only offers the stochastic blend while
TAA is on, and turning TAA off switches it back to the histogram-preserving blend.

![](docs/images/stochastic_compare.jpg)

The left image keeps TAA on but stops it from accumulating (current-frame weight 1), so it shows the raw
single-sample dither. With accumulation (right) it resolves to a blend, slightly softer than step 6. The saving
in this demo is small because one texture fetch is cheap, but it grows with the size of the material.

**T2 Everything + TAA** is preset 9 with TAA on top, for comparison. TAA removes shimmer in the distance, but it
also softens the image: the detail score in the measurements below drops from 0.97 to 0.78.

---

# Measuring

"Does it look tiled?" is subjective, so the demo also measures it ([`Metrics.cpp`](src/Metrics.cpp)).
**Measure current** / **Measure all presets** in the GUI (or `--capture`, `--measure`) renders the top-down view
without fog and computes three scores. The camera height scales with the texture's real-world size, so every
texture is measured over the same number of repeats.

**Repetition** measures the lattice:

1. take the luminance and **high-pass** it, because large soft patches correlate over long distances without
   being repetition;
2. compute its 2D **autocorrelation** with an FFT (Hann window, zero padding, each lag normalised by the window's
   own overlap);
3. report the **highest correlation** at any shift of at least a quarter of a repeat.

A score near 1 means the image matches a shifted copy of itself: an obvious repeat. A score near 0 means it
doesn't.

**Seams** measures whether cell borders show. The same view is rendered once more as a mask of the cell borders
(the *Cell borders* view). On the mask's lines, the score divides the luminance gradient *across* the line by the
gradient *along* it. The texture has no reason to change faster across a line it doesn't know about, so an
invisible border scores about 1, and a seam, a straight edge along the line, scores higher.

![](docs/images/seam_mask.jpg)

**Detail** measures washed-out blending. It is the standard deviation of the high-passed luminance, divided by
that of a naive render of the same texture with the same lighting and materials. Below 1 means fine contrast was
lost, for example to the ghosting of a linear blend.

Procedural texture, 1600×900, NVIDIA GeForce RTX 5060. GPU time is the median of 32 frames of the ground pass
at the top-down camera:

| Preset | Repetition | Seams | Detail | Ground pass |
|---|---:|---:|---:|---:|
| 1 Naive | **0.99** | 1.15 | 1.00 | 0.14 ms |
| 2 Random cells | 0.06 | **1.64** | 1.02 | 0.17 ms |
| 3 Hex, linear blend | 0.06 | 0.99 | **0.71** | 0.31 ms |
| 4 Hex, histogram-preserving | 0.05 | 0.99 | 0.99 | 0.26 ms |
| 5 + Priority | 0.06 | 1.07 | 1.05 | 0.26 ms |
| 6 + Macro (noise) | 0.06 | 1.07 | 1.06 | 0.39 ms |
| 7 + Macro (self) | 0.05 | 1.07 | 1.11 | 0.31 ms |
| 8 Wang corner tiles | **0.20** | 1.09 | 1.06 | 0.17 ms |
| 9 Everything | 0.06 | 1.06 | 0.97 | 0.67 ms |
| T1 Stochastic (TAA) | 0.07 | **1.24** | **0.79** | 0.29 ms |
| T2 Everything + TAA | 0.07 | 1.08 | **0.78** | 0.67 ms |

Bold: repetition of 0.15 or more, seams of 1.2 or more, detail of 0.85 or less.

How to read it:

* **Repetition** is good at lattices. The naive repeat scores about 1, and every hex-based technique removes the
  lattice. The Wang tiles keep a weaker one: they are 16 tiles of 1 m on a fixed grid (step 8).
* **Seams** catches what repetition cannot see: random cells (step 2) score low on repetition but have hard
  seams (1.64). The hex blends score about 1. Priority blending raises it a little (1.07), because stone
  outlines now cross the cell borders.
* **Detail** catches the ghosting of the linear blend (step 3, 0.71) and confirms that the histogram-preserving
  blend restores it (0.99). TAA costs detail too (T1 and T2), and T1's random choice of sample shows a little
  along the hex borders (1.24).
* The top-down camera barely triggers parallax, which fades out with distance and needs a grazing view. See
  step 11 for its cost at the ground camera.
* Use the scores alongside your eyes, not instead of them.

---

# Showcase: 32 real textures and 4 stress tests

`tools/fetch_textures.ps1` downloads 32 CC0 textures from Poly Haven, chosen to cover different kinds of scene,
each with a note on what it stresses. The first 20 are ordinary ground; the other 12 are picked to break the
techniques: regular patterns, unusual colour, long connected features, and very fine or very large scale. Only
each material's diffuse map is used, in keeping with the one-texture rule. Poly Haven's real-world size sets the
metres per repeat.

Four more stress tests are generated by the demo itself and are always in the library: a single red dot (the
perfect landmark), arrows that all point one way (rotation made visible), two materials side by side, and pure
white noise (which checks the metrics).

Textures with a strong direction (ripples, planks, tracks, baked shadows, grids) come with their own rotation
limit: small angles (±15°), 180° flips, both, or none.

Each image below is a split screen from the mid camera: **the naive repeat on the left, preset 9 on the
right**, with both repetition scores.

### Natural ground, close range

<p><img src="docs/images/suite_gravel_floor.jpg" width="49%" alt="gravel_floor"> <img src="docs/images/suite_ganges_river_pebbles.jpg" width="49%" alt="ganges_river_pebbles"></p>

<p><img src="docs/images/suite_forrest_ground_01.jpg" width="49%" alt="forrest_ground_01"> <img src="docs/images/suite_forest_leaves_02.jpg" width="49%" alt="forest_leaves_02"></p>

<p><img src="docs/images/suite_brown_mud_leaves_01.jpg" width="49%" alt="brown_mud_leaves_01"> <img src="docs/images/suite_leafy_grass.jpg" width="49%" alt="leafy_grass"></p>

<p><img src="docs/images/suite_mossy_rock.jpg" width="49%" alt="mossy_rock"></p>


* **`gravel_floor`** (2.25 m, by Jenelle van Heerden, Matterfield). Easy case: dense, uniform gravel. Every method short of naive should hide the repeat.
* **`ganges_river_pebbles`** (2.16 m, by Amal Kumar). River bed of rounded pebbles: many clean stones, ideal sprites for texture bombing.
* **`forrest_ground_01`** (2 m, by Rob Tuytel). Organic forest floor (needles, twigs). Random rotation is safe; priority keeps twigs on top.
* **`forest_leaves_02`** (3 m, by Rob Tuytel). Autumn leaf litter: overlapping objects with no gaps. Priority blending stacks leaves.
* **`brown_mud_leaves_01`** (1.3 m, by Rob Tuytel). Sparse, distinct leaves on mud: what the eye tracks. Try bombing and landmark control.
* **`leafy_grass`** (2 m, by Charlotte Baglioni). Meadow grass with clover: hides tiling up close; large lawns need macro variation.
* **`mossy_rock`** (3 m, by Rob Tuytel). Rock with moss: two materials in one texture. Watch for colour mixing in wide blends.

### Dry, low-contrast and patterned natural ground

<p><img src="docs/images/suite_dry_ground_rocks.jpg" width="49%" alt="dry_ground_rocks"> <img src="docs/images/suite_mud_cracked_dry_riverbed_002.jpg" width="49%" alt="mud_cracked_dry_riverbed_002"></p>

<p><img src="docs/images/suite_red_sand.jpg" width="49%" alt="red_sand"> <img src="docs/images/suite_snow_02.jpg" width="49%" alt="snow_02"></p>

<p><img src="docs/images/suite_coast_sand_01.jpg" width="49%" alt="coast_sand_01"></p>


* **`dry_ground_rocks`** (4 m, by Rob Tuytel). Cracked earth with rocks: crack lines get cut where hex cells blend. Compare blends.
* **`mud_cracked_dry_riverbed_002`** (2 m, by Dario Barresi, Dimitrios Savva). Dry riverbed: crack polygons are semi-structured, and blending can break them.
* **`red_sand`** (3 m, by Rohit Seervi). Desert sand: nearly uniform, so the repeat shows as faint shading. Macro variation.
* **`snow_02`** (2 m, by Rob Tuytel). Low contrast: repetition comes from faint shading. Macro variation matters most here.
* **`coast_sand_01`** (15 m, small rotations + 180° flips, by Rob Tuytel). Directional wind ripples: rotation is limited to small angles plus 180 degree flips.

### Seen from the air

<p><img src="docs/images/suite_aerial_grass_rock.jpg" width="49%" alt="aerial_grass_rock"> <img src="docs/images/suite_aerial_mud_1.jpg" width="49%" alt="aerial_mud_1"></p>

<p><img src="docs/images/suite_rocky_terrain_02.jpg" width="49%" alt="rocky_terrain_02"></p>


* **`aerial_grass_rock`** (15 m, by Rob Tuytel). Large, unique rocks in grass: strong landmarks. Landmark control and keep rate.
* **`aerial_mud_1`** (8 m, small rotations + 180° flips, by Rob Tuytel). Muddy tracks from above: small rotations and 180 degree flips keep the tracks roughly parallel.
* **`rocky_terrain_02`** (90 m, small rotations, by Amal Kumar). Aerial terrain with baked sun shadows: only small rotations, or the shadows would point every way.

### Man-made

<p><img src="docs/images/suite_asphalt_02.jpg" width="49%" alt="asphalt_02"> <img src="docs/images/suite_concrete_floor_worn_001.jpg" width="49%" alt="concrete_floor_worn_001"></p>

<p><img src="docs/images/suite_cobblestone_floor_01.jpg" width="49%" alt="cobblestone_floor_01"> <img src="docs/images/suite_herringbone_brick.jpg" width="49%" alt="herringbone_brick"></p>

<p><img src="docs/images/suite_old_wood_floor.jpg" width="49%" alt="old_wood_floor"></p>


* **`asphalt_02`** (3 m, by Rob Tuytel). Urban road: fine grain plus a few stains, and the stains are the landmarks.
* **`concrete_floor_worn_001`** (3 m, by Dimitrios Savva, Rico Cilliers). Worn industrial floor: large soft stains. Landmark control and self macro.
* **`cobblestone_floor_01`** (1 m, by Rob Tuytel). Structured cobbles: blending cuts stones in half. A failure case for hex blending.
* **`herringbone_brick`** (1.8 m, 180° flips only, by Rob Tuytel). Strict pattern: every stochastic method breaks it. Shows where these techniques stop.
* **`old_wood_floor`** (3 m, 180° flips only, by Guillaume Monsergent). Indoor planks: long directional structure, so cells only flip by 180 degrees. Compare with Wang tiles.

### Stress test: regular patterns, where offsets, blending and rotation should fail

<p><img src="docs/images/suite_hexagonal_concrete_paving.jpg" width="49%" alt="hexagonal_concrete_paving"> <img src="docs/images/suite_checkered_pavement_tiles.jpg" width="49%" alt="checkered_pavement_tiles"></p>

<p><img src="docs/images/suite_metal_grate_rusty.jpg" width="49%" alt="metal_grate_rusty"> <img src="docs/images/suite_marble_mosaic_tiles.jpg" width="49%" alt="marble_mosaic_tiles"></p>


* **`hexagonal_concrete_paving`** (1.6 m, no rotation, by Stephan Seeliger). Hexagonal pavers under hex tiling: cell borders cut the pavers. Only the Wang tiles keep them whole.
* **`checkered_pavement_tiles`** (2 m, 180° flips only, by Amal Kumar). A strict checkerboard, the worst possible input: any offset breaks the pattern.
* **`metal_grate_rusty`** (0.5 m, 180° flips only, by Rob Tuytel, Dimitrios Savva). A regular grate under irregular rust: the rust should blend, the grate cannot.
* **`marble_mosaic_tiles`** (2 m, 180° flips only, by Amal Kumar). Small mosaic tiles of varying colour: structured, but every tile is different.

### Stress test: unusual colour, and almost no features

<p><img src="docs/images/suite_multicolored_pebble_floor.jpg" width="49%" alt="multicolored_pebble_floor"> <img src="docs/images/suite_moon_01.jpg" width="49%" alt="moon_01"></p>

<p><img src="docs/images/suite_cracked_red_ground.jpg" width="49%" alt="cracked_red_ground"></p>


* **`multicolored_pebble_floor`** (2 m, by Dimitrios Savva). Pebbles of many different hues: blending must not invent colours that are not in the texture.
* **`moon_01`** (3.1 m, by Greg Zaal, Rico Cilliers, Jenelle van Heerden, Dario Barresi). Lunar dust: almost uniform in colour (the craters are only in the height map), so faint shading is all that can repeat.
* **`cracked_red_ground`** (2 m, by Amal Kumar). Red-brown ground with fine, connected cracks, which blending cuts.

### Stress test: long, connected features

<p><img src="docs/images/suite_roots.jpg" width="49%" alt="roots"> <img src="docs/images/suite_road_damaged.jpg" width="49%" alt="road_damaged"></p>

<p><img src="docs/images/suite_rusty_corrugated_iron.jpg" width="49%" alt="rusty_corrugated_iron"></p>


* **`roots`** (1.67 m, by Dario Barresi, Dimitrios Savva). Long, tangled roots: every cell border breaks them. The hardest case for priority blending.
* **`road_damaged`** (2.2 m, by Dimitrios Savva). Asphalt with potholes and patches: large unique features for landmark control.
* **`rusty_corrugated_iron`** (2 m, 180° flips only, by Charlotte Baglioni). Corrugated sheet: strong ridges in one direction, so cells only flip by 180 degrees.

### Stress test: very fine or very large scale

<p><img src="docs/images/suite_terrazzo_tiles.jpg" width="49%" alt="terrazzo_tiles"> <img src="docs/images/suite_aerial_sand.jpg" width="49%" alt="aerial_sand"></p>


* **`terrazzo_tiles`** (2 m, 180° flips only, by Amal Kumar). Fine speckles with faint grout lines: easy to wash out, so it tests the detail score. Flips only, for the grout.
* **`aerial_sand`** (15 m, small rotations + 180° flips, by Rob Tuytel). Sand from above with vehicle tracks running one way: small rotations and flips keep them parallel.

### Generated stress tests

<p><img src="docs/images/suite_synthetic_red_dot.jpg" width="49%" alt="synthetic_red_dot"> <img src="docs/images/suite_synthetic_arrows.jpg" width="49%" alt="synthetic_arrows"></p>

<p><img src="docs/images/suite_synthetic_two_materials.jpg" width="49%" alt="synthetic_two_materials"> <img src="docs/images/suite_synthetic_white_noise.jpg" width="49%" alt="synthetic_white_noise"></p>


* **`synthetic_red_dot`** (4 m, generated by this demo). One red dot on grey noise: the ideal landmark. Does landmark control really hide it?
* **`synthetic_arrows`** (2 m, generated by this demo). Arrows that all point east: what rotation and flips do is obvious at a glance.
* **`synthetic_two_materials`** (8 m, generated by this demo). Grass and sand, half each, with a wavy boundary: what do blending and macro variation do with it?
* **`synthetic_white_noise`** (4 m, generated by this demo). Independent random texels, no structure at all: every technique except naive should score about 0, which checks the metrics themselves.

## Scores for every texture

Top-down repetition score of every preset on every texture (0.15 and above in bold):

| Texture | 1 Naive | 2 Random | 3 Hex lin. | 4 Hex hist. | 5 Priority | 6 Macro noise | 7 Macro self | 8 Wang | 9 Everything | T1 Stoch. | T2 Ev.+TAA |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `gravel_floor` | **0.97** | 0.06 | 0.02 | 0.02 | 0.03 | 0.03 | 0.03 | **0.21** | 0.03 | 0.04 | 0.03 |
| `ganges_river_pebbles` | **0.99** | 0.07 | 0.04 | 0.04 | 0.05 | 0.05 | 0.05 | **0.24** | 0.04 | 0.06 | 0.06 |
| `forrest_ground_01` | **0.98** | 0.06 | 0.04 | 0.03 | 0.03 | 0.03 | 0.03 | **0.22** | 0.02 | 0.05 | 0.04 |
| `forest_leaves_02` | **0.99** | 0.06 | 0.04 | 0.04 | 0.04 | 0.04 | 0.04 | **0.26** | 0.03 | 0.06 | 0.05 |
| `brown_mud_leaves_01` | **0.98** | 0.05 | 0.03 | 0.03 | 0.03 | 0.03 | 0.03 | **0.22** | 0.03 | 0.05 | 0.04 |
| `leafy_grass` | **0.98** | 0.06 | 0.03 | 0.03 | 0.03 | 0.03 | 0.04 | **0.22** | 0.03 | 0.06 | 0.05 |
| `mossy_rock` | **0.99** | 0.05 | 0.04 | 0.04 | 0.04 | 0.04 | 0.04 | **0.21** | 0.04 | 0.06 | 0.06 |
| `dry_ground_rocks` | **0.98** | 0.06 | 0.04 | 0.04 | 0.04 | 0.04 | 0.04 | **0.23** | 0.03 | 0.07 | 0.05 |
| `mud_cracked_dry_riverbed_002` | **0.98** | 0.05 | 0.03 | 0.03 | 0.04 | 0.04 | 0.04 | **0.24** | 0.02 | 0.06 | 0.04 |
| `red_sand` | **0.93** | 0.04 | 0.03 | 0.04 | 0.03 | 0.03 | 0.03 | **0.22** | 0.03 | 0.04 | 0.04 |
| `snow_02` | **1.00** | 0.05 | 0.05 | 0.05 | 0.06 | 0.06 | 0.06 | **0.24** | 0.04 | 0.09 | 0.05 |
| `coast_sand_01` | **0.99** | 0.06 | 0.05 | 0.05 | 0.05 | 0.05 | 0.05 | **0.19** | 0.03 | 0.08 | 0.06 |
| `aerial_grass_rock` | **0.99** | 0.06 | 0.05 | 0.05 | 0.05 | 0.05 | 0.05 | **0.17** | 0.04 | 0.07 | 0.06 |
| `aerial_mud_1` | **0.99** | 0.12 | 0.11 | 0.11 | 0.08 | 0.08 | 0.08 | **0.27** | 0.06 | 0.11 | 0.09 |
| `rocky_terrain_02` | **0.98** | 0.10 | 0.05 | 0.05 | 0.05 | 0.05 | 0.05 | **0.23** | 0.05 | 0.07 | 0.07 |
| `asphalt_02` | **1.01** | 0.08 | 0.05 | 0.05 | 0.05 | 0.05 | 0.05 | **0.22** | 0.04 | 0.07 | 0.06 |
| `concrete_floor_worn_001` | **0.91** | 0.05 | 0.02 | 0.02 | 0.02 | 0.02 | 0.02 | **0.20** | 0.02 | 0.03 | 0.03 |
| `cobblestone_floor_01` | **0.99** | 0.11 | 0.07 | 0.08 | 0.06 | 0.06 | 0.06 | **0.20** | 0.05 | 0.07 | 0.07 |
| `herringbone_brick` | **0.98** | 0.12 | 0.06 | 0.06 | 0.05 | 0.05 | 0.06 | **0.26** | 0.06 | 0.08 | 0.07 |
| `old_wood_floor` | **0.99** | **0.20** | **0.17** | **0.18** | 0.11 | 0.11 | 0.11 | **0.26** | 0.09 | 0.14 | 0.11 |
| `hexagonal_concrete_paving` | **0.99** | **0.53** | **0.40** | **0.40** | **0.26** | **0.26** | **0.26** | **0.81** | **0.25** | **0.25** | **0.27** |
| `checkered_pavement_tiles` | **0.99** | **0.60** | **0.55** | **0.53** | **0.39** | **0.39** | **0.39** | **0.95** | **0.36** | **0.40** | **0.41** |
| `metal_grate_rusty` | **0.96** | **0.38** | **0.33** | **0.33** | **0.22** | **0.22** | **0.22** | **0.63** | **0.22** | **0.18** | **0.22** |
| `marble_mosaic_tiles` | **0.98** | **0.36** | **0.30** | **0.31** | **0.22** | **0.22** | **0.22** | **0.74** | **0.19** | **0.31** | **0.30** |
| `multicolored_pebble_floor` | **0.97** | 0.06 | 0.03 | 0.03 | 0.03 | 0.03 | 0.03 | **0.24** | 0.02 | 0.04 | 0.04 |
| `moon_01` | **0.96** | 0.06 | 0.05 | 0.05 | 0.06 | 0.06 | 0.06 | 0.15 | 0.03 | 0.06 | 0.05 |
| `cracked_red_ground` | **0.98** | 0.06 | 0.04 | 0.04 | 0.04 | 0.04 | 0.04 | **0.25** | 0.02 | 0.07 | 0.04 |
| `roots` | **0.98** | 0.05 | 0.04 | 0.04 | 0.03 | 0.04 | 0.04 | **0.21** | 0.03 | 0.05 | 0.04 |
| `road_damaged` | **0.99** | 0.07 | 0.05 | 0.05 | 0.05 | 0.05 | 0.04 | **0.21** | 0.03 | 0.06 | 0.05 |
| `rusty_corrugated_iron` | **0.99** | **0.41** | **0.33** | **0.32** | **0.23** | **0.23** | **0.23** | **0.24** | **0.20** | **0.23** | **0.24** |
| `terrazzo_tiles` | **0.98** | 0.12 | 0.06 | 0.06 | 0.04 | 0.04 | 0.04 | **0.22** | 0.05 | 0.08 | 0.06 |
| `aerial_sand` | **0.98** | 0.07 | 0.06 | 0.06 | 0.06 | 0.06 | 0.06 | **0.18** | 0.05 | 0.08 | 0.08 |
| `synthetic_red_dot` | **1.00** | 0.07 | 0.08 | 0.07 | 0.07 | 0.07 | 0.07 | **0.26** | 0.06 | 0.09 | 0.08 |
| `synthetic_arrows` | **0.99** | 0.06 | 0.04 | 0.05 | 0.04 | 0.04 | 0.05 | **0.20** | 0.04 | 0.07 | 0.06 |
| `synthetic_two_materials` | **1.00** | 0.09 | 0.07 | 0.05 | 0.07 | 0.07 | 0.06 | **0.21** | 0.05 | 0.09 | 0.07 |
| `synthetic_white_noise` | **0.96** | 0.05 | 0.03 | 0.03 | 0.02 | 0.02 | 0.02 | **0.23** | 0.03 | 0.04 | 0.04 |

The median of every score over the 20 ordinary textures (the stress tests have their own section below):

| Preset | Repetition | Seams | Detail | GPU ms |
|---|---:|---:|---:|---:|
| 1 Naive | 0.99 | 1.00 | 1.00 | 0.12 |
| 2 Random cells | 0.06 | 1.36 | 1.01 | 0.14 |
| 3 Hex linear | 0.04 | 1.00 | 0.71 | 0.26 |
| 4 Hex histogram | 0.04 | 1.00 | 1.00 | 0.21 |
| 5 + Priority | 0.05 | 1.06 | 1.01 | 0.21 |
| 6 + Macro (noise) | 0.05 | 1.06 | 1.01 | 0.32 |
| 7 + Macro (self) | 0.05 | 1.07 | 1.03 | 0.26 |
| 8 Wang tiles | 0.22 | 1.06 | 1.04 | 0.14 |
| 9 Everything | 0.04 | 1.02 | 0.82 | 0.53 |
| T1 Stochastic | 0.07 | 1.21 | 0.72 | 0.24 |
| T2 Everything + TAA | 0.06 | 1.03 | 0.59 | 0.53 |

What the suite shows:

* **The hex-based techniques remove the lattice.** The naive repeat scores 0.91–1.01, while every hex-based
  preset stays at or below 0.09 on every texture except `aerial_mud_1` and `old_wood_floor` (below), and
  preset 9 scores 0.02–0.09 on all of them.
* **Wang corner tiles** score 0.17–0.27 on every texture, against 0.30–0.67 for the edge-coloured tiles this
  demo used before. They no longer show seams, but 16 tiles on a fixed grid remain visible to the metric.
* **Random cells** score well on repetition, but their seam score (median 1.36) shows the hard
  borders of step 2.
* **Detail** is about 1 for every single-frame blend except the linear one. Preset 9 is lower on the
  photographed textures (median 0.82) because of its lighting: these photos carry their own baked
  shading, and the height used for lighting comes from their luminance. In the naive reference the computed
  lighting lines up with the baked shading and doubles it; random rotation breaks that alignment. On
  `gravel_floor`, switching off either the lighting or the rotation brings preset 9 back to about 1. The
  procedural texture has no baked lighting and keeps 0.97. TAA softens on top of that (T1, T2).
* **Structured textures** score well but do not look right up close: hex blending cuts bricks and cobbles in
  half. Wang tiles, which never cut or rotate at runtime, are the better starting point for them.

### Stress tests

The same close-up from the ground camera with each family of technique, on one regular pattern and three of the
generated tests:

![](docs/images/stress_tests.jpg)

* **Regular patterns defeat every technique that offsets or blends.** On the checkerboard (top row) hex blending
  offsets and cuts the squares, and preset 9 adds rotation and lifted squares on top. Wang tiles matched to the
  pattern (step 8) keep the checkerboard whole and only vary its wear. The metrics cannot judge these textures:
  the pattern's own period counts as repetition, and its edges as seams. So the intact checkerboard scores
  0.95 with Wang tiles, the stochastic presets score 0.18–0.55 on the five regular patterns, and free
  rotation scores best (`checkered_pavement_tiles` 0.08) precisely because it destroys the grid.
* **`synthetic_red_dot`** (second row): the hex blend keeps every dot but leaves faded half-dots where cells
  overlap. Preset 9 hides most dots through landmark control; the few it keeps turn into small pits, because the
  height used for lighting comes from luminance and red is dark. On this flat grey texture the Wang tile grid shows
  as faint lines (seam score 1.53): the band correction is statistical, and leaves a residue that busier
  textures hide.
* **`synthetic_arrows`** (third row): hex cells and preset 9 rotate the arrows and cut some of them in two. Wang
  tiles keep every arrow pointing east, because they never rotate, but cut the arrows that cross a tile border.
* **`synthetic_two_materials`** (bottom row): the hex blends turn the two stripes into natural-looking patches
  of grass and sand. Wang tiles lay the same patches out along their grid, which shows plainly here.
* **`synthetic_white_noise`** checks the metrics. With no structure at all, every hex-based preset scores
  0.02–0.04, and Wang tiles still score 0.23: their floor of about 0.2 comes from their
  fixed grid, not from the texture. Preset 9's macro variation is the one thing that adds visible structure, as
  soft blotches (see its image in the gallery above).
* **The other stress textures behave like ordinary ground.** Roots, potholes, many-coloured pebbles, lunar dust,
  fine cracks, terrazzo speckles and tracked sand all score 0.02–0.05 with preset 9.

### Directional textures and rotation

Preset 9 with each directional texture's own rotation limit, with no rotation, and with any rotation:

| Texture | Rotation | Its own limit | No rotation | Any rotation |
|---|---|---:|---:|---:|
| `coast_sand_01` | small+flip | 0.033 | 0.035 | 0.035 |
| `aerial_mud_1` | small+flip | 0.062 | 0.219 | 0.039 |
| `rocky_terrain_02` | small | 0.047 | 0.061 | 0.048 |
| `herringbone_brick` | flip | 0.055 | 0.037 | 0.026 |
| `old_wood_floor` | flip | 0.090 | 0.104 | 0.034 |
| `hexagonal_concrete_paving` | none | 0.254 | 0.254 | 0.077 |
| `checkered_pavement_tiles` | flip | 0.365 | 0.352 | 0.083 |
| `metal_grate_rusty` | flip | 0.224 | 0.239 | 0.033 |
| `marble_mosaic_tiles` | flip | 0.187 | 0.162 | 0.053 |
| `rusty_corrugated_iron` | flip | 0.205 | 0.220 | 0.043 |
| `terrazzo_tiles` | flip | 0.048 | 0.035 | 0.030 |
| `aerial_sand` | small+flip | 0.051 | 0.046 | 0.052 |

* **`aerial_mud_1`** shows why small rotations help: with no rotation its parallel tracks line up from cell to
  cell (0.22), and ±15° plus 180° flips is enough to break that (0.06) while the tracks still run
  roughly one way.
* **Free rotation always scores lowest**, but the metric cannot see that rotated ripples, tracks, planks and
  pavers look wrong. The limits trade a little score for a believable direction. `aerial_mud_1` from the mid camera:

![](docs/images/rotation_aerial_mud_1.jpg)

---

# What it costs

* **Memory.** One 1024² RGBA8 texture with mips (5.6 MB, the same as the original), a 44 KB LUT buffer and a
  1.4 KB constant buffer of detected features (landmarks, sprites, per-mip statistics). The render targets are an
  RGBA16F scene, two RGBA16F TAA history buffers and a 32-bit depth buffer.
* **Bake.** About 1 second per layout for a 1024² texture, on the CPU at startup. In a game this would run in
  the asset pipeline.
* **GPU.** See the measurement table: from 0.14 ms (naive) to 0.67 ms (everything) for a 1600×900
  top-down view on an RTX 5060, and up to 1.25 ms at the ground camera, where parallax covers most of the
  screen (step 11).

The Dear ImGui font atlas is a texture too, but it belongs to the UI, not to the ground.

# Limitations and ideas

* **Structured textures** (bricks, cobbles, planks) cannot take random offsets, rotations or blends; see
  `herringbone_brick` and `cobblestone_floor_01` in the gallery. Wang tiles matched to the pattern keep strictly
  periodic textures whole, but these are only roughly periodic, or periodic along a diagonal (herringbone), and
  the detector does not find a period. They would need region borders that follow the mortar lines.
* **Baked lighting.** Random rotation also rotates baked shadows. Try `rocky_terrain_02` with *Max rotation*
  at 180°.
* **More Wang tiles.** 16 tiles of 1 m leave a lattice the metric can see. Three corner colours would give 81
  tiles, but each would be a third the size in the same texture.
* **Normal maps.** With a normal map the same transforms apply, but tangent-space normals must also be rotated
  by each sample's rotation.
* **8-bit Gaussian storage.** The tails of the Gaussian get few code values. A 16-bit texture would be more
  precise: still one texture, at twice the memory.
* **The metrics** measure lattices, seams along known borders and lost fine detail. They do not see everything
  the eye does, for example cut features or wrong colours. A perceptual metric would complement them.

# Code tour

| File | Contents |
|---|---|
| [`src/TextureBake.cpp`](src/TextureBake.cpp) | The offline step: procedural texture and generated stress tests, PCA, Gaussianisation, priority, per-mip LUTs and statistics, pattern period detection, Wang atlas synthesis, landmark and sprite detection |
| [`shaders/Ground.hlsl`](shaders/Ground.hlsl) | Every tiling method and every layered feature, in one pixel shader |
| [`shaders/Resolve.hlsl`](shaders/Resolve.hlsl) | The TAA resolve |
| [`shaders/ShaderShared.h`](shaders/ShaderShared.h) | Constant buffer layouts, compiled as both HLSL and C++ so the two sides always agree |
| [`src/Metrics.cpp`](src/Metrics.cpp) | The image metrics: FFT autocorrelation (repetition), seams and detail |
| [`src/Settings.h`](src/Settings.h) | Every GUI setting, the presets (9 without TAA, 2 TAA modes) and the camera presets |
| [`src/Demo.cpp`](src/Demo.cpp) | Window, D3D12 device and resources, texture upload, frame rendering, input |
| [`src/Gui.cpp`](src/Gui.cpp) | The ImGui settings panel and the keyboard shortcut list |
| [`src/Capture.cpp`](src/Capture.cpp) | Screenshots, measurement, and the `--capture` / `--suite` modes |
| [`tools/fetch_textures.ps1`](tools/fetch_textures.ps1) | Downloads the test suite and writes its manifest |
| `src/main.cpp`, `Math.h`, `Helpers.h`, `TextureLibrary.cpp` | Command line, camera maths, small Win32 / D3D12 helpers, the library (manifest reader and generated test list) |

A good reading order is `ShaderShared.h`, then `PSMain` at the bottom of `Ground.hlsl`, then `BakeTexture` in
`TextureBake.cpp`.

# References

* E. Heitz, F. Neyret. *High-Performance By-Example Noise using a Histogram-Preserving Blending Operator*. HPG 2018.
* T. Deliot, E. Heitz. *Procedural Stochastic Textures by Tiling and Blending*. GPU Zen 2, 2019.
* M. Mikkelsen. *Practical Real-Time Hex-Tiling*. JCGT 2022.
* L.-Y. Wei. *Tile-Based Texture Mapping on Graphics Hardware*. Graphics Hardware 2004.
* M. Cohen, J. Shade, S. Hiller, O. Deussen. *Wang Tiles for Image and Non-Photorealistic Rendering*. SIGGRAPH 2003.
* A. Lagae, P. Dutré. *An Alternative for Wang Tiles: Colored Edges versus Colored Corners*. TOG 2006.
* I. Quilez. *Texture repetition*. Article on iquilezles.org.

# Credits

* Test textures: [Poly Haven](https://polyhaven.com), CC0. The authors of each texture are listed in
  `tools/fetch_textures.ps1` and shown in the GUI.
* [Dear ImGui](https://github.com/ocornut/imgui) by Omar Cornut and contributors, MIT licence (see
  [`third_party/`](third_party/README.md)).

# Licence

The code in this repository is available under the [MIT licence](LICENSE). Dear ImGui in `third_party/` keeps
its own MIT licence, and the test textures downloaded by `tools/fetch_textures.ps1` are CC0 (they are not part
of the repository).

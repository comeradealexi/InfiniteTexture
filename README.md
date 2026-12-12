# InfiniteTexture

**How do you cover kilometres of ground with a single texture without anyone noticing that it repeats?**

This repository is a small D3D12 testbed that answers that question step by step. It starts from the naive
repeat and adds one technique at a time: random cells, hex tiling, histogram-preserving blending, priority
blending, macro variation, Wang tiles, stochastic sampling, landmark control, texture bombing and height-based
materials. Each technique can be switched on live from a GUI, compared against the naive version in split
screen, and scored by an objective repetition metric. The README doubles as a tutorial and walks through them in
order.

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

The demo starts on preset 10 ("Everything") with a procedural texture generated at startup. To try real
textures, download the test suite (20 CC0 textures from [Poly Haven](https://polyhaven.com), about 15 MB) and
pick one from **Library** in the GUI:

```powershell
powershell -ExecutionPolicy Bypass -File tools\fetch_textures.ps1
```

You can also pass any tileable image on the command line: `InfiniteTexture.exe path\to\texture.png`.

![The GUI](docs/images/gui.jpg)

### Controls

Everything is in the GUI panel. These are the keyboard shortcuts:

| Key | Action |
|---|---|
| `1`–`9`, `0` | presets 1–10 (the steps of this tutorial) |
| `Tab` | split screen: the naive repeat on the left, the current settings on the right (drag the divider) |
| `G` | cell overlay: cells tinted by their random transform, cell borders, bombed stones in white |
| `V` | cycle the view: final, raw stored data, height, normals, landmark highlight |
| `T` | toggle TAA |
| `W` `A` `S` `D`, `Q` `E` | move (`Shift` is faster, the mouse wheel sets the speed); hold the right mouse button to look |
| `F1`–`F4` | cameras: ground, mid, aerial, top-down |
| `F5` | recompile the shaders (they are compiled at runtime from `shaders/`) |

The panel shows the GPU time of each pass (ground, TAA resolve, UI) from timestamp queries.

### Command line

| Command | What it does |
|---|---|
| `InfiniteTexture.exe [image]` | interactive demo, with the procedural texture or your own image |
| `InfiniteTexture.exe --capture <dir>` | renders every preset and feature from fixed cameras, saves the baked data as images, measures every preset (`measurements.txt`) and exits |
| `InfiniteTexture.exe --suite <dir>` | runs every preset on every texture of the test suite: `suite.tsv` plus comparison shots |

All the images and numbers in this README come from those two modes.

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
  noise (0.23 vs 0.30 ms in the table below).

## Step 8: Wang tiles inside the same texture

A completely different approach, offered as an alternative **layout** of the same texture (the GUI's *Layout*
option). The bake re-synthesises the source into **16 edge-matching tiles** packed 4×4 (image 4 of the bake),
with two colours per edge and Wei's packing, so the atlas itself still tiles. Each tile is assembled from five
regions of the source: one per edge, chosen so that two tiles sharing an edge colour continue the same source
pixels across that edge, plus a unique interior. The pieces are merged with the same priority-weighted,
variance-preserving blend as the shader, so the internal seams follow stone outlines.

At runtime a hash picks each edge's colour, the four edge colours select a tile, and the pixel takes **one
sample**. There is no blending at all. It is the cheapest technique after the naive repeat, and the only one
that never rotates or cuts features, so it suits structured textures. But 16 tiles that share edge strips still
form a lattice, and the repetition metric sees it (see the tables below). More edge colours would give more
tiles, but each tile would then be smaller in the same texture.

## Step 9: one sample instead of three (stochastic + TAA)

Hex tiling costs three samples per pixel, and in a real material each "sample" may be several textures. The
stochastic variant picks **one** hex vertex per pixel at random, with a probability equal to its (sharpened)
weight, using interleaved gradient noise that changes every frame. Temporal anti-aliasing (Halton jitter, depth
reprojection, YCoCg neighbourhood clipping, in [`Resolve.hlsl`](shaders/Resolve.hlsl)) averages the choices over
frames into a blend.

![](docs/images/stochastic_compare.jpg)

Without TAA (left) it is visibly dithered. With TAA (right) it resolves to a blend, slightly softer than
step 6. The saving in this demo is small because one texture fetch is cheap, but it grows with the size of the
material.

## Step 10: control the landmarks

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

## Step 11: texture bombing with the texture's own stones

The bake also finds **sprites**: compact, high-priority blobs (stones), found by a flood fill that wraps around
the texture's edges. It stores up to 64 of them as a centre and radius. The shader scatters extra copies on a
jittered grid with random rotation and scale, and composites them by height, so a bombed stone sits on top of
the dirt but behind a taller stone. The sprites come from the same texture, so they always match it. Stone
density also varies across the world, which adds macro variation of its own.

![](docs/images/bombing_compare.jpg)

## Step 12: use the height

The priority channel doubles as a height map, which brings a lot of extra realism without extra data.

![](docs/images/height_compare.jpg)

* **Lighting.** The height gradient is taken by finite differences in texture space and rotated back to world
  space through each sample's random rotation, which gives a normal per pixel for sun lighting.
* **Parallax occlusion mapping.** A ray march through the *blended* height, which re-evaluates the hex blend at
  every step and fades out with distance.
* **Puddles and snow.** Water fills everything below a level that varies across the world (with a Fresnel sky
  reflection and a sun glint), and snow settles on the high, flat parts.

![](docs/images/materials_compare.jpg)

## Putting it together

Preset 10 combines hex tiling, priority blending, landmark control, bombing, self macro variation, lighting,
parallax and TAA:

![](docs/images/everything.jpg)

---

# Measuring repetition

"Does it look tiled?" is subjective, so the demo also measures it ([`Repetition.cpp`](src/Repetition.cpp)).
**Measure current** / **Measure all presets** in the GUI (or `--capture`) renders the top-down view without fog and then:

1. takes the luminance and **high-passes** it, because large soft patches correlate over long distances without
   being repetition;
2. computes its 2D **autocorrelation** with an FFT (Hann window, zero padding, each lag normalised by the
   window's own overlap);
3. reports the **highest correlation** at any shift of at least a quarter of a repeat.

A score near 1 means the image matches a shifted copy of itself: an obvious repeat. A score near 0 means it
doesn't. The camera height scales with the texture's real-world size, so every texture is measured over the same
number of repeats.

Procedural texture, 1600×900, NVIDIA GeForce RTX 5060. GPU time is the median of 32 frames of the ground pass
at the top-down camera:

| Preset | Repetition | Ground pass |
|---|---|---|
| 1 Naive | **0.99** | 0.10 ms |
| 2 Random cells | 0.06 | 0.12 ms |
| 3 Hex, linear blend | 0.05 | 0.23 ms |
| 4 Hex, histogram-preserving | 0.05 | 0.19 ms |
| 5 + Priority | 0.05 | 0.19 ms |
| 6 + Macro (noise) | 0.05 | 0.30 ms |
| 7 + Macro (self) | 0.05 | 0.23 ms |
| 8 Wang tiles | **0.27** | 0.13 ms |
| 9 Stochastic + TAA | 0.07 | 0.22 ms |
| 10 Everything | 0.06 | 0.45 ms |

How to read it:

* The metric is good at one thing: **lattices**. The naive repeat scores about 1 and the 16 Wang tiles clearly
  stand out. Every hex-based technique removes the lattice.
* It does **not** see seams (step 2 scores well), ghosting (step 3) or flatness at large scale (step 7). That's
  what the images are for. Use the score alongside your eyes, not instead of them.
* The top-down camera barely triggers parallax, which fades out with distance and needs a grazing view. At the
  ground camera, preset 10 costs **1.5–2 ms**, because the parallax ray march re-evaluates the full hex blend
  at every step. A game would march a cheaper height, for example one tap from the dominant hex.

---

# Showcase: 20 real textures

`tools/fetch_textures.ps1` downloads 20 CC0 textures from Poly Haven, chosen to cover different kinds of scene,
each with a note on what it stresses. Only each material's diffuse map is used, in keeping with the one-texture
rule. Poly Haven's real-world size sets the metres per repeat. Textures with a strong direction (ripples,
planks, tracks, baked shadows) are marked *directional*, and random rotation starts off for them.

Each image below is a split screen from the mid camera: **the naive repeat on the left, preset 10 on the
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
* **`coast_sand_01`** (15 m, directional, by Rob Tuytel). Directional wind ripples: random rotation would turn them every way, so it starts off.

### Seen from the air

<p><img src="docs/images/suite_aerial_grass_rock.jpg" width="49%" alt="aerial_grass_rock"> <img src="docs/images/suite_aerial_mud_1.jpg" width="49%" alt="aerial_mud_1"></p>

<p><img src="docs/images/suite_rocky_terrain_02.jpg" width="49%" alt="rocky_terrain_02"></p>

* **`aerial_grass_rock`** (15 m, by Rob Tuytel). Large, unique rocks in grass: strong landmarks. Landmark control and keep rate.
* **`aerial_mud_1`** (8 m, directional, by Rob Tuytel). Muddy tracks from above: long directional tracks get cut at cell borders. Rotation starts off.
* **`rocky_terrain_02`** (90 m, directional, by Amal Kumar). Aerial terrain with baked sun shadows: rotation would point shadows every way, so it starts off.

### Man-made

<p><img src="docs/images/suite_asphalt_02.jpg" width="49%" alt="asphalt_02"> <img src="docs/images/suite_concrete_floor_worn_001.jpg" width="49%" alt="concrete_floor_worn_001"></p>

<p><img src="docs/images/suite_cobblestone_floor_01.jpg" width="49%" alt="cobblestone_floor_01"> <img src="docs/images/suite_herringbone_brick.jpg" width="49%" alt="herringbone_brick"></p>

<p><img src="docs/images/suite_old_wood_floor.jpg" width="49%" alt="old_wood_floor"></p>

* **`asphalt_02`** (3 m, by Rob Tuytel). Urban road: fine grain plus a few stains, and the stains are the landmarks.
* **`concrete_floor_worn_001`** (3 m, by Dimitrios Savva, Rico Cilliers). Worn industrial floor: large soft stains. Landmark control and self macro.
* **`cobblestone_floor_01`** (1 m, by Rob Tuytel). Structured cobbles: blending cuts stones in half. A failure case for hex blending.
* **`herringbone_brick`** (1.8 m, directional, by Rob Tuytel). Strict pattern: every stochastic method breaks it. Shows where these techniques stop.
* **`old_wood_floor`** (3 m, directional, by Guillaume Monsergent). Indoor planks: long directional structure, rotation starts off. Compare hex cells with Wang tiles.

## Repetition scores for every texture

Top-down repetition score of every preset on every texture (scores of 0.2 and above in bold):

| Texture | Naive | Random cells | Hex linear | Hex histogram | + Priority | + Macro noise | + Macro self | Wang | Stochastic | Everything |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `gravel_floor` | **0.97** | 0.05 | 0.02 | 0.02 | 0.02 | 0.02 | 0.02 | **0.67** | 0.04 | 0.03 |
| `ganges_river_pebbles` | **0.99** | 0.07 | 0.05 | 0.05 | 0.04 | 0.04 | 0.04 | **0.38** | 0.06 | 0.06 |
| `forrest_ground_01` | **0.98** | 0.06 | 0.04 | 0.04 | 0.04 | 0.04 | 0.04 | **0.50** | 0.06 | 0.04 |
| `forest_leaves_02` | **0.99** | 0.07 | 0.04 | 0.04 | 0.04 | 0.04 | 0.04 | **0.33** | 0.06 | 0.06 |
| `brown_mud_leaves_01` | **0.98** | 0.05 | 0.03 | 0.03 | 0.03 | 0.03 | 0.03 | **0.55** | 0.06 | 0.04 |
| `leafy_grass` | **0.98** | 0.06 | 0.03 | 0.04 | 0.03 | 0.04 | 0.04 | **0.53** | 0.06 | 0.04 |
| `mossy_rock` | **0.99** | 0.07 | 0.05 | 0.05 | 0.04 | 0.04 | 0.04 | **0.34** | 0.05 | 0.06 |
| `dry_ground_rocks` | **0.98** | 0.07 | 0.04 | 0.04 | 0.04 | 0.04 | 0.04 | **0.39** | 0.07 | 0.06 |
| `mud_cracked_dry_riverbed_002` | **0.98** | 0.06 | 0.04 | 0.04 | 0.04 | 0.03 | 0.04 | **0.37** | 0.06 | 0.04 |
| `red_sand` | **0.93** | 0.06 | 0.03 | 0.03 | 0.03 | 0.03 | 0.03 | **0.52** | 0.04 | 0.04 |
| `snow_02` | **1.00** | 0.06 | 0.06 | 0.08 | 0.06 | 0.06 | 0.06 | **0.30** | 0.07 | 0.05 |
| `coast_sand_01` | **0.99** | 0.11 | 0.05 | 0.05 | 0.05 | 0.05 | 0.05 | **0.45** | 0.08 | 0.06 |
| `aerial_grass_rock` | **0.99** | 0.08 | 0.05 | 0.04 | 0.05 | 0.05 | 0.05 | **0.40** | 0.07 | 0.06 |
| `aerial_mud_1` | **0.99** | **0.41** | **0.33** | **0.34** | **0.23** | **0.23** | **0.23** | **0.46** | **0.24** | **0.24** |
| `rocky_terrain_02` | **0.98** | 0.11 | 0.06 | 0.06 | 0.05 | 0.06 | 0.06 | **0.48** | 0.08 | 0.08 |
| `asphalt_02` | **1.01** | 0.07 | 0.05 | 0.05 | 0.05 | 0.05 | 0.05 | **0.64** | 0.07 | 0.07 |
| `concrete_floor_worn_001` | **0.91** | 0.05 | 0.02 | 0.02 | 0.03 | 0.02 | 0.03 | **0.48** | 0.03 | 0.03 |
| `cobblestone_floor_01` | **0.99** | 0.11 | 0.07 | 0.07 | 0.06 | 0.06 | 0.06 | **0.35** | 0.07 | 0.07 |
| `herringbone_brick` | **0.98** | 0.12 | 0.06 | 0.07 | 0.05 | 0.05 | 0.05 | **0.33** | 0.08 | 0.05 |
| `old_wood_floor` | **0.99** | **0.23** | 0.15 | 0.15 | 0.10 | 0.10 | 0.10 | **0.41** | 0.11 | 0.11 |

What the suite shows:

* **The hex-based techniques remove the lattice**: the naive repeat scores 0.91–1.01,
  while steps 3–7, 9 and 10 score 0.02–0.08 everywhere except `aerial_mud_1` and `old_wood_floor` (below).
* **Random cells** score well too, but have seams (step 2). The metric cannot see seams.
* **16 Wang tiles are not enough** to hide the lattice on any texture (0.30–0.67). It measures strongest on fine,
  uniform textures such as gravel (0.67) and asphalt (0.64).
* **Some directional textures** keep part of their score (`aerial_mud_1` 0.24, `old_wood_floor` 0.11). With
  rotation off, their parallel tracks and planks line up across cells, and the metric measures that alignment
  along with any repetition. It is a real trade-off: random rotation would lower the score but look wrong.
* **Structured textures** score well but do not look right up close: hex blending cuts bricks and cobbles in
  half. Wang tiles, which never cut or rotate, are the better starting point for them.

---

# What it costs

* **Memory.** One 1024² RGBA8 texture with mips (5.6 MB, the same as the original), a 44 KB LUT buffer and a
  1.4 KB constant buffer of detected features (landmarks, sprites, per-mip statistics). The render targets are an
  RGBA16F scene, two RGBA16F TAA history buffers and a 32-bit depth buffer.
* **Bake.** About 1 second per layout for a 1024² texture, on the CPU at startup. In a game this would run in
  the asset pipeline.
* **GPU.** See the table above: from 0.10 ms (naive) to 0.45 ms (everything) for a 1600×900 view of the plane
  on an RTX 5060, plus the parallax cost at grazing angles.

The Dear ImGui font atlas is a texture too, but it belongs to the UI, not to the ground.

# Limitations and ideas

* **Structured textures** (bricks, cobbles, planks) cannot take random offsets, rotations or blends; see
  `herringbone_brick` and `cobblestone_floor_01` in the gallery. Wang tiles are the right tool there, but the
  tile synthesis would need to respect the structure, for example by cutting along mortar lines.
* **Baked lighting.** Random rotation also rotates baked shadows. Try `rocky_terrain_02` with rotation on.
* **Wang corners.** Edge-based Wang tiles only guarantee matching edges. Where four tiles meet, small corner
  mismatches can appear. Corner tiles (Lagae & Dutré) fix this at the same atlas size.
* **Normal maps.** With a normal map the same transforms apply, but tangent-space normals must also be rotated
  by each sample's rotation.
* **8-bit Gaussian storage.** The tails of the Gaussian get few code values. A 16-bit texture would be more
  precise: still one texture, at twice the memory.
* **The metric** detects lattices, not seams or blur. A perceptual metric would complement it.

# Code tour

| File | Contents |
|---|---|
| [`src/TextureBake.cpp`](src/TextureBake.cpp) | The offline step: procedural texture, PCA, Gaussianisation, priority, per-mip LUTs and statistics, Wang atlas synthesis, landmark and sprite detection |
| [`shaders/Ground.hlsl`](shaders/Ground.hlsl) | Every tiling method and every layered feature, in one pixel shader |
| [`shaders/Resolve.hlsl`](shaders/Resolve.hlsl) | The TAA resolve |
| [`shaders/ShaderShared.h`](shaders/ShaderShared.h) | Constant buffer layouts, compiled as both HLSL and C++ so the two sides always agree |
| [`src/Repetition.cpp`](src/Repetition.cpp) | The FFT autocorrelation repetition metric |
| [`src/Settings.h`](src/Settings.h) | Every GUI setting, the 10 presets and the camera presets |
| [`src/Demo.cpp`](src/Demo.cpp) | Window, D3D12 device and resources, texture upload, frame rendering, input |
| [`src/Gui.cpp`](src/Gui.cpp) | The ImGui settings panel |
| [`src/Capture.cpp`](src/Capture.cpp) | Screenshots, measurement, and the `--capture` / `--suite` modes |
| [`tools/fetch_textures.ps1`](tools/fetch_textures.ps1) | Downloads the test suite and writes its manifest |
| `src/main.cpp`, `Math.h`, `Helpers.h`, `TextureLibrary.cpp` | Command line, camera maths, small Win32 / D3D12 helpers, the suite's manifest reader |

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

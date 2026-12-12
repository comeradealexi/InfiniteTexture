# Downloads a suite of CC0 test textures from Poly Haven (https://polyhaven.com, public domain / CC0) into
# ../textures and writes textures/manifest.tsv, which the demo's "Texture library" list reads.
#
# Only the diffuse (colour) map of each material is fetched: the demo's rule is ONE texture per material.
# Each texture was picked to stress a different scenario; the note is shown in the GUI.
#
#   powershell -ExecutionPolicy Bypass -File tools\fetch_textures.ps1               # 1k (~25 MB total)
#   powershell -ExecutionPolicy Bypass -File tools\fetch_textures.ps1 -Resolution 2k  # 2k (~90 MB, slower bake)

param(
    [ValidateSet('1k', '2k')]
    [string]$Resolution = '1k'
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

# id | metres per repeat (real-world size from Poly Haven) | author | scenario note | default random rotation per
# cell: any angle, none, flip (180 degrees only), small (+-15 degrees) or small+flip. Grouped by kind of scene.
$suite = @(
    # Natural ground, close range
    @('gravel_floor',                 2.25, 'Jenelle van Heerden, Matterfield', 'Easy case: dense, uniform gravel. Every method short of naive should hide the repeat.', 'any'),
    @('ganges_river_pebbles',         2.16, 'Amal Kumar',  'River bed of rounded pebbles: many clean stones, ideal sprites for texture bombing.', 'any'),
    @('forrest_ground_01',            2.0,  'Rob Tuytel',  'Organic forest floor (needles, twigs). Random rotation is safe; priority keeps twigs on top.', 'any'),
    @('forest_leaves_02',             3.0,  'Rob Tuytel',  'Autumn leaf litter: overlapping objects with no gaps. Priority blending stacks leaves.', 'any'),
    @('brown_mud_leaves_01',          1.3,  'Rob Tuytel',  'Sparse, distinct leaves on mud: what the eye tracks. Try bombing and landmark control.', 'any'),
    @('leafy_grass',                  2.0,  'Charlotte Baglioni', 'Meadow grass with clover: hides tiling up close; large lawns need macro variation.', 'any'),
    @('mossy_rock',                   3.0,  'Rob Tuytel',  'Rock with moss: two materials in one texture. Watch for colour mixing in wide blends.', 'any'),
    # Dry, low-contrast and patterned natural ground
    @('dry_ground_rocks',             4.0,  'Rob Tuytel',  'Cracked earth with rocks: crack lines get cut where hex cells blend. Compare blends.', 'any'),
    @('mud_cracked_dry_riverbed_002', 2.0,  'Dario Barresi, Dimitrios Savva', 'Dry riverbed: crack polygons are semi-structured, and blending can break them.', 'any'),
    @('red_sand',                     3.0,  'Rohit Seervi', 'Desert sand: nearly uniform, so the repeat shows as faint shading. Macro variation.', 'any'),
    @('snow_02',                      2.0,  'Rob Tuytel',  'Low contrast: repetition comes from faint shading. Macro variation matters most here.', 'any'),
    @('coast_sand_01',                15.0, 'Rob Tuytel',  'Directional wind ripples: rotation is limited to small angles plus 180 degree flips.', 'small+flip'),
    # Seen from the air
    @('aerial_grass_rock',            15.0, 'Rob Tuytel',  'Large, unique rocks in grass: strong landmarks. Landmark control and keep rate.', 'any'),
    @('aerial_mud_1',                 8.0,  'Rob Tuytel',  'Muddy tracks from above: small rotations and 180 degree flips keep the tracks roughly parallel.', 'small+flip'),
    @('rocky_terrain_02',             90.0, 'Amal Kumar',  'Aerial terrain with baked sun shadows: only small rotations, or the shadows would point every way.', 'small'),
    # Man-made
    @('asphalt_02',                   3.0,  'Rob Tuytel',  'Urban road: fine grain plus a few stains, and the stains are the landmarks.', 'any'),
    @('concrete_floor_worn_001',      3.0,  'Dimitrios Savva, Rico Cilliers', 'Worn industrial floor: large soft stains. Landmark control and self macro.', 'any'),
    @('cobblestone_floor_01',         1.0,  'Rob Tuytel',  'Structured cobbles: blending cuts stones in half. A failure case for hex blending.', 'any'),
    @('herringbone_brick',            1.8,  'Rob Tuytel',  'Strict pattern: every stochastic method breaks it. Shows where these techniques stop.', 'flip'),
    @('old_wood_floor',               3.0,  'Guillaume Monsergent', 'Indoor planks: long directional structure, so cells only flip by 180 degrees. Compare with Wang tiles.', 'flip'),
    # Stress test: regular patterns, where offsets, blending and rotation should fail
    @('hexagonal_concrete_paving',    1.6,  'Stephan Seeliger', 'Hexagonal pavers under hex tiling: cell borders cut the pavers. Only the Wang tiles keep them whole.', 'none'),
    @('checkered_pavement_tiles',     2.0,  'Amal Kumar',  'A strict checkerboard, the worst possible input: any offset breaks the pattern.', 'flip'),
    @('metal_grate_rusty',            0.5,  'Rob Tuytel, Dimitrios Savva', 'A regular grate under irregular rust: the rust should blend, the grate cannot.', 'flip'),
    @('marble_mosaic_tiles',          2.0,  'Amal Kumar',  'Small mosaic tiles of varying colour: structured, but every tile is different.', 'flip'),
    # Stress test: unusual colour, and almost no features
    @('multicolored_pebble_floor',    2.0,  'Dimitrios Savva', 'Pebbles of many different hues: blending must not invent colours that are not in the texture.', 'any'),
    @('moon_01',                      3.1,  'Greg Zaal, Rico Cilliers, Jenelle van Heerden, Dario Barresi', 'Lunar dust: almost uniform in colour (the craters are only in the height map), so faint shading is all that can repeat.', 'any'),
    @('cracked_red_ground',           2.0,  'Amal Kumar',  'Red-brown ground with fine, connected cracks, which blending cuts.', 'any'),
    # Stress test: long, connected features
    @('roots',                        1.67, 'Dario Barresi, Dimitrios Savva', 'Long, tangled roots: every cell border breaks them. The hardest case for priority blending.', 'any'),
    @('road_damaged',                 2.2,  'Dimitrios Savva', 'Asphalt with potholes and patches: large unique features for landmark control.', 'any'),
    @('rusty_corrugated_iron',        2.0,  'Charlotte Baglioni', 'Corrugated sheet: strong ridges in one direction, so cells only flip by 180 degrees.', 'flip'),
    # Stress test: very fine or very large scale
    @('terrazzo_tiles',               2.0,  'Amal Kumar',  'Fine speckles with faint grout lines: easy to wash out, so it tests the detail score. Flips only, for the grout.', 'flip'),
    @('aerial_sand',                  15.0, 'Rob Tuytel',  'Sand from above with vehicle tracks running one way: small rotations and flips keep them parallel.', 'small+flip')
)

$root = Split-Path -Parent $PSScriptRoot
$dir = Join-Path $root 'textures'
New-Item -ItemType Directory -Force $dir | Out-Null

$manifest = @("# id`tfile`tmetres`tauthor`tnote`trotation   (generated by tools/fetch_textures.ps1; textures are CC0 from polyhaven.com)")
foreach ($t in $suite) {
    $id = $t[0]
    $file = "${id}_$Resolution.jpg"
    $path = Join-Path $dir $file
    if (Test-Path $path) {
        Write-Host "have     $file"
    }
    else {
        # File names on the CDN are not uniform (diff / diffuse / ...), so ask the API for the exact URL.
        $files = Invoke-RestMethod -Uri "https://api.polyhaven.com/files/$id" -UserAgent 'InfiniteTexture-demo'
        $url = $files.Diffuse.$Resolution.jpg.url
        Write-Host "download $url"
        Invoke-WebRequest -Uri $url -OutFile $path -UserAgent 'InfiniteTexture-demo'
    }
    $manifest += "$id`t$file`t$($t[1])`t$($t[2])`t$($t[3])`t$($t[4])"
}
Set-Content -Path (Join-Path $dir 'manifest.tsv') -Value $manifest -Encoding utf8
Write-Host "Done: $($suite.Count) textures in $dir"

# Planet: changes and what each fixed

- **Date:** 2026-08-29
- **Component:** world (TerrestrialPlanet)
- **Found by:** perf, VRAM and visual reports

## Problem
- **Removed fallback terrain (2026-10-18)**: the tessellated clipmap, the untessellated biome mesh, the triplanar (never drawn), the physics near-ground ring and the cull compute were the pre-v5 terrain; not drawn with v5 but their cull buffers (~25 MB + patch index) were uploaded anyway. Only `simple.vert/.frag` remains (`HARUKA_TERRAIN_V5=0`).
- **Removed sea pipelines (2026-09-01)**: `ocean.*` and `ocean_far.*` went with the quadtree water pass. Creating never-drawn pipelines costs: 187 ms measured for the biome/tessellation ones. The far-sea sphere mesh (tens of km per quad: could not represent a lake) went too.
- **Sphere normal**: `normalize(dir)` meant relief did not exist in lighting, and `slope = 1 - dot(n, up)` was 0 on the whole planet (no slope material — rock — could ever be selected). Now central differences on the face lattice.
- **Serial layer decode = the whole start-up**: a 40 s `perf record` was dominated by the PNG decoder (~35% of all cycles: `stbi__create_png_image_raw` 15.7%, `stbi__parse_zlib` 12.8%); 4 240 + 5 654 ms = 9.9 s for eight 4096² layers. Layers are independent → parallel.
- **Log before creation**: "array de terreno: 9 capas" was printed even if creation failed, and the bind was skipped by `if (RHI::valid(...))`: an UNBOUND sampler2DArray (undefined behaviour). ~200 MB of VRAM: a plausible failure, invisible.
- **Props ~9 cm in the air**: the near field used a literal `2.0f` for the anchor while the render evaluated at 4 m.
- **`loadBiomeTextures` removed**: eight loose biome textures no shader sampled any more (8 loads of ~3 s and ~176 MB of VRAM per planet); the last survivor loaded `sand_albedo.png` AGAIN. The shore now uses the array layer from `TerrainMaterialTable::shoreLayer`.
- **Voronoi enums**: `emplaceNode<VoronoiNode>(F1, Euclidean)` converted to (seed, scale) = (0, 0.0f); harmless by accident, found when moving to `enum class`.
- **Bake thread cap 8**: half of a 16-thread machine idle during a 22 s biome bake with a frozen window. Rows are disjoint and each thread builds its own graph.
- **Cache read failures silent**: a valid cache file (PIL and stb both read it) was re-baked for 3 minutes without saying why — most likely memory (18750×9375: 703 MB for stb + 703 MB output, 1.4 GB peak).
- **Zone map interpolated**: it is a map of INDICES; Linear, box downscale or mipmaps invent colours that fall to the nearest material (often water): flooded continents, multi-coloured water. With 5 distant colours the damage was hidden; with 12 the border became noise. Now point rescale, NEAREST, no mipmaps. (Earlier, Nearest without that reasoning made 10 km texels look like hard squares; the shader handles interpolation of the colour field separately.)
- **`rebuild` lost relief**: it built a mesh from raw geology only; a planet with an elevation or zone map regenerated without relief and with sea/land erased.
- **Lake window from orbit**: refining lakes at 62 m/texel costs 20.7 ms every 4 km of movement, invisible from 500 km (0.12 mrad); `terrain_node_orbit_coverage` took the suite from <500 s to not finishing in 900.
- **Per-recentre copies**: 134 + 134 MB copied per recentre (~10 ms in `compute.prepare`); shared snapshot pointers now.
- **Server ground**: see the server-ground history file; the float field is written next to the PNG (the 16-bit PNG quantises to ~1 m).

## Cause
—

## Fix
See each item.

## Where
`src/Haruka/World/Planet/Planet.cpp`

## Clipmap era (2026-08) and the near terrain
- **Altitude measured from the reference sphere**: over terrain at 216 m `camAlt` was 218 m, so the `< 20 m` clipmap condition almost never held inland: the fine terrain was OFF and the base mesh drew ~650 m quads underfoot (the ground a flat sheet tens of metres below; physics separated metres from the drawing — the big disparity).
- **Clipmap switched off above 20 m**: the base mesh took over with 306 m polygons at 936 m altitude. Then a global stretch fixed coverage but made near resolution depend on YOUR HEIGHT (128 m quads underfoot at 640 m). Nested rings (each 2× the previous, hollow centre) kept 4 m quads near at any height; ring count from the HORIZON `sqrt(2·R·h)` (1.7 m: 4.7 km → 3 rings; 355 m: 67 km → 7; 2.5 km: 178 km → 8) at a cost of ~2 433 patches vs 961 at ground level.
- **Hard altitude threshold** (~2.5 km, hysteresis 2.9 km): crossing it switched the clipmap off and the base mesh reappeared at once ("the layer at +3 km"). Moving the threshold only moves the step (already done twice with the fine-relief cut 2 km → 20 km). No threshold: `edgeFactor` collapses the grid from orbit.
- **Blend band 0.70-0.95 hypothesis**: thought to flatten the outer 30%; pushing it to 0.88-0.98 was tried and REVERTED — the outer ring is always ≥ horizon, so the band is behind it. The real cause was the finest terrain octave never activating (`TERRAIN_TRIM_FLOOR_PIXEL`).
- **Profiler scope `planet.clipmap.draw`** survived the clipmap (removed 2026-08-24) with `planet.v5.draw` nested inside, suggesting v5 hung from it.
- **Bisection switches** not logged: `HARUKA_TERRAIN_V5_DEBUG` "same with all 3" made a correct hypothesis look discarded.
- **Frustum from `proj` on Vulkan**: `Camera.cpp` negates `p[1][1]` on Vulkan, so `tanHalfY`, `fovY` and the cone half-angle came out NEGATIVE and `nodeOutsideFrustum` culled almost everything.
- **Sea drawn on dry bodies (a moon)**: the guard only required the terrain grid and bake. `m_hasWater` now comes from the FIELD (`bakeWaterMap`).
- **Clipmap sea removed (2026-09-01)**: square ring grid → flat corners, smooth-sea rings at each ring border, tessellation unaware of wave amplitude, far sphere double alpha-blended over rings. Replaced by the quadtree water pass. With `HARUKA_TERRAIN_V5=0` there is no water, and it says so.
- **Cave half loaded**: with a 260 m radius a 700 m cave box loaded halfway; removing the edge wall showed the HOLE where the gallery continues.
- **Nodes generated before the bake**: `R + detail` instead of `R + baseH + detail` (no continents, ±4 km below the clipmap, a step at the transition); and without the height sampler the pool published empty ranges (`SIN RANGO 3070` of 3070), so LOD, stride and frustum envelope were all measured at sea level.
- **Night side black**: fixed, tiny ambient made the night side a black sheet; ambient also came as a scalar × fixed tint, 5-8× below real light.

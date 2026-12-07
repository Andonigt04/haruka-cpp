# Terraces and half-circles on the ground at the coast (05-12)

## Problem

Reported in game at the coast (31.08, 126.10): many half-circle marks on the ground that are not in
any texture; where there are many, they form stairs. Steep coastal slopes showed dark risers and lit
treads in a zigzag. The ridge against the sky stayed smooth.

## Cause

The ground is `baseH` (the equirect bake, 8192×4096 on Earth, ~4.9 km per texel) plus procedural
detail. The detail was computed in double; `baseH` was read with `harukaEquirectUV(vec3(dir))`,
which computes `atan`/`asin` and the uv in **float**. A uv in [0.5, 1) moves in steps of 6e-8; times
8192 texels of 4.9 km, the sampled point moves in jumps on the ground. Every vertex inside one jump
reads the same `baseH`: flat treads with a riser between them.

Measured (numpy, the same float32 operations, at 31.08 N 126.10 E):
- east-west: a jump every 1-4 m, irregular (hence the zigzag); up to 4.9 m off the double value;
- north-south: a jump every 0.4-1.3 m;
- riser = base slope × step: ~5 cm at 2 %, ~24 cm at 10 %.

It shows most at the coast because the bake is steepest there and `harukaSeaLevelAttenuation`
switches the procedural detail off near sea level (below 5 m it scales it by `baseH/5`), so nothing
hides the steps. With face-normal (low-poly) lighting every riser is a hard edge.

What it was not, checked on the way: textures (rock/sand albedo and normal have no steps); the
facet lighting (with `HARUKA_TERRAIN_LOWPOLY 0` the stairs stay); 16-bit height quantisation (0.3 m
over the whole range, and bilinear over 4.9 km texels hides it); uncommitted terrain changes (only
comments). View 10 (`HARUKA_TERRAIN_V5_DEBUG=10`) showed the blocky pattern in the node data itself.

The CPU twin (`Terrain::equirectUV` + `sampleHeightField`) was float on purpose, so physics had the
same steps as the render.

## Fix

The texel coordinate of the bake is computed in DOUBLE; only the fraction inside the texel (small)
goes to float (0.3 mm).
- CPU: `Terrain::equirectTexelD` (std::atan2 in double) and `sampleHeightField(dvec3, …)`.
- GPU: `harukaEquirectTexelD` / `harukaSampleHeightFieldD` in `lib/terrain_detail.glsl`. GLSL has no
  double trig: `harukaAtan2D` reduces to |u| ≤ tan 15° and sums the series to u^17 (worst error
  6.7e-13 rad ≈ 4 µm on Earth, checked against `math.atan` on 10 001 points). No double division and
  no driver double sqrt: the two quotients use `harukaRcpD` (float seed + two Newton steps, only `*`)
  and the radius reuses `harukaSqrtD` from `lib/cube_face.glsl` (the reason is measured there: 39 ms
  in the node pass from fp64 divisions on a GeForce). The fp64 half of `cube_face.glsl` got its own
  include guard so `terrain_detail.glsl` can include it.
- Users: `terrain_node.comp` (node heights, once per node), `terrain_node_water.vert` (twin of the
  comp), `TerrestrialPlanet::sampleHeight`, the lake-window ground, the two diagnostics in
  `Planet.cpp`, `Network/HeightField.h`, and the test twins that copy the engine path.
- Left in float, on purpose: `terrain_node.vert` `vClimate` (shading only), `harukaBakedLakeAt` and
  the CPU water lookups (nearest on coarse maps).

## Measurements

Not run in game or tests yet (user asked to build only). Expected: the ground moves up to a few metres
where the old jumps were, so golden hashes and height references in tests change. The water vertex
shader pays ~40 double multiply-adds per vertex per frame (no divisions): cost not measured.

## Where

`src/Haruka/World/Terrain/TerrainDetail.h`, `assets/shaders/lib/terrain_detail.glsl`,
`assets/shaders/terrain_node.comp`, `assets/shaders/terrain_node_water.vert`,
`src/Haruka/World/Planet/Planet.cpp`, `src/Haruka/Network/HeightField.h`.

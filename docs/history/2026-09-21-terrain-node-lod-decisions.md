# Terrain node LOD: constants and the measurements behind them

- **Date:** 2026-09-21
- **Component:** world (TerrainNode)
- **Found by:** bench (`terrain_node_*`, `terrain_stride_match_cost`)

## Problem
- **Max level was the constant 17** (right for Earth, 0.60 m/texel): a 4 R⊕ planet stopped at 2.4 m/texel and lost the 4.5 m octave; an R⊕/4 one spent two levels interpolating itself. Now derived from the radius ("bigger planet, more definition, automatically"). With a cap of 20, levels 18-20 were 2 732 of 5 439 nodes at 2 m height — storing interpolation.
- **Collapsed, not interpolated, extra vertex**: `r.t = (idx - b) / (nxt - b)` placed it on the coarse neighbour's line — exact in the world (0.000000 m, 0 bits GPU↔GPU) but still a T-JUNCTION: the rasteriser's sub-pixel grid opened pinholes. Seven measured-and-clean candidates before this (generator data, formula, float precision, morph, hysteresis, morph evaluation point, stride sent). `v5 F3` sweep: 21 holes worst case → 0 in all seven.
- **Detail radius / attenuation**: detail must be evaluated with `baseR = R + baseH` (4 km of difference shifts the fine octave 880 noise units); without `baseFn` `seaLevelAttenuation(0)` is 0 and the node is FLAT (caught by the golden hash).
- **errorPx 1.0 unsustainable** once the pool published real ranges: demand 6 811 nodes vs a 3 072 budget (starvation ×2.2 → spikes and flicker). `terrain_node_demand_with_range`: errorPx 1 → 6 811 nodes / 13.9 M tris; 2 → 2 187 / 17.9 M (fits); 3 → 1 160 / 38.0 M. With 1.0 there were 16 texels per drawn vertex.
- **Stride-match radius 150, not 300** (`terrain_stride_match_cost`, eye height, `HARUKA_NO_VSYNC=1`): 0 m 1.22 M tris GL 4.06 / VK 7.66 ms; 150 m 1.65 M 5.35 / 7.76; 300 m 2.38 M 7.60 / 10.77; 600 m 2.93 M 9.23 / 13.04. 150 m covers the band where disparity is 5.6-21 px for +0.1 ms on Vulkan; 300 costs 3 ms more to go from 2.8 to 1.6 px.
- **Circles in the terrain (19-09)**: with stride `s` a vertex reads the map `log2(s)` levels up; at 150 and 300 m the drawn relief dropped an octave at once (mean 0.38 m, worst 3.75 m): a roughness change on a circle around the camera. The map ramp spreads the same step over a band. Map never finer than the stride (`terrain_node_octave_cut_nyquist`: 4.5× Laplacian otherwise).
- **Continuous cut far away**: each level border was a sawtooth of the cut (16 → 8 px and back): terrain rings at 614 m, 1.2 km, 2.5 km, 4.9 km. Needs great-grandparent (k = 3) and great-great-grandparent (k = 4) maps (clipping at 3 left a 0.075 m mean step); up to 6 for shallow-water partition nodes (a straight seam at the coast, 20-09). Option (A) of TODO.md chosen by Andoni: far half of each band one octave coarser (0.38 m at 1.2 km = 0.3 px; 3.8 m at 4.9 km = 0.8 px).
- **Per-node stride**: a global stride drew the node under your feet at stride 4 (a vertex every 2.386 m) while collision underfoot has 0.5 m cells: 0.0727 m of separation — TEN times the twist (0.0076 m) being polished while this went unmeasured. Stride pops (`test_terrain_node_stride_pop`): 1→2 at 76 m 0.185 px; 2→4 at 153 m 0.247 px; 4→8 at 305 m 0.654 px.

## Cause
—

## Fix
See each item.

## Where
`src/Haruka/World/Terrain/TerrainNode.h`

## Selector, relief budget and the trim floors
- **Distribute vertices by relief (tried, not neutral)**: refining passes the `min(screenWant, collWant)`, coarsening is capped by `collWant`, so only the spending half acts. Same scene (2.5 M tris baseline): constant reference (8 × texel) → 8.6 M; arithmetic scene mean → 3.3 M; geometric mean → 4.3 M. Behind `HARUKA_TERRAIN_V5_RELIEF`, off. The first attempt with a fixed `8 x texel` reference refined nearly everything (2.8 → 8.6 M).
- **Distance to the reference sphere**: measured to sea level, so on a +2 km slope the criterion overestimated distance and under-subdivided — directional: disparity looking uphill, not downhill. Uses the node's MAX height.
- **Selector order**: a LIFO stack decided who stayed coarse once the budget ran out (`terrain_node_budget_starvation`: coarse at 485 m while fine at 1405 m; changed with camera rotation). A max-heap by screen error degrades the right ones. Sorting costs ×1.56 (2.12 → 3.32 ms at -O2), so a cheap stack pass first, heap only if the budget ran out. Culling on push, not pop (×1.51 otherwise).
- **Discard counts**: the renderer called `nodeSelectVisible` twice more with the SAME arguments and subtracted sizes — always 0 (`horizonte 0` every frame) and ~4.5 ms per frame for a constant.
- **Geometry trim floor**: with the floor at 2.0 and 4 m quads the 4.5 m octave entered at 12.5% (±8.7 cm) on vertices 4 m apart — sub-Nyquist "boiling". Derived from the consumer's cell; today the 0.5 m collision ring. Tying it to the node texel (0.596 m) to "remove clipmap residue" is WRONG (`terrain_lod_invariants`).
- **Finest octave was dead**: the tessellation cap went 64 → 32 (quad 2 m → 4 m) and the floor with it; the λ = 4.5 m octave (guard `minFeatureM < 2.25`) never activated anywhere — the smallest bump was 22 m wide ("looks coarse from everywhere"). Separate SHADING floor 1.125 m (λ/4, full weight) for per-pixel normals (`test_terrain_finest_octave`).
- **Stale doc**: `terrainTriM` was documented as "clipmap" after the clipmap was removed (2026-08-24), costing a session chasing "clipmap residue".

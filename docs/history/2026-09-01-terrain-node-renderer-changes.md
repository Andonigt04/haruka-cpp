# Terrain node pass (v5): tuning and bugs

- **Date:** 2026-09-01
- **Component:** world (TerrainNodeRenderer)
- **Found by:** bench (`terrain_node_*`), profiler, captures

## Problem
- **Default since 2026-08-24**: the node pass IS the terrain (no clipmap behind it).
- **Vertices per texel**: `errorPx` (detail) and vertex density were coupled (one vertex per texel): 1 011 nodes × 32 768 triangles = 33 M per frame, pass 53 ms vs 26 for the clipmap. Split into `vertPx`.
- **VERTPX 4 → 8 → 24** (Andoni judged "still looks fine"): Vulkan, `HARUKA_NO_VSYNC=1`: VERTPX=4 GPU 29.8-32.8 ms / 6.9 M tris; 8 → 12.2-12.6 ms / 2.0 M; no pass 7.9-8.1 ms. The cost was DRAWING, not generating (85 nodes = 4.7 ms). 23-09: 16 → ~10.25 ms of GPU for the pass, 24 → ~8 ms, GPU total 18.44 → 16.2 ms (under 16.67 at 60 Hz). Underfoot stride stays 1 (collision parity).
- **Bisection switches (2026-08-25)**: reported spikes survived FOUR measured-and-discarded causes (deep ancestor fallback, selector starvation, empty range, the generator's `SwapWindow`); rebuilding the 3.07 M vertices on CPU gives +0.0000 m excess over the field.
- **Geomorph off by default (2026-08-30)**: it hid a 0.03 px pop (worst jump 1.231 m at level 11→10, ~41 km) and cost 0.3-0.5 m of PERMANENT ground offset (the ramp reaches 1 at `errPx/2`, so a node draws its parent's surface most of its life). View 10: with morph yellow patches (0.5 m), without all green (<5 cm). Reported as "0.5-2 m disparity inside each node". Walking flicker is solved by stride HYSTERESIS.
- **Pool 1024 → 2048 → 4096**: 1024 came from when the pool published empty ranges and LOD measured from sea level. Real demand (cone-culled) is 1 013 nodes on foot vs a 768 budget: permanently saturated (`tope del selector 768 SATURADO`) → spikes (neighbours >1 level apart) and flicker. `terrain_node_demand_with_range`: 2 m → 1 013, 200 m → 955, 2 000 m → 528. Then a measured peak of 2 445 LIVE nodes; one map per node (65 KB) instead of three (195 KB): 4 096 slots = 266 MB vs 2 048 = 390 MB.
- **Generation budget tied to capacity** (`capacity/24`): raising the pool for coverage doubled per-frame generation. Per-node cost (fence, level 18): three maps 0.1393 ms, one map 0.0555 ms (85 nodes = 4.7 ms; 170 = 9.4 ms). 73% is relief evaluation (56 hashes per texel) — cannot be cheapened without breaking physics parity.
- **Unbound descriptors**: the lake field and patch bound only `if (valid(...))`: on a body without them the shader read UNWRITTEN descriptors (undefined in Vulkan) and the water drew no pixel (`testNodeWaterDraws`). The ocean block (29) was the last without a filler: with garbage `uOceanMisc.y` passes the threshold and the sea came out "like white noise".
- **Winding**: (a,c,b) was inverted; harmless with `CullMode::None` but it hid the error.
- **Horizon staircase (19-09)**: beyond the smooth sphere's horizon, a node drawn with a distant ancestor's data is a flat plateau that cuts the sky in a rectangle: skip it until its own data arrives (not near the observer).
- **Compute inside a render pass**: `generatePending` emits a barrier; inside a subpass without self-dependency it INVALIDATES the whole command buffer and the terrain was silently discarded on Vulkan. Split so the wrong order cannot be written.
- **Bake slot 15**: the near ring bound `m_baseFieldTex` directly; without a bake an invalid handle (`bindTexture(15): handle sin textura`), undefined on Vulkan.
- **Water stride**: water reused the terrain's (0.5-2 m quads near the player for an 8.7 m shortest train): `agua.costa_ms` 98% vertex work. Own quad floor and screen law; `waveVertexPx` 2 → 16 (22-09): 4.8 → 0.8 ms (frame 25 → 18 ms).
- **Pinned roots**: "correct inside the clipmap, no terrain outside": with the pool saturated, far nodes found no resident ancestor (`slot = -1`). The six roots are pinned.
- **Burst budget**: a closed loop on frame time does not work here (frame 17-32 ms untouched: dt 28.0 ms vs best 20.0); a declared 2 ms extra (36 nodes, +42%). The cap is 2× base: with 170 the terrain looked right, with 121 ancestor fallback returned.

## Cause
—

## Fix
See each item.

## Where
`src/Haruka/World/Terrain/TerrainNodeRenderer.h`

## Selection, stitching and morph (2026-08-25 crack hunt)
- **Second terrain on top when turning**: resolution ran BEFORE generation; a new leaf at the frustum edge fell to a very coarse ancestor drawn WHOLE (covering its four children; at 7 levels a sheet over the view). `terrain_node_overlap_on_turn`: turning f1 59 covered (4 levels), f4 274 (7 levels). Not resources (0 evictions, 364/2048 resident). Re-resolving after generating: 499 emitted · 457 covered (91.6%) → 252 emitted · 0 covered.
- **Drawn set not 2:1**: the selector is 2:1, but fallback creates jumps up to 4 levels (191 pairs of 11 304 with 23 fallen nodes): 1.372 m steps (0.339 m at two levels). Balancing here was TRIED and is worse: lowering a node cascades — 2 902 nodes become 277 (`terrain_node_level_balance`).
- **Footprint of the ancestor**: a missing leaf drew its ancestor's footprint (4^k leaves). Two non-resident leaves broke 101.66% of the visible area vs their 0.12% — 820× (`terrain_node_fallback_footprint`). Now the leaf draws in its place reading its sub-rectangle of the ancestor's grid.
- **Stride flicker**: without hysteresis a node at a threshold flipped stride 119 of 120 frames with the character's micro-jitter (~1 cm each): "the terrain trembles while moving".
- **One draw per node with `updateBuffer` between**: on Vulkan all recorded draws read the LAST value: coverage OpenGL 100%, Vulkan 0.2% with the same CPU numbers (365 drawn, 747 520 triangles, black screen). Now one instanced draw per stride group from an SSBO.
- **Signed level difference**: clipping `outCoarser` to 0 for finer neighbours overestimated the stitch stride and opened the T-junction it was meant to close (common with per-node stride; invisible with a global stride — the spikes went away with `HARUKA_TERRAIN_V5_STRIDE=4`).
- **Stitch vs morph were one value (`edge`)**: same-level neighbour with another stride needs stitching but NOT morph; morphing raised my edge toward the parent (a seam). Mirror mask: finer neighbour morphs toward my raw height while I morph toward mine: 2.25 m of the 2.75 m step between levels (0.495 m without it; `terrain_node_edge_audit_all`).
- **Per-node morph scalar**: two neighbours at different distances evaluated the shared edge with different morphs: up to 10.07 m of crack. Now per vertex with its own distance.
- **Ancestors 5 and 6 in `slot.w`**: with 4 ancestors, nodes lowered two extra levels under shallow water cut at 4 and drew a finer map than the neighbour: a straight one-octave seam at the coast (20-09).
- **Water stitching (14-11)**: with the real sea (Hs ~1 m) the wave sagitta over a coarse span left cracks showing the bottom (orange lines).
- **Water-max cache emptied at a cap**: re-paid the 9×9 ring in one frame (13 ms spike every ~7 frames walking); LRU eviction now.
- **Centre in one vec4**: a float at 6.37e6 has a 0.5 m ulp: the terrain jumped half a metre at each camera step (0.53 m between frames at 5 m/s). Split: coarse part quantised to 64 m, fine part separate.
- **Unbound sampler of another type** (GL unit 15 keeping a sampler2D where the shader declares sampler2DArray) invalidated the whole draw and broke two unrelated bench tests.
- **Audit data public**: during the 2026-08-25 crack hunt SIX CPU models said "clean" while the shader left a seam; the unread datum was the stitch stride each node receives.
- **Burst budget 170 → 121 → 170**: 121 was chosen because 170 broke character movement — the cause was physics running one collision step with raw dt (see ground collision history).

# Props by nested pixel levels instead of distance rings (05-12)

**Seen:** trees and other props kept popping in, and half-circle arcs showed on the hills at the coast.
Seating far clumps on the slope (2026-12-05-far-clumps-on-slopes.md) did not touch it.

**Cause:** the engine scatter used rings around the camera (1000 m of 12 m cells with loose props,
then 40 m and 120 m cells with one clump each) and re-ran every ~30 m of travel (or ~1.5 s when
flying). The rings moved with the camera, so at each ring edge cells switched at once between loose
props and a clump, and the 300 m "crossfade" was a density dice: whole cells appeared or vanished.
The new scatter replaced instances in one go. On a hillside a ring edge reads as an arc
(half-circle) and its advance as trees popping. The load controller also grew the radius 6→24 km in
3 km jumps at start, each one a full re-scatter with a new far grid. It also broke the rule "LOD by
pixels and ms, never distance bands".

**Fix (`PropPixelLod`, PropScatter.h; on by default in PropSystem, `HARUKA_PROP_NESTED=0` = rings):**
- The level of each cell comes from how many pixels it covers: loose props in the fine cells while a
  fine cell is ≥ `indPx` (15) px; beyond, one clump per node of the cube-face quadtree at the level
  whose cell is ~`clumpPx` (40) px. Parent and children share weight (tent 1 − |t − L|, t(d) =
  k − log2 d). Same cell identities as before for loose props (fine cell), so saves/state keep.
- The CPU emits a SUPERSET (margin 120 m for camera travel until the next re-scatter); each instance
  carries kind + level in the high bits of its break mask (bits 16-22; mask = bits 0-15). The GPU
  weighs it with THIS frame's distance (`lib/instance_lod.glsl`, generic) and scales the instance
  from its base (no `discard`: props keep early-z). Swapping scatters changes nothing visible.
- The far edge fades over its last 10 % and follows the radius smoothly (3 km/s), not in 3 km jumps.
- The CPU sweep skips instances whose GPU weight is zero (same bounds, squared distances).

**Measured (`prop_nested_stability`, flat field, 30 m camera step):** loose 0-446 m whole, fade to
744 m; at the swap 0 props appear, 0 vanish, 0 move (rings: 505 props pop on the same step); max
weight change 0.15 per 30 m. 39 k instances vs 30.6 k with rings (superset; drawn ~28.7 k), scatter
25.6 ms vs 29.3 ms.

**Open:** `clumpPx`/`indPx` are fixed; the ms budget still drives only mesh LOD and the radius. Next:
let the controller move them. Shadows need no fade (±42 m box, all whole).

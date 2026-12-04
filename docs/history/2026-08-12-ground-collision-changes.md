# Ground collision: near/far bodies, rebuilds and what they broke

- **Date:** 2026-08-12
- **Component:** physics (PhysicsEngine ground)
- **Found by:** logs while walking, `terrain_collision_*` tests, `CharContacts` probe

## Problem
- **One ground body rebuilt every 48 m**: the ground you STAND on stayed anchored up to 48 m back while the drawn clipmap re-anchored every 4 m; no node survives an anchor change (8 of 257 049), so disparity could not go below the cell's sagitta — a STRUCTURAL offset. Split into near (ring 0, ±256 m, 16 900 nodes, ~20 ms) and far (213 000 nodes, ~280 ms) bodies with two cadences.
- **Far started at ring 1**: rings 1-3 were in BOTH bodies (32-256 m sampled, uploaded and queried twice). Derived from the near body's reach — but only in the initial build; the REBUILD kept the literal `1` (log: `10 anillos · 854 KB` at start, `13 anillos · 1052 KB` 50 s later). And not just memory: the two copies are from different instants/anchors (12 near revisions vs 3 far in 5 s), two different surfaces in the same place, and the character stood on the higher one.
- **New BodyID per rebuild**: `RemoveBody`+`DestroyBody`+`CreateAndAddBody` gave a new `BodyID`; `CharacterVirtual` tracks contacts by BodyID, so it lost the ground it stood on for one update — on a slope, sliding down ("fights going up a hillside"). Happened every few metres (and every frame standing on a cell edge before the dead band). Now `SetShape` keeps the id.
- **Spawn ground was a copy** of the MeshShape assembly and lost the rings and the near heightfield. One `buildGroundShape` now.
- **Far rebuild threshold 0.5 m** (30× finer than its own inner ring cell of 16 m): ±262 km rebuilt every 0.25 s walking downhill (12 rebuilds in 10 s at 41-51 ms each). Derived from the far ring's cell.
- **Ground changing without moving** (a cave mouth loading, a pickaxe stroke): the ring was built before the field existed and the player floated over the hole until walking 4 m.
- **stepUp/stepDown tuned for a 4 m grid, now 0.5 m**: the capsule touches ~7 triangles (7 ground contacts standing STILL, `CharContacts`) and `stepUp = 0.40` over 0.12 m bumps triggers Jolt's stair path constantly (stuck, heavy). Env `HARUKA_CHAR_STEPUP` / `HARUKA_CHAR_STEPDOWN`.
- **Single physics step with raw dt**: frames of 17-32 ms (1/59-1/31 s) exceed Jolt's ~1/60; raising terrain generation budget (+4.7 ms) made the character get stuck. Sub-steps by dt (max 4).
- **Far bodies' ground from the query, not the mesh** (requirement 2026-08-31: visible = collidable at 10-100 km, the same for all clients): ring mesh vs ground stood on at 10 km (256 m cells) mean 3.12 m worst 8.12 m; 100 km (2048 m) mean 23.6 worst 39.4 m. Changing the octave cut gives the same (distance 8.12, ring cell 18.15 — WORSE, foot cut 8.08): a 256 m cell cannot carry 4.5 m relief. `terrainHeightAt` is a pure function of position: 109 ns per query.
- **Debug mesh slots re-based**: a `shift = debugMeshCenter[slot] - ref` assumed per-slot frames, but vertices are already world; after a near rebuild the far body was drawn offset (wire self-test worst 0.0051 → 2.2039 → 2.4276 m) — the instrument bent while walking.

## Cause
—

## Fix
See each item.

## Where
`src/Haruka/Physics/PhysicsEngine.cpp`

## Collision grid (TerrainLOD.h)
- **Uniform block**: with 3 m collision cells vs 4 m render quads the surfaces separated 6.2 cm on foot and 1.20 m at the clipmap box edge; with matching lattices the separation is exactly 0. Full grid 3 m step without block: 187² = 34 969 vertices · 69 192 tris → ±256 m block: 297² = 88 209 · 175 232 (×2.52). Block radius: ±128 m 4 225 vert / 8 192 tris; ±256 m 16 641 / 32 768 (chosen, 5.3× margin over the 48 m drift); ±512 m 66 049 / 131 072.
- **Cell growth 0.016**: 449 nodes/axis · 201 k vert · 401 k tris (×2.3 over 175 k); 0.008 → 637 · 406 k · 810 k (×4.6); copying the render literally (4 m to 1 km) → 1.12 M tris (×6.4).
- **Rings instead of the far MeshShape**: a rebuild handed Jolt 257 049 vertices / 479 814 triangles: sampling 454-640 ms, `MeshShape::Create` 802-1274 ms (65%), near heightfield 29-52 ms, total 1300-1900 ms. Isolated: MeshShape 700-740 ms vs 11 HeightFieldShapes (±256 m … ±262 km) 18.3 ms (38× cheaper) with fewer samples and more reach. Re-meshing only the perimeter is impossible: after 48 m of drift 8 of 257 049 nodes coincide east, 9 126 north (the longitudinal step is `quad·cos(lat)`).
- **Ring cell cap inside the clipmap box**: without it, seams 256 m 0.15 m; 512 m 0.55; 1 km 1.3-1.7; 2 km 2.4-2.9; 8 km 10; 131 km 107-111 m — worse than the mesh's 0.68 m sagitta exactly where it matters.
- **Cell progression inside the box**: it grew ×1.12 with a 25 m cap (10, 16, 25 m vs 4 m quads): no shared vertex beyond ~256 m. And `s` accumulated across ~250 inner rings: the first step outside the box was 1.12^250 m and the grid ended at ±1988 m.
- **Phase alignment**: steps of 8 m reached 504, not a multiple of 16; after doubling, nodes sat at ≡8 (mod 16): 19 256 of 140 625 nodes off the render lattice by 8 m (`clipmap_vertex_lattice`, since deleted — nothing guards the heightfield's first-node asymmetry now).
- **Anchor step in radians**: lat and lon quantised with the same radian step; the longitudinal jump was `QUAD_M · cos(lat)` = 3.785 m vs 4.000 at 18.9° (0.430 of a cell): the ground was resampled at different sub-cell positions every few metres — "I get stuck, I slide, it feels heavy" (`terrain_ring_anchor_drift`).
- **Fine stack start**: lowering only the octave cut with 4 m cells is sub-Nyquist and tripled the twist (tried and reverted); the stack now starts at ±32 m with 0.5 m cells.

## Anchor dead band (2026-08-14)
Standing still on a cell edge: 69 rebuilds in 8 s alternating between exactly two meshes (9 409 vertices, 18 432 triangles each, 5-6 ms); the quad twist measured 0.040 m on one and 0.044 m on the other. Dead band of 0.75·quad, in the trigger (not in `terrainClipFrame`, which must stay a pure function of position).

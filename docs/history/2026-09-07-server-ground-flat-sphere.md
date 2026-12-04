# The server judged noclip against a flat sphere

- **Date:** 2026-09-07
- **Component:** network (rules module, height field)
- **Found by:** measurement 2026-09-01 (Earth-radius planet, 512 golden-angle directions)

## Problem
The validator judged noclip against `sampleTerrainV2`, which in this branch is a stub returning 0: relief +0.00..+0.00 m, local minimum 0.0000 m everywhere. The server compared against a SMOOTH SPHERE at sea level while the client walks on the baked `TerrestrialPlanet` grid: it kicks honest players in valleys or on the sea floor and lets a mountain be crossed down to height 0.

Before that (FloorCache): the client walks on the MESH (bilinear + CDLOD morph of analytic samples), which smooths — measured with `haruka_tests earthdiag`, up to 5.12 m BELOW the analytic. The fixed 5.0 m margin kicked legitimate players standing on the ground as noclip. `sampleTerrainV2` cost ~68 µs (200k calls), 9 samples per validation ≈ 0.6 ms per player per tick.

Two attempts to patch with a constant margin (5.0 m, then 2.0 m): the first kicked honest players, the second only made the test pass.

## Cause
Server and client did not share the ground model.

## Fix
- FloorCache: the mesh is a CONVEX combination of neighbouring samples, so it never goes below the local MINIMUM; cached per cell (terrain is static). Neighbourhood radius is a FRACTION of the planet radius (32 m / 6371 km): in absolute metres, on a 5 km planet it ate the whole relief and a 20 m noclip passed (`dgs_rules_module`).
- Height field: `HeightField.h` is the exact twin of `TerrestrialPlanet::sampleHeight` (same math, order, literals), delivered via extra symbols (`haruka_rules_set_height_field` / `haruka_rules_load_height_field`, or `HARUKA_RULES_HEIGHT_FIELD=<path>`) since the DGS ABI has no channel and the field cannot be re-derived from the seed (it depends on scene assets).
- Zone simulation with Jolt (2026-09-01): client and server stand on the SAME surface; what remains is each anchoring its mesh under its own player: 8 mm (`physics_two_instances_agree`).

## Measurements
Mesh 5.12 m below analytic (earthdiag); radius 32 m → worst case 0.00 m; anchor 8.1 mm.

## Guarded by
`dgs_ground_matches_engine`, `dgs_rules_module`, `physics_two_instances_agree`

## Where
`src/Haruka/Network/DefaultRules.cpp`, `src/Haruka/Network/HeightField.h`

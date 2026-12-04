# Nested liquid levels: changes and what each fixed

- **Date:** 2026-11-27
- **Component:** physics (LiquidLevels, SwellForcing, SpectralWaves)
- **Found by:** game play and `LiquidLevels*` tests

## Problem
- **Merging overlapping boxes (27-11)**: restarting after each union and erasing mid-loop was O(K³) + copies; same result now in one pass.
- **Degrade order (27-11)**: by arrival, the requests for the water's OWN breaking (blocks of 4 columns, cheap) came after the sea-state ones (319 m radius at 0.12 m: never fit) and were degraded first — only the body chain was left, no 3D on breaking crests. Now by priority, then the costliest last.
- **Born knowing its rest level (27-11)**: with rest unset (1e9), `relaxTo` would copy the parent's HEIGHT also on land if the source loop ran after the first step.
- **Compression with tall cells (20-11 → 22-11)**: tall cells ran without compression correction because the fixed gain fed back into the wave; the real cause was a mass LEAK at the band floor (`P_SPLIT` moved particles into grid-only cells and `P_G2P` removed them without credit). Fixed: `ApicFluidCoarseSwell` −2/+12 cm on a 1/4 m wave, period +0.5%, stable.
- **Budget scale drift**: the loop scale reached 1.45 and let a 5.06 ms level grow by 5.
- **Steps per root step (27-11)**: `plan` counted 2^depth, but many integrated levels run at ×1; in the game the chain 2·1·2·1·2·2·2·1 = 32 steps for the 0.48 m 3D level, not 256 — deep levels were charged up to 8× and a 12 m 3D over the surf (9.3 M of 14 M) never fit.
- **Seams**: children as holes only up to half a band (2 cells) gave two translucent surfaces in that strip — dark lines at every seam. Now up to where their mesh ends.
- **Holes before water (21-11)**: turning the camera created children whose hole appeared before their water (frames with no sea, the bottom visible). Now only a child that already has a surface.
- **Depths (22-11)**: fixed 8 depths; with the game's 122.88 m root the finest was 0.96 m and the 3-4 m deep surf had < 5 cells → integrated, no rollers. Now up to 12 (0.06 m).
- **Unstepped 3D level (21-11)**: its height was the buffer's start (0 local, tens of metres underwater): the player sank and fine borders dropped to the floor (fins).
- **Sea clock per level**: computed every frame, mid-queue (root ahead), it gave a phase offset; now once and fixed.
- **Work spread over frames (21-11)**: all levels ran in the root's frame: ~100 ms that frame and 0 the other three (`LiquidLevelsCost`). Catch-up is now capped.
- **Swell fill per spectrum cell (17-11)**: doubling the patch leaves each old mode's energy in one of 4 modes; mode-by-mode comparison refilled the 3 empty ones fully (+75% per doubling; 7 → 1670 m ended with ×1.6 Hs, coast columns ×2.3 energy). Now per fixed-size spectrum cell: add what is MISSING.
- **Swell (2026-11-14)**: "no swell, no waves, no rollers" — the game sea only knew its own local wind (a periodic patch); swell from distant storms did not exist. `SpectralWaves` carries it across the ocean. First-order advection widened a packet ~1000 km in 4 days at 3° cells (front arrived DAYS early, `spectral_ocean_swell_dispersion`); now second-order TVD. Computing DIA per cell was almost all the cost; now precomputed.

## Cause
—

## Fix
See each item.

## Where
`src/Haruka/Physics/Fluid/LiquidLevels.cpp`, `src/Haruka/Physics/Fluid/LiquidLevels.h`, `src/Haruka/Physics/Fluid/SwellForcing.cpp`, `src/Haruka/Physics/Fluid/SpectralWaves.h`, `src/Haruka/Physics/Fluid/SpectralOcean.cpp`

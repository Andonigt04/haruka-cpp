# APIC liquid: changes and what each fixed

- **Date:** 2026-11-20
- **Component:** physics (ApicFluid)
- **Found by:** fluid test suite (`ApicFluid*`, `LiquidLevels*`)

## Problem
Dated notes moved out of `ApicFluid.cpp/.h`:
- **Seeding (22-11)**: a cell whose centre was under the bed was skipped, and other cells were seeded below the bed too — particles then rose to the bed and crowded.
- **Starting mean height (27-11)**: with the starting water (sea level, underground) "wave = height − mean" was the terrain height, and any water film "broke": cascading levels. Now the TRUE mean (the bed when dry).
- **Removal budget (19-11)**: `Config::thinBudget` (1) vs the earlier 6; `APIC_THIN_BUDGET=0|1`.
- **3D source inflow (20-11)**: `inRate` was 0, left over from when it was the inflow rate; it now carries resampling, tall cells and the surface, and it was switching them off.
- **Readback (17-11)**: `Device::copyBuffer` is submitted immediately (`submitOneShot`), BEFORE this frame's `buildField`, and returned the PREVIOUS read (the first of each fluid was empty on Vulkan). Recorded in the frame with `Context::copyBuffer`.
- **Grid shift `inFrame` (20-11)**: it opened and closed its own frame; inside the game's frame `endFrame` CLOSED and presented it half-done. Rows go in the pass UBO: rewriting params twice per frame made Vulkan see 0.
- **Mass-conserving resampling (19-11)**: not default (20-11, tried and reverted): with tall cells it loses mass at the band floor (`ApicFluidCoarseSwell` −1.5% particles in 120 s) and `ApicFluidTallCell` went 10/10 → 8/10. The non-conserving one only raises the level (`ApicFluidNested`: +2 cm).
- **`kMin3DCells` 3 → 5 (22-11)**: compression correction needs cells whose kernel sees neither bed nor surface (~5 cells deep); with fewer there were none (a 3.84 m 3D layer in 13 m depth, −0.2 m of height with the right mass: `LiquidLevelsIntegratedGameLike`).
- **Nest feed (20-11)**: `APIC_NEST_UMEAN=0` gives the horizontal velocity under the surface (the earlier behaviour).
- **Two level controls fighting (20-11)**: mass (τ 5 s) closed the error before compression, and water ended +2% and +3.9% compressed (`ApicFluidMassConserved`). Compression now has its own measure. The open border only adds and never removes (`MatchesSea` rose 2.8 cm in 2 min).
- **Edge valve (20-11)**: measured in `CalmFoam` 37×1 m: 20/80 s arrived late (Stokes transport raised the level +31 mm first); 5/20 s holds ±5 mm without oscillating (the 37 m seiche is ~25 s). Before, the same PI removed particles inside while the border, add-only, replaced them — a pump with a mean current that grew the wave.
- **Tall-cell multigrid (20-11)**: the default over-relaxation 1.8 DIVERGES with this near-singular operator (`GridMultigrid2D`); 1.3 converges (×0.35 per cycle); `ApicFluidTallCell` 9/9 with one cycle.
- **First step after create/shift (22-11)**: the border saw its cells empty and refilled them all; the child of `LiquidLevelsIntegratedGameLike` was born with +7 544 extra particles.

## Cause
—

## Fix
See each item.

## Where
`src/Haruka/Physics/Fluid/ApicFluid.cpp`, `src/Haruka/Physics/Fluid/ApicFluid.h`

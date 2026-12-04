# LiquidSea (the liquid under the camera): changes

- **Date:** 2026-11-27
- **Component:** world (LiquidSea, OpenSea)
- **Found by:** play and `OpenSeaStartup`

## Problem
- **Lakes taken by the band (27-11)**: the liquid filled a lake's basin from the edge (500 million m³ inland, without rain); a lake is planet water over a bed above sea level. Classifying by height made every crest a lake (+1.2 m of level). With hundred-metre root cells lake edges vanished and the band refilled them forever.
- **Fixed 1/60 frame (27-11)**: at 31 fps the plan believed it fit and measured 9.4-10.8 ms in 7.5.
- **Hull bodies (28-11)**: a ship (100 m bounding radius on the battleship) was treated as a sphere: it dug a crater for itself, the water under it rose and fell hundreds of metres and it sank like lead (with the liquid off it floated). Pending: the liquid feeling the hull.
- **Water visible everywhere (21-11)**: the zone was taken before the root had a read surface: a dry hole seen from above.
- **Mesh per index (21-11)**: on replanning, a 66×32-column level landed in a mesh created for 24×24 and the excess was dropped (missing near sea). (27-11) the 1.5 M vertex cap dropped a 289 k-column integrated level; now grows with the level up to a 6 M (~190 MB) memory cap, with a warning.
- **Children first (27-11)**: overlap strip drew two translucent sheets (dark line at each seam).
- **Unstepped level (21-11)**: a fresh 3D level drew a surface at the top of its grid — a ceiling 40 m up hiding the sky.
- **Seam with the parent (21-11)**: a CPU grid with a frames-old read and the nearest column every 2 child cells gave steps and crests at every border ("fins" toward the coast). Now the parent's GPU surface buffer, bilinear.
- **OpenSea**: 4 seas at FIXED winds (2.5/5/10/20 m/s), blended by current wind, had no memory (died instantly when the wind dropped) (27-10 … 04-11). Doubling all at once: 8 one-by-one rebuilds 7 → 1670 m took ~21 s of start-up (and once hung the GPU); one-by-one ended with ×1.6 swell (fixed in `initSwellModes`). State/fit 1.06 at once vs 1.46 one by one. Swell-dominated state: with the wind rule (N/16 waves) the patch kept doubling to 4.5-6.7 km (17-11); comparing peaks failed (mesh's top mode 155-232 m for λp 107 m, 19-11) → by variance.
- **Written waves removed (2026-11-14)**: Gerstner, its run-up, ripples and foam (`OceanWave.h`, `ocean_wave.glsl`) — "one water, waves emerge".

## Cause
—

## Fix
See each item.

## Where
`src/Haruka/World/Water/LiquidSea.cpp`, `src/Haruka/World/Water/OpenSea.cpp`, `src/Haruka/World/Water/OpenSea.h`, `src/Haruka/World/Water/SeaState.h`

# The game never saw water (sampleSurface stub)

- **Date:** 2026-08-24
- **Component:** world (PlanetarySystem)
- **Found by:** review

## Problem
Nobody could swim, float or drown, and `OceanWave.h` (the CPU twin of the waves) was unreachable — its only call was three lines after the early `return`. Also: lakes were a 420 m patch anchored to the player (they appeared while walking, did not match between clients), and the shore band was water on screen but dry ground for the body (12-10). A name mismatch between `m_planets` and `m_simplePlanets` silently fell back to the smooth sphere.

## Cause
`sampleSurface` returned a freshly built `TerrainSample` with `waterType = None`, so `sampleWaterLevel` answered `kNoWater` everywhere.

## Fix
Height from `sampleTerrainHeight` (the engine's ground contract), sea = `elevKm < 0` (the shader's rule), lakes from the planet-wide `bakeWaterMap` (a pure function of position), the DRAWN level including the shore band; a name mismatch is reported.

## Where
`src/Haruka/World/Planet/PlanetarySystem.cpp`, `src/Haruka/World/Planet/Planet.h`

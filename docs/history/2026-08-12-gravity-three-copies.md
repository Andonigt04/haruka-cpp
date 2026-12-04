# Gravity had three implementations

- **Date:** 2026-08-12
- **Component:** physics (PhysicsEngine, WorldProvider)
- **Found by:** review

## Problem
Every body had Earth's gravity (a moon braked you like a planet); debris and the player fell by different rules, neither using the body's mass; the third copy (`GM/r²`) did not handle the interior, so passing through the ground for a frame shot an object away. Also flat −Y gravity for dynamic bodies (only valid near the pole).

## Cause
`gravBodies()` only returned light-emitting bodies (stars), so planets were missing and a radial `9.81·R²/r²` patch toward the active planet was added — twice — on top of a separate summing loop.

## Fix
The list fixed (see `WorldSystemProvider.h`); ONE implementation of the sum (`core/planet/soi.h`) with uniform-sphere interior; `GravityBody` is an alias of the planet type (radius, SOI, parent) instead of a reduced copy.

## Where
`src/Haruka/Physics/PhysicsEngine.cpp`, `src/Haruka/Physics/WorldProvider.h`

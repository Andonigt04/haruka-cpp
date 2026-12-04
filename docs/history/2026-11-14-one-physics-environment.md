# Each solver had its own world (gravity, ground, wind)

- **Date:** 2026-11-14
- **Component:** physics (Environment)
- **Found by:** design review (2026-10-23)

## Problem
Each cloth brought its own gravity (a 9.81 lambda toward the centre, not the N-body sum that moves rigid bodies), its own ground (`getTerrainHeightAt` per particle and sub-step, or a sphere at the height below) and its own wind (a private `WindField`): three worlds for the same cloth.

## Cause
No shared environment API.

## Fix
One `Environment` (gravity, ground, wind) implemented by `PhysicsEngine`, used by rigid bodies (Jolt), cloth (XPBD) and liquids — they differ in HOW they solve, not in what world they see. No GL: the server uses it too.

## Where
`src/Haruka/Physics/Environment.h`

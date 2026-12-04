# Nothing floated in the real game

- **Date:** 2026-08-24
- **Component:** physics (PhysicsEngine water)
- **Found by:** play

## Problem
Dynamic bodies sank to the sea floor in the game. Also: water was a sphere of radius R (the wave did not exist for physics, a body below R floated even in a pit, lakes did not count); drag pulled toward zero (the sea rocked but never carried anything ashore); the breaking surf only existed for the camera.

## Cause
All buoyancy lived in `integrateForces`, which never runs with Jolt compiled (`update()` returns earlier).

## Fix
`waterForceOn`, ONE function both integrators call: surface from `waterSurfaceAt` (with the wave), buoyancy against gravity, drag toward the WATER's velocity (`waterVelocityAt`, Stokes transport), foam = aerated water (−25% buoyancy at full foam, drag ×3).

## Where
`src/Haruka/Physics/PhysicsEngine.cpp`, `src/Haruka/Physics/PhysicsEngine.h`, `src/Haruka/Physics/WorldProvider.h`

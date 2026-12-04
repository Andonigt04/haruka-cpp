# Vehicles and hull physics: changes

- **Date:** 2026-11-29
- **Component:** physics (PhysicsEngine, WheelRig, HullVolume)
- **Found by:** vehicle tests (`TestAcorazado`) and play

## Problem
- **Terrain friction (29-11)**: unset, Jolt's default 0.2 (almost ice): a rubber wheel (1.0) gripped √(1·0.2) = 0.45. Now ~0.8 → 0.9, a tyre on dry dirt.
- **Props layer (2026-09-26)**: a 100 t creature bone with motor hinges against an immovable tree made the contact and joint solvers fight until the body went NON-FINITE. Bodies may ignore props (`RigidBody::ignoreProps`); the game decides uprooting by energy.
- **Wheel hub inertia**: a 12 cm core with hundreds of kg gave ~0.5 kg·m² of spin inertia and the solver could not hold it between wheel and strut (the wheel jumped off the ground). The hub's real boxes (half-shaft, differential, knuckle) are used.
- **Hull compartments (28-11)**: a cell touching voids of DIFFERENT levels propagated the lower one through solid, so a funnel's level ran through decks, bulkheads and machinery: half a battleship "floodable through the funnel" (watertight 32 613 → 20 429 m³ when drawing deckhouses with hollow plates, `TestAcorazado`). Solid now takes the NEAREST compartment's level.

## Cause
—

## Fix
See each item.

## Where
`src/Haruka/Physics/PhysicsEngine.cpp`, `src/Haruka/Physics/Machine/WheelRig.cpp`, `src/Haruka/Physics/HullVolume.cpp`

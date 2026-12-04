# Anti-cheat thresholds were invented constants

- **Date:** 2026-09-07
- **Component:** network (rules module)
- **Found by:** review

## Problem
A `+1.0 m` in the speed budget and `-2.0 m` in the ground budget, both without provenance. A wrong threshold fails both ways: too low kicks honest players (it happened: the 5 m margin), too high lets cheaters through.

## Cause
Unmeasured constants.

## Fix
A SUM OF MEASURED TERMS: anchor (`kAnchorM`, 8.1 mm, `physics_two_instances_agree`); one fixed sub-step (`maxSpeed / kFixedHz`: 0 at 30 fps, 0.159 m at 144 fps — scales with speed); latency (already `maxSpeed·dt` with the host's measured dt). Plus one UNMEASURED term declared as debt (`kUnmeasuredM`: CharacterVirtual vs rigid body).

## Where
`src/Haruka/Network/DefaultRules.cpp`

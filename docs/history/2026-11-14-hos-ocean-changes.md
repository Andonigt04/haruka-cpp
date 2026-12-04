# HOS ocean: changes and what each fixed

- **Date:** 2026-11-14
- **Component:** physics (HosOcean, AirOnWater)
- **Found by:** `hos_spinup`, perf

## Problem
- **Wind input (2026-10-24)**: Jeffreys' theoretical shelter 0.3 put ~6× more energy into short waves than measured, and a sea started from calm blew up at g·t/U ≈ 30 (`hos_spinup`). Now Plant (1982) measured air pressure: s ≈ 0.047.
- **Tian breaking backstop (2026-10-24)**: with only the analytic signal, crests and c were unreliable in a wide short-wave sea and breaking arrived late (blew up at g·t/U ≈ 860 with 550 breaks). Tian's slope criterion S ≥ 0.95 added.
- **Costs** (perf): `pow` per evaluation was half of `linearOp` and half of a small level's sub-step (now kⁿ by products, cached per stretch); the last per-point atan2 replaced by a cos² test; each break walking the whole grid was a quarter of the step with ~1 000 breaks (now its own periodic box); gust noise computed and multiplied by 0 when amplitude is 0.

## Cause
—

## Fix
See each item.

## Where
`src/Haruka/Physics/Fluid/HosOcean.cpp`, `src/Haruka/Physics/Fluid/AirOnWater.h`

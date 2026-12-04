# Every subsystem created its own threads

- **Date:** 2026-10-10
- **Component:** core (JobSystem)
- **Found by:** review under load

## Problem
When a planet bake, prop scatter and sky bake coincided there were several times more threads than cores, and work the frame needed competed equally with writing a PNG. Also: `parallelFor` helpers mixed with real jobs inflated the game's Frame-priority wait (4-7 ms) with no urgent job waiting.

## Cause
Four pools in `Planet.cpp` of `hardware_concurrency()` threads each, another in `WorldSystemProvider`, another in `ImageWriter`, and a dozen `std::async(launch::async)` (one OS thread per call in libstdc++).

## Fix
One process-wide pool with a fixed number of threads and three priority queues (Frame, Streaming, Background) plus a main-thread continuation queue. Helper waits are tracked separately.

## Where
`src/Haruka/Core/Jobs/JobSystem.h`

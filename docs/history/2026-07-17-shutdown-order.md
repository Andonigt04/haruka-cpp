# Crashes at shutdown from teardown order

- **Date:** 2026-07-17
- **Component:** core (Application)
- **Found by:** crashes on exit

## Problem
- "pure virtual method called": `g_device` kept dangling after `_device` died, and later resource destructors (Mesh/Texture → `device()->destroy()`) called a virtual on freed memory.
- The device was destroyed in `~Application()`, AFTER `_window->shutdown()` killed the GL context: its `glDelete*` ran on a dead context.
- 2026-09-26: SIGSEGV in `densityMapAt`: the props' reseed thread reads the planet, and props shut down after `_planetarySystem.reset()`.
- 2026-11-21: SIGSEGV on exit with `HARUKA_WATER_LEVELS=1`: `LiquidSea::shutdown` hands the water back to the planet and ran after the planet was destroyed.

## Cause
Teardown order not tied to dependencies.

## Fix
`setDevice(nullptr)` first (destructors become no-ops), `_device.reset()` while the context lives, CPU↔GPU store emptied with the device alive; props and the liquid shut down BEFORE the planet.

## Where
`src/Haruka/Core/Application.cpp` (shutdown)

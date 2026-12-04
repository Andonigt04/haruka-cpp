# The vsync setting did nothing on Vulkan

- **Date:** 2026-09-23
- **Component:** core (Application), RHI
- **Found by:** frame timing with vsync OFF

## Problem
10 fps / 100 ms locked in games with vsync OFF.

## Cause
Vulkan does not obey `SDL_GL_SetSwapInterval`: the swapchain was always FIFO.

## Fix
The device (re)creates the swapchain when the desired mode changes: `vsync=true` = MAILBOX (no FIFO coupling to vblanks, which locks 50-100 ms with the GPU at ~33 ms on a 60 Hz screen), `false` = IMMEDIATE.

## Where
`src/Haruka/Core/Application.cpp`

## Measurement mode
`HARUKA_NO_VSYNC=1` forces IMMEDIATE: with FIFO the frame time is locked to 1/refresh and stops measuring the GPU (terrain cost in Vulkan read 16.61 → 16.68 ms, meaningless). Measured on a 3050 Laptop: F5 read 10 fps / 100 ms locked with VSync OFF.

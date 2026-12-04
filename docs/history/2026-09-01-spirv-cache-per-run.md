# Every start-up recompiled every shader

- **Date:** 2026-09-01
- **Component:** RHI (Vulkan, OpenGL)
- **Found by:** start-up log (~30 shaders in Vulkan)

## Problem
Each non-precompiled shader forked `glslangValidator` (6 ms per fork measured) on EVERY start; the `.spv` was deleted after use and the only cache was an in-memory map.

## Cause
No persistent cache.

## Fix
The `.spv` is kept between runs (SPIR-V is vendor-independent, so it survives GPU changes). The GL one is named `gl_` (it uses `-G`, Vulkan `-V`: same source hash, different binary).

## Where
`src/Haruka/RHI/Vulkan/VKPipeline.cpp`, `src/Haruka/RHI/OpenGL/GLDevice.cpp`

# Distant trees were white, only on Vulkan

- **Date:** 2026-08-29
- **Component:** RHI (Vulkan)
- **Found by:** capping sampling to mip 0 (`HARUKA_VK_MIP0=1`)

## Problem
Distant trees came out WHITE only on Vulkan; close up they were fine.

## Cause
`mipLevels` levels were allocated and the sampler allowed them (`maxLod = mipLevels`) but NOBODY wrote any: undefined memory. OpenGL calls `glGenerateTextureMipmap`.

## Fix
The standard blit chain generates the mips (affects props, the four terrain layers, IBL, procedural textures).

## Measurements
Mean colour of distant trees: Vulkan 123.1 121.8 129.2 (green the LOWEST channel) · Vulkan capped to mip 0 128.4 134.1 122.1 · OpenGL 125.8 130.5 118.2.

## Where
`src/Haruka/RHI/Vulkan/VKDevice.cpp`

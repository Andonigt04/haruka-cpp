# Sun and Moon invisible on Vulkan (one UBO rewritten per draw)

- **Date:** 2026-10-19
- **Component:** renderer (ScenePass, SoftbodyRenderer, VoxRenderer)
- **Found by:** the Moon showed in GL and not in Vulkan with the same frame (17-10)

## Problem
All objects (and all softbody entries) were drawn with the LAST object's data; the Sun and Moon used another object's matrix.

## Cause
One UBO rewritten before each draw: in GL `glBufferSubData` is ordered between draws, in Vulkan the buffer is MAPPED memory and the write is an immediate memcpy, while recorded draws read at execution.

## Fix
One UBO per object / per entry / per chunk.

## Where
`src/Haruka/Renderer/ScenePass.cpp`, `src/Haruka/Renderer/SoftbodyRenderer.h`, `src/Haruka/Renderer/VoxRenderer.cpp`

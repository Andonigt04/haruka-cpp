# Clouds showed through the terrain (depth blit failed)

- **Date:** 2026-08-17
- **Component:** RHI
- **Found by:** GL error log

## Problem
"The clouds show through the terrain": `GL_INVALID_OPERATION: Depth formats do not match`, the blit did not happen and the depth texture used by clouds and fluid held garbage.

## Cause
A depth blit requires IDENTICAL formats, and the backbuffer's is chosen by SDL/the driver, not the engine.

## Fix
`backbufferDepthFormat()` is queried (24 bits is usual, not guaranteed).

## Where
`src/Haruka/RHI/RHIDevice.h`

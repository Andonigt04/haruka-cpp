# The descriptor-set ring ran out

- **Date:** 2026-11-14
- **Component:** RHI (Vulkan)
- **Found by:** 2026-10-27: "anillo agotado" and a 2 s GPU frame

## Problem
The open sea (~100 dispatches per sub-step) and the GPU column solve (~11 passes per round, up to 200 rounds) went over 2048 sets in one frame.

## Cause
One NEW set per dispatch, although those programs repeat the same binding states frame after frame.

## Fix
Sets cached BY CONTENT (the real VkBuffer/VkImageView/sampler): `bind*` only updates the shadow and before each draw/dispatch a set with EXACTLY that state is looked up. Cached sets are never rewritten; a destroyed resource evicts its sets after the frames in flight; pool full → evict unused, else the ring.

## Where
`src/Haruka/RHI/Vulkan/VKContext.h`

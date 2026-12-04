# Vulkan waited for the GPU every frame

- **Date:** 2026-10-10
- **Component:** RHI (Vulkan)
- **Found by:** frame timing 2026-09-26

## Problem
The frame cost CPU + GPU (~7 + ~18 ms measured): the CPU did not start frame N+1 until the GPU finished N.

## Cause
`vkDeviceWaitIdle` at the end of EVERY frame.

## Fix
Two frames in flight (per-frame command buffer, semaphores, fence, query pool; per-frame descriptor ring slice; versioned buffers; deferred destroy; a full memory barrier at frame start). `HARUKA_VK_FRAMES=1` restores the old model for comparison.

## Where
`src/Haruka/RHI/Vulkan/VKDevice.h`, `src/Haruka/RHI/Vulkan/VKDevice.cpp`

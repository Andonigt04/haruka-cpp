# "Ghost frame" in the composite on Vulkan

- **Date:** 2026-09-21
- **Component:** renderer (PostPass)
- **Found by:** pixels the quad did not cover

## Problem
Pixels not exactly covered by the fullscreen quad showed a frame from 2-3 swaps ago.

## Cause
The composite used `clearColor=false` (correct in GL); in Vulkan, since passes have a `loadOp LOAD` variant, not clearing KEEPS that swapchain image's old contents.

## Fix
Clear anyway (free: the quad overwrites it).

## Where
`src/Haruka/Renderer/PostPass.cpp`

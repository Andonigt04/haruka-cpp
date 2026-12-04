# HARUKA_BACKEND crashed at start-up

- **Date:** 2026-08-17
- **Component:** core (Application)
- **Found by:** setting Vulkan + `HARUKA_BACKEND=opengl`

## Problem
SIGSEGV at start-up.

## Cause
The override was applied only to the device, after the window: window from one backend, device from the other, no context, `RHI::device()` null, first `createBuffer` segfaulted.

## Fix
Applied BEFORE creating the window (the window flag comes from `useVulkan`).

## Where
`src/Haruka/Core/Application.cpp`

# Vulkan screenshots were not the scene

- **Date:** 2026-08-29
- **Component:** core (Application), RHI
- **Found by:** comparing two runs with the time of day frozen (`HARUKA_DAY_ANGLE`)

## Problem
Vulkan returned the SAME image whatever the scene showed — even with the terrain off.

## Cause
`readPixels` copies the last PRESENTED swapchain image; the capture ran before present. GL must read BEFORE the swap (its back buffer is undefined after), Vulkan AFTER — the RHI bench already documented it.

## Fix
The capture runs after present.

## Measurements
opengl a=1.1 → a=4.2: change 355.8; vulkan: change 0.0.

## Where
`src/Haruka/Core/Application.cpp`

## Size and flip (same code path)
- With a 1920×1080 window the Vulkan swapchain was 1280×720: rows of 1280 copied into a buffer read as 1920 — the capture came out repeated horizontally and squashed vertically. The size now comes from the real framebuffer.
- The row flip is OpenGL-only (origin bottom-left); flipping always turned Vulkan captures upside down — hidden while the world rendered black.

## Vulkan readPixels: three faults (black capture)
The capture was absolute black (0,0,0,0) even with a perfect render:
1. `image(0)` was hardwired; with 3 swapchain images the one in use is rarely 0.
2. `oldLayout = UNDEFINED` explicitly allows the driver to DISCARD the contents — the barrier threw the frame away right before copying.
3. It read the image of the frame IN PROGRESS, whose command buffer was still open.
Now it copies the last PRESENTED image (in `PRESENT_SRC_KHR`), one frame behind.

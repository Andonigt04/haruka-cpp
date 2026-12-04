# Per-instance data was 96 bytes

- **Date:** 2026-10-16
- **Component:** renderer (GPUInstancing)
- **Found by:** memory with 300 000 props

## Problem
29 MB of RAM (plus per-frame upload) for 300 000 props, and an `inverse()` per vertex for the normal.

## Cause
A mat4 + vec4 + vec3 + float per instance (96 B), half redundant: a prop/piece transform is translation · rotation · scale (10 numbers, no shear).

## Fix
40 B: position and scale float32 (pieces must fit to the millimetre; half would show gaps), quaternion snorm16, colour RGBA8, broken-parts mask in former padding. Normal = `R · (n / s)`. Host-visible arena reserved once (`setHardCap`): each `vkAllocateMemory` host-visible cost ~110 ms on the hybrid laptop, once per world reseed.

## Measurements
29 MB → 12 MB at 300 000 props.

## Where
`src/Haruka/Renderer/GPUInstancing.h`

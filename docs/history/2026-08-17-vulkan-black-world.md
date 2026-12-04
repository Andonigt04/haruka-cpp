# The world rendered black on Vulkan (GL semantics assumed)

- **Date:** 2026-08-17
- **Component:** RHI (Vulkan)
- **Found by:** RenderDoc captures: each draw fine, the composite black

## Problem
Two causes with the same symptom (black scene while the terrain still showed):
1. **loadOp**: in GL, `beginRenderPass` with `clearColor=false` means "just bind the FBO". In Vulkan the loadOp is baked into the render pass; with a single CLEAR variant every `begin` erased the screen, and the engine opens the pass several times per frame (sky → scene → props…). RenderDoc showed each draw fine because it replays them in isolation.
2. **Sticky bindings**: GL bindings persist; a Vulkan descriptor set is a FULL table. Each batch of binds took a NEW set from the ring with undefined contents. Measured in a capture: binding 0 was sometimes `SimplePlanetUBO` (176 B) and sometimes `PerFrameData` (240 B), so scene draws read the planet's UBO as their own (garbage `view`/`projection`).

## Cause
The engine was written with OpenGL semantics.

## Fix
Four loadOp variants (colour and depth independent: the sky mask clears depth and keeps colour). A shadow of ALL bound state, written whole into each new set — the sticky semantics the engine expects.

## Where
`src/Haruka/RHI/Vulkan/VKContext.cpp`, `src/Haruka/RHI/Vulkan/VKContext.h`

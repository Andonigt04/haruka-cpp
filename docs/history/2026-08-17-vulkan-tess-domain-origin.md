# Terrain in the sky (tessellation origin)

- **Date:** 2026-08-17
- **Component:** RHI (Vulkan)
- **Found by:** `HARUKA_NO_TESS=1` made everything correct

## Problem
Only the tessellated terrain appeared where it should not ("terreno en el cielo"); normal geometry was perfect.

## Cause
OpenGL's tessellation domain origin is LOWER_LEFT, Vulkan's UPPER_LEFT: `gl_TessCoord.y` arrived inverted and each patch was mirrored in v.

## Fix
`VkPipelineTessellationDomainOriginStateCreateInfo` (core since 1.1) keeps the GL convention without touching a shader.

## Where
`src/Haruka/RHI/Vulkan/VKPipeline.cpp`

# Props burnt to white in the editor

- **Date:** 2026-09-21
- **Component:** core (render)
- **Found by:** comparing editor vs game (looked like a Vulkan bug)

## Problem
Props clipped to pure white ("props quemados").

## Cause
`prop_inst.frag` tonemaps only if `enableHDR`, which requires `_hdr`; `_hdr` was created only in `onResize`, and the editor viewport draws to its own target without going through it.

## Fix
`_hdr` is created at frame time if missing (idempotent).

## Where
`src/Haruka/Core/ApplicationRender.cpp`

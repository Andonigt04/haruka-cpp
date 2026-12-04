# Spells were heard but not seen

- **Date:** 2026-10-10
- **Component:** core (render)
- **Found by:** game hook draws invisible

## Problem
Projectiles and particles drawn in the game hook were projected off-screen, in GL and Vulkan, without an error. Spells sounded and were not seen.

## Cause
Earlier passes (planet, grass) leave THEIR UBO in slot 0, and the hook's shaders read `view`/`projection` from `binding = 0` without binding anything.

## Fix
Slot 0 is re-bound with the frame UBO before the hook.

## Where
`src/Haruka/Core/ApplicationRender.cpp`

# Scenes without a planet rendered black

- **Date:** 2026-08-02
- **Component:** core (render)
- **Found by:** editor scene with primitives and a light

## Problem
Black viewport from the second frame on in a scene without a planet (typical editor scene).

## Cause
The frame clear lived in the sky pass, which only runs with an active planet and a compiled sky PSO. With reversed-Z (test GREATER) the depth buffer kept the previous frame and nothing at the same depth passed.

## Fix
Unconditional clear in ONE place; the sky reopens the pass without clearing.

## Where
`src/Haruka/Core/ApplicationRender.cpp`

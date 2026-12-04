# Depth precision at planetary scale

- **Date:** 2026-07-17
- **Component:** core (Camera)
- **Found by:** z-fighting sea/ground

## Problem
With `glm::perspective(fov, aspect, 0.1, 3e11)` ALL terrain fell between 0.99996 and 1.0 (measured): z-fighting between sea and ground, and water could not be depth-occluded (the coast was cut by re-evaluating terrain noise per pixel).

## Cause
Standard projection with a huge far plane.

## Fix
Reversed-Z with infinite far: near → 1, infinity → 0; glClipControl(ZERO_TO_ONE), D32F, clear to 0, GREATER/GEQUAL.

## Where
`src/Haruka/Core/Camera.cpp`

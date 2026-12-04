# Craters never cut the ground

- **Date:** 2026-10-10
- **Component:** renderer (VoxRenderer)
- **Found by:** measurement after digging r=7

## Problem
0 open texels after digging a crater: from outside the hole was not visible (from inside yes, the ground seen from behind). Also the cut window moved with the camera up to 40 m before snapping back (the hole slid as you walked), and an island of 20 chunks took 7 s to appear ("3 chunks per frame"; a player falling on it went through).

## Cause
A per-chunk (128 m) cache of the cut copied one texel's value to all; the window matrix frozen at rebuild; a count-based mesh budget.

## Fix
Only texels over columns with holes are evaluated, each its own; the matrix is rebuilt every frame (only translation changes); time-based budget.

## Where
`src/Haruka/Renderer/VoxRenderer.cpp`, `src/Haruka/Renderer/VoxRenderer.h`

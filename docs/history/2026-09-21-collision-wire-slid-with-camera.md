# The collision wireframe invented the disparity it measured

- **Date:** 2026-09-21
- **Component:** renderer (CollisionWire)
- **Found by:** walking with the wireframe on

## Problem
The green sheet walked with you and slid over the terrain up to 48 m, cutting the ground diagonally — the instrument invented exactly the disparity it was meant to measure. The self-test could not see it (it audits world coordinates, which were fine). Also, when tree colliders became cones (`propCones`), the wire — reading only boxes — stopped showing trees.

## Cause
The buffer, rebuilt every 48 m of drift, was relative to the CAMERA at build time and drawn with a matrix without translation.

## Fix
Vertices relative to the mesh CENTRE (stable between rebuilds); anchor→eye translation per frame in the matrix, subtraction in double. Cones drawn separately with their real outline.

## Where
`src/Haruka/Renderer/CollisionWire.cpp`

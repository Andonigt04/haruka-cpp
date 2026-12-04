# Remote players never appeared in the game

- **Date:** 2026-09-21
- **Component:** network (EntitySync)
- **Found by:** probe at the spawn point: client received 2 entities, screen empty

## Problem
You connect, the client RECEIVES the others, and nobody is on screen — no error, no log. Worse: the bounded `pollEntities` queue (4096) was never drained, so incoming world was dropped silently once full.

Also: the definition was outside the `HARUKA_NETWORK` guard (only the body was `#ifdef`'d), so the engine stopped compiling WITHOUT networking ("no declaration matches"); unnoticed because only the editor builds without it.

## Cause
The sync lived inside `renderFrame()`, the EDITOR path; the game loop calls `renderFrameContent()`.

## Fix
A function called by BOTH paths: the game loop before drawing (it is simulation) and `renderFrame()`. Definition inside the guard like its declaration.

## Where
`src/Haruka/Network/EntitySync.cpp`

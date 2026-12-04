# Remote entities moved in jumps

- **Date:** 2026-09-24
- **Component:** network (EntitySync)
- **Found by:** playing against a remote server

## Problem
Remote players moved "a tirones" (jerky).

## Cause
Each snapshot (~10 Hz) set `existing->position = where` directly.

## Fix
Snapshots go to a history; `interpolateAll` sets the position PER FRAME with a fixed delay (`kInterpDelayS`).

## Where
`src/Haruka/Network/EntitySync.cpp`

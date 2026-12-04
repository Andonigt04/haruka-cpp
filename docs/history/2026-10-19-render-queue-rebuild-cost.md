# The render queue was rebuilt and reclassified every time

- **Date:** 2026-10-19
- **Component:** core (SceneRenderPolicy)
- **Found by:** profiler (a city scene)

## Problem
With debris appearing and expiring, the queue was rebuilt constantly; tens of thousands of string comparisons/allocations per rebuild, and per object per frame a JSON property lookup by string key (visible in the profile).

## Cause
Full reclassification on every object-count change; lowercase copies per comparison; `properties` queried per object per frame.

## Fix
Incremental: only NEW objects are classified, identified by UID (a freed address is reused); comparisons without allocation; the instanced-pass decision made once at queue build.

## Where
`src/Haruka/Core/Scene/SceneRenderPolicy.cpp/.h`

# It rained with a clear sky

- **Date:** 2026-09-21
- **Component:** renderer (SkyPass), weather
- **Found by:** visual

## Problem
Rain with a clear sky; clouds, foliage and rain each blew a different way.

## Cause
Rain came from `0.5+0.5·sin(t·0.05)` here while `sky.frag` computed its clouds from `fbm(t·0.008)`; clouds drifted by a hardcoded constant (0.012, 0.006) and foliage by its own clock.

## Fix
Everything reads the same `WeatherSample` (coverage, precipitation, wind in the observer's tangent plane).

## Where
`src/Haruka/Renderer/SkyPass.cpp`

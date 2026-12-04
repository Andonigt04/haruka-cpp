# Terrain textures were halved before upload

- **Date:** 2026-08-17
- **Component:** settings (texture quality)
- **Found by:** close-up pixelation of the ground

## Problem
The ground looked pixelated up close.

## Cause
Default Low = 2048 while the terrain PNGs are 4096: half the resolution was thrown away before upload.

## Fix
Default Medium = 4096 = native asset size (rescaling never goes UP, so High/Ultra give nothing more with these assets). It fits because layer dedup cut the array from 9 to 4 layers (`grass_albedo` was loaded FOUR times).

## Measurements
4096 with mipmaps: ~358 MB per array, ~716 MB albedo + normal; with the old 9 layers it would have been 1.6 GB.

## Where
`src/Haruka/Settings/GameSettings.h`

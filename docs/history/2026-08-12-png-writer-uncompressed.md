# The PNG writer stored the planet bake uncompressed

- **Date:** 2026-08-12
- **Component:** IO (ImageWriter)
- **Found by:** disk usage of the bake cache, then start-up time

## Problem
A biome bake of 703 MB and a 16-bit height bake of 351 MB, ratio exactly 1.00× — PNG outside, raw pixels inside; 3.7 GB of cache. Re-read on every start: hundreds of MB of I/O per launch.

Second round: with compression on, the height bake measured "sampling 2475 ms (16 threads) · save PNG 8704 ms": 78% of a stage that BLOCKS the main thread went to writing (frozen window).

## Cause
The writer was born for screenshots ("uncompressed zlib stored blocks … not size-optimised") and was reused for the bake cache.

## Fix
Real DEFLATE (fixed Huffman + LZ77), no dependencies (stb_image_write cannot write 16-bit PNG, which the height bake needs: 8 bits would quantise elevation to 78 m). Filtering and DEFLATE split across cores (independent blocks, no LZ77 reference crosses a chunk). Fixed Huffman instead of dynamic: dynamic would give 5-15% more but is where most bugs of a hand-written compressor live. A stored-block fallback keeps incompressible data at ~1.00× (fixed Huffman grows noise ~6%: 162 708 → 171 804 B).

## Measurements
biome 18750×9375 RGBA 703.2 MB → 5.71 MB (123×); height 18750×9375 16-bit 351.6 MB → 60.13 MB (5.8×); macro 2048×1024 RGBA 8.4 MB → 0.30 MB (28×). Write time 8704 ms → 2156 ms, file +509 bytes over 64 MB.

## Guarded by
`tests/IO/TestImageWriter.cpp` (round trip against stb_image's inflate)

## Where
`src/Haruka/IO/ImageWriter.cpp`, `src/Haruka/IO/ImageWriter.h`

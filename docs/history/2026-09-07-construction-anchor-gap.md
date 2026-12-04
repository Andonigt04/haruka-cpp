# A 30 cm anchor gap welded pieces that only pass close

- **Date:** 2026-09-07
- **Component:** game (Construction)
- **Found by:** building track/undercarriage mechanisms

## Problem
On a tank undercarriage the return roller ended up fixed to the road wheel and the whole track went rigid when non-adjacent links crossed.

## Cause
`kAnchorGap` (0.30 m) is a hand-building aid, applied also to prefabs and small pieces, where it invents unions.

## Fix
Per-assembly anchor gap: prefabs declare exact poses and can use a small gap.

## Measurements
On shipped data: barco.json 0.30 → 6707 edges · 1 component | 0.02 → 3863 edges · 1 component; tanque.json 0.30 → 161 edges · 1 component | 0.05 → 133 · 3 components. The boat got 2844 unions that held nothing; the tank depended on the slack only through its own bug (suspension grabbing the hull through 15 cm of air).

## Where
`src/Haruka/Game/Construction/Construction.h`

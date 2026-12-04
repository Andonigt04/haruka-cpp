# Two incompatible element numberings

- **Date:** 2026-08-17
- **Component:** game (Inventory)
- **Found by:** review

## Problem
A gem could "match" the wrong element silently. Also four item fields (`sizeMax`, `bulk`, `variants`, `proc`) were parsed and stored but read by NOBODY, and quality was an integer 0..4 (everything in the same bucket was literally the same item).

## Cause
Affinity was an integer in `stats` with two numberings (materials.json: fire, wind, earth, water, void; elements.json: fire, water, ice, wind, land…).

## Fix
Affinity by NAME (elements.json key); the dead fields replaced by `shape`/`size`/`material`; continuous quality (1..10000) with a pluggable stack policy.

## Where
`src/Haruka/Game/Inventory/Inventory.h`

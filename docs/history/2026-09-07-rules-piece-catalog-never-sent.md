# The rules module validated placements against an empty piece catalog

- **Date:** 2026-09-07
- **Component:** network (rules module)
- **Found by:** cluster test: validation requested, object never appeared

## Problem
Every placement was rejected: the cluster asked for validation and the object never appeared.

## Cause
`validatePlace` needs each piece's size; the ABI has `setPieceCatalog` but no DGS node ever calls it.

## Fix
The catalog is DEPLOYMENT data: exported from the game once, shipped with the server, read from disk by the module ("HKPC" binary format). Not sent by the client — whoever declares the catalog could declare a 1 cm table (same hole as client-declared `stats.speed`).

## Where
`src/Haruka/Network/DefaultRules.cpp`

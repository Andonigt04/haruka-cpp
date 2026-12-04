# Three send functions produced stats/position bugs

- **Date:** 2026-09-07
- **Component:** core (ApplicationNetwork)
- **Found by:** review

## Problem
Blank `Stats` erased the declared speed, and a zero position teleported the player to their chunk's origin every time they declared their health.

## Cause
`sendPlayerStats`, `sendPlayerInventory` and the transform each built the same `EntityTransfer` with a different field filled; the client had to remember what the others had said.

## Fix
One door, `sendPlayerState`: the speed is set by the zone (`client_claims_e2e`), and health/damage/inventory are GAME data travelling in the opaque payload.

## Where
`src/Haruka/Core/ApplicationNetwork.cpp`

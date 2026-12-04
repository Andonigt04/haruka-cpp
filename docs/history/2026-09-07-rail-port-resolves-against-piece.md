# Track rollers bound to a random link

- **Date:** 2026-09-07
- **Component:** game (Ports)
- **Found by:** building a caterpillar track

## Problem
The link-ROLLER union found one of the link's two hinges and tied the roller to an arbitrary link.

## Cause
A rail resolves against a PIECE, not a port: `railPortFor` (vehicle_spawn.cpp) picks the rail port nearest the neighbour's CENTRE, fine with one mechanism per piece.

## Fix
Pairing is DECLARED where needed (`matchKind`); a port without it behaves as before. The obvious rule "the port must fall inside the other piece" was measured on the boat and does NOT hold: the gate hinge falls 0.025–0.187 m OUTSIDE all pieces it joins, the gangway 0.015–0.293 m.

## Where
`src/Haruka/Game/Ports/Port.h`

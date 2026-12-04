# Sound could not find the open door

- **Date:** 2026-11-29
- **Component:** core (Propagation)
- **Found by:** `propagation_room_geometry`

## Problem
- Depending on the order pieces were placed, the jamb corners could be dropped and sound "did not find" the open door.
- Through a door in the middle of a wall, sound was heard "sideways" through the stone.

## Cause
- Nodes were cut at 40 in the ORDER of the physics list, not by distance.
- Only the 8 corners, pushed out DIAGONALLY: on a thin wall the diagonal barely leaves the plane (2.5 cm on a 20 cm wall → inside the wall's own margin), and there was no node at the height of an opening (corners are up in the ceiling and down in the ground).

## Fix
Nearest obstacles by distance to the segment; nodes at the 8 corners AND the midpoints of the 12 edges, pushed out 0.3 m PER AXIS (a door is gone around by the vertical edges of its jambs).

## Guarded by
`propagation_room_geometry`, `propagation_cost`

## Where
`src/Haruka/Core/Propagation.cpp`

## Doors
Only PLACED obstacles counted, so a door — transient because it moves — blocked nothing. Transient obstacles (doors, spell walls) count too.

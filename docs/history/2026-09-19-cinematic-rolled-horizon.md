# Cinematic shots came out rolled

- **Date:** 2026-09-19
- **Component:** cinematics
- **Found by:** captures with a relative `.cine`

## Problem
The horizon crossed the frame diagonally in every capture made with a relative `.cine`; with the "planet" anchor, one of three captures with the same `.cine` was rolled 50°.

## Cause
"Up" was the global +Y, which on a planet is tilted by the whole latitude (~60° at 31 N); and the game camera may not be levelled yet a few seconds in.

## Fix
"Up" is the game camera's vertical at start, or the PLANET's vertical at the start point when the game set the "planet" anchor.

## Where
`src/Haruka/Cinematics/CinematicSequencer.cpp`

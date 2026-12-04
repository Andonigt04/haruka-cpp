# Wind (even tornadoes) did not move the player

- **Date:** 2026-09-13
- **Component:** game (Character)
- **Found by:** `wind_pushes_character` (prints drift at four wind speeds)

## Problem
A 126 km/h wind did not move the player a centimetre; a tornado with a perfectly measured 100 m/s field did not either.

## Cause
1) Nobody queried the wind field from the character. 2) `kGripAccel` was 8.0 (μ = 0.8, a sole gripping): drag at 35 m/s is 0.00525·35² = 6.4 m/s², below 8. The model was wrong, not the number: wind does not make a person SLIDE, it makes them LOSE FOOTING.

## Fix
The game plugs a wind function (`PlanetarySystem::windAt`, background + nearby tornadoes) into the character. Effective threshold 4.5 m/s²: at 25 m/s (90 km/h) you stand with effort, at 35 you start being dragged.

## Guarded by
`wind_pushes_character`

## Where
`src/Haruka/Game/Character.cpp`, `src/Haruka/Game/Character.h`

# Sky, light and clouds from physics instead of hand-picked values

- **Date:** 2026-10-19
- **Component:** world (Atmosphere, SkyEphemeris, SkyRadiometry, CloudColumn)
- **Found by:** Andoni (17-10, 18-10)

## Problem
- "The atmosphere colours are hardcoded, not atmosphere" / "make the light real with radiation, not post-added": the sky was four colours (`sky_palette.glsl`) and a fixed sunset orange; the Sun's light was a scene object's `color` (1, 0.95, 0.85) set by hand, the Moon a "stylised" 0.22, and night an ambient floor raised by eye.
- "Make the Sun still and the planet and moon move": `WorldSystem` turned the SUN around the planet on an arbitrary tilted axis, and the Moon orbited without rising and setting daily. The first version followed the mirrored map and the sunrise came out in the WEST in game (capture 17-10, heading 145).
- "Always clouds, or almost always?" (18-10): fair-weather cloud was calibrated at 0.73 against Earth's 0.67, which is coverage of ALL cloud types; half went to cumulus and half to mid vapour, so the sky was nearly always overcast. Fair-weather cumulus covers 0.1-0.3: now 0.10 at the world's mean humidity (0.286), 0.32 in jungle; fronts add the rest.

## Cause
Hand-chosen values instead of physical quantities.

## Fix
Rayleigh + Mie + ozone single scattering (`Atmosphere.h`, twin of `lib/atmosphere.glsl`); Sun as a 5772 K black body with `E = L/(4π d²)`, Moon as a lambertian sphere of albedo 0.12, stars by magnitude, and a camera EXPOSURE; inertial frame with the Sun fixed and the planet orbiting/rotating, computed and then transformed into the (non-rotating) planet frame.

## Where
`src/Haruka/World/Planet/Atmosphere.h`, `src/Haruka/World/Planet/SkyEphemeris.h`, `src/Haruka/World/Planet/SkyRadiometry.h`, `src/Haruka/World/CloudColumn.h`

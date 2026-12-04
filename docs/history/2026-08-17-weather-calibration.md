# Weather: cloud cover, wind and storm pace calibration

- **Date:** 2026-08-17
- **Component:** world (WeatherSystem)
- **Found by:** coverage probes, `weather_*` / `cloud_shape` / `sky_bake` tests, Andoni's reports

## Problem
- **Background cover `0.12·H`** left the planet clear: with H 0.65 → 0.078; over 24 000 samples the median was 0.111 and 60% below 0.20 (Earth ~0.67). Neither cloud system drew anything (cumulus threshold 0.54, cirrus 0.68 vs a field max of 0.836).
- **Calibrated at the wrong humidity**: `cloud_shape` samples at a hand-written H = 0.65; the real planet prints `humedad [0.059, 0.882] media 0.286` — 2.3× less. `0.06 + 0.30·H` gave 0.146 at the mean ("motas" from orbit).
- **Linear fit to 0.67 at the mean** needs b ≈ 2.07: the humid half saturates (permanent overcast). **Square root**: 0.19 / 0.42 / 0.73 at H 0.059 / 0.286 / 0.882, but `0.78·sqrt(0.15) = 0.302` left NO clear place at any hour (`weather_fronts`, 24 failures). Final: linear without a constant floor (H 0.15 → 0.128, 0.882 → 0.75), slope 2.8× the old 0.30; fronts widened to lift the mean.
- **Mean weighted per texel** on an equirect grid overweights the poles: area-weighted cover was 0.732, not the 0.641 read. With 0.85 → 0.732 and 0.63 → 0.614 (0.536 cover per unit of coefficient); 0.73 for Earth's 0.67.
- **Cloud body** was 260 + 900·cover: with the shader's height remap, even the strongest cumulus stayed 620 m tall vs ~1400 m wide. Horizontal scale 0.00035 (2857 m) with that body made fair-weather cumulus 3-6× wider than tall: "a sheet" (`cloud_shape` pins the ratio).
- **Sea always overcast and raining**: humidity over water ~1.0 (`media 0.637 · max 1.000` counting the sea) vs 0.286 on land. Sky humidity over water compressed to [0.28, 0.42]; [0.40, 0.60] tried first: mean 0.644 but 0.0% clear and rain on 32% of the sea (`sky_bake`).
- **General circulation** was `−5.5·sin(2.6·lat)·cos(lat)` (`weather_wind_climate`): ODD in latitude (southern trades blew from the WEST) and `2.6·lat` reaches 180° only at 69° (no westerlies). Mean wind 3.4 m/s (Earth ~7) and a flat sea.
- **Front pace (until 04-11)** was a game pace: one revolution in 1 800 s = 22 km/s; wind > 10 m/s lasted 60 s median, 4 min max at a point (seed 0, 4 h, 2 000 points). A sea needs HOURS of wind (g·t/U ~ 2·10⁴ at 10 m/s = 5.7 h). "Climate at physical pace". Then with eternal fronts on fixed great circles, over 120 days 14% of the planet NEVER had > 10 m/s wind and the longest storm-free run was 33 days median (Earth: one every 3-7 days) → fronts are born and die.
- **Synoptic eddies (14-11)**: the 30° belt was a dead calm (0.8-1.1 m/s for days on the 31° N coast) and the sea flat ("no waves nor swell").

## Cause
—

## Fix
See each item.

## Where
`src/Haruka/World/WeatherSystem.cpp`, `src/Haruka/World/WeatherSystem.h`

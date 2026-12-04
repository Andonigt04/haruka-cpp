# Cloud pass: empty sky, jumps, jerks and no clouds from orbit

- **Date:** 2026-09-21
- **Component:** renderer (CloudPass)
- **Found by:** reports "no hay nubes", "van a tirones", "nubes antiguas", clouds missing at 249 km

## Problem
- **Empty sky for the whole game**: the humidity bake was a `static` done once without validation; the pass runs from the first frame, and if it ran before the planet's climate field was baked the field came out ZERO and was cached FOREVER (coverage 0, threshold 0.58, empty sky) while the log said "SE DIBUJA".
- **Sky froze then jumped (sometimes backwards)**: the bake cadence was 2 s of REAL time; with `WORLD_TIME_SCALE=120` the world advanced 240 s between bakes (13% of a front revolution), and a third of fronts rotate backwards by design.
- **One slab for the whole planet**: only COVERAGE was baked per direction; base/top/rain came from the point under the camera. Baking it all per direction cost 134 ms at 256×128 — eight frames stalled every two world-seconds on the render thread.
- **Storm 300 km away not drawn**: the early-out used the coverage at the camera, not the planet's maximum.
- **"Old clouds" behind the new ones** (18-10): with mesh cumulus active, the march still painted high vapour.
- **Jerky clouds**: drift was `wind(now) × simT`; the wind changes every frame (gusts, and it is read at the camera), so 0.1 m/s moved the field hundreds of km at once.
- **No clouds from orbit**: a fade `1 - smoothstep(0, radius*0.02, altitude)` is ZERO above 127 km on Earth; reported at 249 km. Its premise ("nothing to cross in orbit, the backdrop handles it") was false both ways: clouds are SEEN from outside, and `sky.frag` paints space there.
- **Translucent clouds**: extinction started at 0.004 (the sky showed through). Then density was `max(field − threshold, 0)` ≈ 0.05-0.21, an accidental scale factor; with `harukaCloudStrength` normalised to [0,1] the coefficient went 0.014 → 0.008 (a 1060 m cumulus is opaque, alpha 0.96 at zenith).

## Cause
See each item.

## Fix
Member (not `static`) and a degenerate bake (mean ~0) is not cached; cadence in WORLD time with a real-time floor; full sky per direction baked on a thread; early-out by planet maximum; march off with mesh cumulus (`HARUKA_CLOUD_MODES` re-enables); drift is the INTEGRAL of wind accumulated in double; the orbit fade removed (the pass already handled viewing from above the layer).

## Measurements
Bench `nubes.pase_64pasos_ms_1080p`: 567.8 ms equivalent vs 302.9 approved after the physical light of 19-09 → `HARUKA_CLOUD_STEPS` A/B switch.

## Where
`src/Haruka/Renderer/CloudPass.cpp`

# Coast "half-circles / rounded rectangles" come from the data, not the render (05-12)

**Seen:** semicircles / rectangles with rounded corners at the coast (31.08, 126.10) and on the hills.
The fixed-lattice facet (2026-12-05-terrain-facet-fixed-lattice.md) did NOT remove them.

**Cause, two layers (measured on the real maps, scratchpad scripts `bake/costa.py`, `bake/nueva.py`):**
1. `TerrestrialPlanet::baseHeight` clamped the height to >= +8 m where the zone map says land and
   <= -8 m where it says sea. `sampleZone` is bilinear colour + nearest material on a ~5 km/texel map:
   the land/sea border is the iso-line of a bilinear binary image = a pixel staircase with
   semicircular corners, baked into the relief.
2. The elevation map itself (`Survival/assets/textures/earth_elev_8192.png`, from
   `Survival/tools/gen_maps.py`) was generated FROM the painted zone mask: mask upscaled with NEAREST
   (staircase coast), distance to the coast by iterative dilation (square iso-lines -> rounded
   rectangles inland, `cont = 700·inland^0.85`), land floored at 6 m and sea starting at -180 m
   (a 6 m plateau next to a -160..-400 m cliff).

**Fix, engine part (done):** `baseHeight` returns the elevation map (or geology) — the height map
always decides the shape; zones only set materials. Height bake key `planet-height-v3`, without zone
or materials (the old cache is no longer used). `TerrainMaterial::submerged` doc updated.

**Fix, data part (done):** `Survival/tools/gen_maps.py` rewritten (output folder as argument; the old
hard-coded `Documents/Github` path did not exist): smooth coast = blurred mask (sigma 3 px) + fine fBm,
coastal coordinates from blurs of the NEW coast (not the old mask, which started the sea at -300 m at
the shore), elevation continuous with slope at the coast (no 0-3 m flat band: it scalloped the
bilinear zero line), shelf to ~-130 m then slope; zones derived from the new elevation (beach < 30 m,
shelf > -200 m). Regenerated `earth_elev_8192.png` + `earth_zones_8192.png` (git-tracked; old ones
recoverable). Stats (area-weighted): sea 60.4 % (same), shelf 0 -> 1.1 %, abyssal 53.3 -> 54.5 %,
land > 1000 m 25.9 -> 29.2 %, beach 0.31 -> 0.11 %. Comparison image (80 and 600 km at the spot):
scratchpad `bake/costa_viejo_nuevo.png`. First game start re-bakes the height (key changed).
`earth_elev_4096.png` is not produced by this script and not used by `main.scene`.

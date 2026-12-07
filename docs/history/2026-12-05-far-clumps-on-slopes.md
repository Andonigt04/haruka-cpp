# Far clumps standing upright on slopes: half-circles and steps at the coast (05-12)

**Seen:** at the coast, many half-circle shapes on the hill slopes, in rows that read as stairs.
Not in the map texture. Turning the game's own resource scatter off (`SURVIVAL_RESOURCES=0`) left the
image identical: it is the engine's prop scatter.

**Cause:** past ~40 m cells (`kClumpMinCellM`, `PropScatter.h`) each rock/tree/house cell becomes ONE
flat mass 40-120 m wide (`ClumpMesh.h`: scree, forest, village). It was placed at the cell centre's
height and turned only to the planet's vertical (`glm::rotation(+Y, dir)` in `propInstance`). On a
slope θ the uphill half of the disc is buried and the downhill half floats r·tan θ (±8 m for a 60 m
mass on 15°). What shows is half a disc — the half-circle — one per grid cell, so a covered slope
reads as steps. Worst at the coast because that is where the big rocky slopes are.

**Fix:** the clump carries the GROUND normal, measured at its own scale (two more `heightAt` reads,
half the mass width away: `sphereGroundNormalAt`). `ScatteredProp::up` → `InstancedObject::up`;
render (`propInstance`) and colliders (`propInstanceBasis` / `propWorldColliders`) use it when set.
Loose props keep the vertical (up = 0), so trees do not tilt.

**Trade-off:** inside a clump, trees and houses lean with the slope (up to its angle). Doing it without
the lean needs a shear per instance, i.e. a new instance format for every instanced pass.

**Cost:** 2 field reads per coarse cell; `ScatteredProp` and `InstancedObject` grow 12 B each.

**Test:** `prop_clump_slope` (TestPropLOD): synthetic 15° slope, real scatter, rim gap / radius with
the stored normal vs the vertical (the counter-check).

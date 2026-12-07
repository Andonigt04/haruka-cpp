# The hull inside the liquid: the water sees the ship and the ship feels the water's pressure (05-12)

**Seen:** the lancha at 42 kn left NO wake, no bow wave (in-game autotest, 05-12 22:34). Cause in code:
`LiquidSea::forces` skipped every body with `hullPanels` (28-11: as a bounding sphere it dug a crater for
itself), so the liquid never felt a ship; the ship floated by segments against the read surface and was
braked by an impact-pressure model `½·ρ·Cp·(v·n)²`. Two truths for the same water.

**Decided with the user: all at once** — the liquid resolves the hull and the hull's force is the liquid's pressure.

## What changed
1. **Force = −p·n·A over the skin** (`PhysicsEngine::hullWaterForce`, new `IWorldProvider::waterPressureAt`, batch).
   When the liquid that has the body resolves it, buoyancy, bow wave, wave resistance and lift all come from the
   pressure; the segment buoyancy and the Cp impact term are not used. ITTC friction stays (the boundary layer is
   sub-grid). Without it (not resolved, DGS, tests without liquid): the old path against the surface height — what
   the liquid knows at its scale (a closure for unresolved scales, not a second water). `RigidBody::waterByPressure`.
2. **Skin fixes found by the tests** (`HullVolume`): a face COVERED by another piece is not skin (the walls' bottom
   faces on the bottom plate were skin: +6 % buoyancy, `hull_pressure_draft`); the inside faces of a compartment
   that floods carry its entry level (`HullPanel::spillY`) and are skin only when the outside water is above it
   (an open barge that sank kept the whole bottom's lift with nothing pushing down inside: `hull_pressure_swamps`).
3. **Generic moving solid "hull" in the APIC** (`ApicFluid::HullSolid`, `apic_fluid.comp` `solidAt/solidVelAt/
   hullPushOut`): a 2.5D map in the body frame (per column: bottom, top, distance + direction to the plan edge) with
   rigid motion v + ω×r, in the same solids buffer as the spheres (binding 13: no new SSBO, GL is at 16).
   Map builder and pressure sampler shared by game and tests: `Physics/Fluid/HullSolid.{h,cpp}`.
4. **Under a lid the height is the pressure head** (`P_ETA`): a column capped by a moving solid has no free surface;
   its height = first water cell under the solid + p/(ρg). Without it the level loop saw the keel as a hole and
   filled it (+0.33 m around a 12×6 m hull, `LiquidLevelsHull`). (First try read the hull's own lowest cell — the
   density kernel reaches into it — and gave −2.0 m under a −3.3 m keel; now it walks down to the water.)
   Draw mask off under the lid (the field mesh stays at the keel; no water drawn inside the boat).
5. **Game wiring**: `LiquidLevels::setForcing(.., hullsSea)` routes each hull to every 3D level whose cell resolves
   it (`resolveDx` = min(draft/2, beam/4)); the pressure + cell types are read back WITH the surface (same ring:
   same lifecycle as the surface handles — no new handles, see the 21-11 aliasing hang); `LiquidSea` builds/caches
   the maps, asks for the cell (`m_hullNeeds`, half of `resolveDx`), and publishes `WaterOwner::pressure` (finest
   level with pressure covering all faces). `PlanetarySystem::sampleWaterPressure` → `WorldSystemProvider`.

## Measured (suite, before the game)
- CPU `hull_pressure_*` (flat sea, hydrostatic pressure): draft −0.2 %, heel +0.1 %, roll period −0.4 %, holed sinks,
  overloaded open barge swamps. Old segment-path tests unchanged.
- GPU `ApicFluidHullPressure` (2×1 m box, 0.3 m draft, dx 0.1, VK+GL): still 6054 N vs Archimedes 6087 N (−0.5 %),
  side 7 N, no water inside; at 1.5 m/s pressure drag 666 N, bow +0.17 m, wake 1.7 cm.
- GPU `LiquidLevelsHull` (game path: integrated root 2 m + 3D child 1 m, 12×6 m hull, 3 m draft): hull only in the
  child; buoyancy 2174 vs 2174 kN; water around +0.003 m; height under the hull = its pressure head (+0.003 m).
- Pre-existing, not from this: `ApicFluidBody` contraprueba 0.101 m/s > 0.1 (same with the shader without these changes).

## In game (05-12 night → 06-12): it does NOT act yet — the plan never gives the hull its cell
- Trace (`HARUKA_LIQUID_TRACE=1`, `traza casco …`): lancha and acorazado float by height every frame. Lancha asks ≤ 0.465 m at
  46 m depth, plan stops at 1.92 m; acorazado at 45,10 has no 3D level (stops at an integrated 30.72 m). Autotests 13/13 and 11/11.
- `m_hullNeeds` now asks `resolveDx` (was half: it fitted even less).
- **Plan, rebuilt off-game** (`HARUKA_LIQUID_NEEDS_DUMP=<f>` now dumps EVERY replan + per-depth parts; suite
  `LVP_DUMP=<f> haruka_tests liquid_levels_plan_hull_dump`): plan at 97 % of what it may plan, mostly the 92 m wide 3.84/1.92 m
  levels of other needs (35 + 36 %); plan predicts ~6.2 ms vs 4.38 measured. Hull chain below 1.92 m: asking 0.465 → rounded to
  0.24 m: 1211 % of the plan (418 % counting steps by CFL); asking 0.48 m: 250 % (112 % by CFL). Steps ×2 per level over-count
  (0.48 m: 64 vs 22.6 by CFL).
- **Real GPU cost** (`haruka_tests_rhi vk LiquidLevelsHullCost`, game pressure 4 GS + 3 MGPCG — without them the test runs GS 60,
  2.5× slower): root int 7.68 + 3.84 (92 m) + 1.92 (46 m), then + 0.96 (38×52×38) + 0.48 m (52×64×52) around a 10×3 m hull:

  | level | ms/step | steps/frame | ms/frame |
  |---|---|---|---|
  | 1.92 m | 2.2 | 0.17 | 0.38 |
  | 0.96 m | 3.9 | 0.35 | 1.37 |
  | 0.48 m | 7.9 (pressure 4.0, p2g 2.4, g2p 1.5) | 0.35 | 2.78 |

  Chain = +4.1 ms/frame, bursty (8-12 ms on a stepping frame). The game had ~3 ms free of 7.5. The fine levels have 64 rows
  (ny from λ/2 = 46 m), not the hull's few metres.
- **Open, in order:** (1) hull asks 0.48 m not 0.465 (avoid the 0.24 m round-down); (2) plan counts steps by CFL not ×2/level;
  (3) levels that exist only for a hull: rows = hull layer + a few m (est. ~1.5 ms, unmeasured; re-run `LiquidLevelsHullCost`);
  (4) else something must give (other wide levels, or budget). Pending too: wake in screenshots once it acts, pressure-latency
  oscillation, `red_barco` rudder check (0.00 vs −0.21 kN, fragile), acorazado-site integrated 30.72 m level mean +9..+12 m.

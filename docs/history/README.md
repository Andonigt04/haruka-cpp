# History

Why the code is the way it is: problems found, how they were found, what was measured before and
after, and which test guards each fix. Code comments say what the code does and link here for the why.

One file per problem or session, named `YYYY-MM-DD-topic.md`, so `ls` sorts them by date.

- Files marked **(session log)** are the sections of the former `docs/HISTORIAL.md` (Spanish), moved
  verbatim. Their value is the traps that cost whole sessions (`-ffast-math`, the warm cache, the
  UBO block that fails at LINK time, the `view`/`projection` order). Undated sections take the date
  of the commit that added them.
- The other files come from code comments and have: **Problem · Cause · Fix · Measurements ·
  Guarded by · Where**.

What is still open is in [TODO.md](../../TODO.md).

| Date | Problem | Component |
|---|---|---|
| 2026-07-17 | [Depth precision at planetary scale](2026-07-17-reversed-z-infinite-far.md) | core (Camera) |
| 2026-07-17 | [Crashes at shutdown from teardown order](2026-07-17-shutdown-order.md) | core (Application) |
| 2026-07-25 | [⏸️ (histórico) TERRENO — PAUSADO AQUÍ (2026-07-25, decisión del autor). Estado y qué queda](2026-07-25-historico-terreno-pausado-aqui-decision-autor.md) | (session log) |
| 2026-07-26 | [🟢 TERRENO — EL 1 CM CUMPLIDO (2026-07-26). Y el "desaparece a veces" era AGUA FALSA](2026-07-26-terreno-1-cm-cumplido-desaparece-veces.md) | (session log) |
| 2026-08-02 | [🧹 Cosmético / ⏸️ Aparcado](2026-08-02-cosmetico-aparcado.md) | (session log) |
| 2026-08-02 | [Scenes without a planet rendered black](2026-08-02-editor-black-viewport-no-clear.md) | core (render) |
| 2026-08-02 | [✅ Hecho (no re-abrir sin motivo)](2026-08-02-hecho-re-abrir-sin-motivo.md) | (session log) |
| 2026-08-02 | [Rules module state was global](2026-08-02-rules-global-state.md) | network (rules module) |
| 2026-08-12 | [Gravity had three implementations](2026-08-12-gravity-three-copies.md) | physics (PhysicsEngine, WorldProvider) |
| 2026-08-12 | [Ground collision: near/far bodies, rebuilds and what they broke](2026-08-12-ground-collision-changes.md) | physics (PhysicsEngine ground) |
| 2026-08-12 | [At altitude the near plane cut away hands and ground](2026-08-12-near-plane-400m.md) | core (render) |
| 2026-08-12 | [The PNG writer stored the planet bake uncompressed](2026-08-12-png-writer-uncompressed.md) | IO (ImageWriter) |
| 2026-08-16 | [Sesión 2026-08-16 — puertos, raíles, calidad, vehículos y prefabricados](2026-08-16-puertos-railes-calidad-vehiculos-prefabricados.md) | (session log) |
| 2026-08-17 | [HARUKA_BACKEND crashed at start-up](2026-08-17-backend-override-after-window.md) | core (Application) |
| 2026-08-17 | [Clouds showed through the terrain (depth blit failed)](2026-08-17-depth-blit-format-mismatch.md) | RHI |
| 2026-08-17 | [Two incompatible element numberings](2026-08-17-inventory-two-element-numberings.md) | game (Inventory) |
| 2026-08-17 | [Terrain textures were halved before upload](2026-08-17-terrain-texture-quality-medium.md) | settings (texture quality) |
| 2026-08-17 | [The world rendered black on Vulkan (GL semantics assumed)](2026-08-17-vulkan-black-world.md) | RHI (Vulkan) |
| 2026-08-17 | [Terrain in the sky (tessellation origin)](2026-08-17-vulkan-tess-domain-origin.md) | RHI (Vulkan) |
| 2026-08-17 | [Weather: cloud cover, wind and storm pace calibration](2026-08-17-weather-calibration.md) | world (WeatherSystem) |
| 2026-08-18 | [Sesión 2026-08-18 — arranque, escritor PNG, normal per-píxel, sombreado unificado y un bug de Vulkan](2026-08-18-arranque-escritor-png-normal-per-pixel.md) | (session log) |
| 2026-08-18 | [🤔 Sin decidir (2026-08-18) — medido, esperando criterio](2026-08-18-sin-decidir-medido-esperando-criterio.md) | (session log) |
| 2026-08-24 | [Nothing floated in the real game](2026-08-24-buoyancy-dead-in-game.md) | physics (PhysicsEngine water) |
| 2026-08-24 | [The game never saw water (sampleSurface stub)](2026-08-24-physics-water-stub.md) | world (PlanetarySystem) |
| 2026-08-24 | [🤔 Sin decidir (2026-08-24) — el mar, medido y esperando criterio](2026-08-24-sin-decidir-mar-medido-esperando-criterio.md) | (session log) |
| 2026-08-25 | [✅ Sesión del 2026-08-25 — los pinchos del terreno, cerrados](2026-08-25-pinchos-terreno-cerrados.md) | (session log) |
| 2026-08-29 | [Vulkan screenshots were not the scene](2026-08-29-capture-before-present-vulkan.md) | core (Application), RHI |
| 2026-08-29 | [Planet: changes and what each fixed](2026-08-29-planet-changes.md) | world (TerrestrialPlanet) |
| 2026-08-29 | [Distant trees were white, only on Vulkan](2026-08-29-vulkan-mips-never-generated.md) | RHI (Vulkan) |
| 2026-09-01 | [Every start-up recompiled every shader](2026-09-01-spirv-cache-per-run.md) | RHI (Vulkan, OpenGL) |
| 2026-09-01 | [Terrain node pass (v5): tuning and bugs](2026-09-01-terrain-node-renderer-changes.md) | world (TerrainNodeRenderer) |
| 2026-09-01 | [Vulkan became the default backend](2026-09-01-vulkan-default-backend.md) | settings / RHI |
| 2026-09-02 | [Sesión 2026-09-02 — el pase de nubes que nunca dibujó, y lo que costó cuando por fin dibujó](2026-09-02-pase-nubes-nunca-dibujo-costo-cuando.md) | (session log) |
| 2026-09-07 | [A 30 cm anchor gap welded pieces that only pass close](2026-09-07-construction-anchor-gap.md) | game (Construction) |
| 2026-09-07 | [Fallos declarados de driver (XFAIL), y por qué no es lo mismo que silenciarlos](2026-09-07-fallos-declarados-driver-xfail-mismo-silenciarlos.md) | (session log) |
| 2026-09-07 | [✅ HECHO — BORREGUILLOS de viento + agua blanca de rompiente (2026-09-07)](2026-09-07-hecho-borreguillos-viento-agua-blanca-rompiente.md) | (session log) |
| 2026-09-07 | [✅ HECHO — la espuma llega a la FÍSICA, y refracción en la velocidad (2026-09-07)](2026-09-07-hecho-espuma-llega-fisica-refraccion-velocidad.md) | (session log) |
| 2026-09-07 | [Track rollers bound to a random link](2026-09-07-rail-port-resolves-against-piece.md) | game (Ports) |
| 2026-09-07 | [Anti-cheat thresholds were invented constants](2026-09-07-rules-invented-thresholds.md) | network (rules module) |
| 2026-09-07 | [The rules module validated placements against an empty piece catalog](2026-09-07-rules-piece-catalog-never-sent.md) | network (rules module) |
| 2026-09-07 | [Three send functions produced stats/position bugs](2026-09-07-send-player-state-one-door.md) | core (ApplicationNetwork) |
| 2026-09-07 | [The server judged noclip against a flat sphere](2026-09-07-server-ground-flat-sphere.md) | network (rules module, height field) |
| 2026-09-07 | [🟡 `smoothstep` CON BORDES INVERTIDOS EN GLSL ES UB POR ESPECIFICACIÓN (2026-09-07)](2026-09-07-smoothstep-bordes-invertidos-glsl-ub-especificacion.md) | (session log) |
| 2026-09-07 | [✅ LA VOLUTA SALE (2026-09-07) — y lo que la desbloqueó fue CONCENTRAR, no apretar](2026-09-07-voluta-sale-desbloqueo-fue-concentrar-apretar.md) | (session log) |
| 2026-09-13 | [Wind (even tornadoes) did not move the player](2026-09-13-wind-did-not-move-player.md) | game (Character) |
| 2026-09-19 | [⚠️ ABIERTO: LA ESCALERA DEL HORIZONTE (19-09, reportado con capturas)](2026-09-19-abierto-escalera-horizonte-reportado-capturas.md) | (session log) |
| 2026-09-19 | [Cinematic shots came out rolled](2026-09-19-cinematic-rolled-horizon.md) | cinematics |
| 2026-09-19 | [HECHO (a falta de mirarlo): CÍRCULOS EN EL TERRENO (19-09, «no es de agua sino de terreno»)](2026-09-19-hecho-falta-mirarlo-circulos-terreno.md) | (session log) |
| 2026-09-19 | [HECHO (parcial): ANILLOS DE ZANCADA Y DE NIVEL EN EL AGUA DE COSTA (19-09)](2026-09-19-hecho-parcial-anillos-zancada-nivel-agua.md) | (session log) |
| 2026-09-19 | [Terrain tests: what motivated each](2026-09-19-terrain-test-notes.md) | tests (TestTerrainNodeSeams, TestTerrain) |
| 2026-09-20 | [20-09 — build y bancos](2026-09-20-build-bancos.md) | (session log) |
| 2026-09-20 | [20-09 — «el viento me mueve solo»: no era el viento, era el frame (CERRADO con números)](2026-09-20-era-viento-era-frame-cerrado-numeros.md) | (session log) |
| 2026-09-21 | [21-09 — LA CÁPSULA DEL JUGADOR (Andoni: «quiero hacer un mini vídeo pero la cápsula no está bien dimensionada»)](2026-09-21-capsula-jugador.md) | (session log) |
| 2026-09-21 | [Cloud pass: empty sky, jumps, jerks and no clouds from orbit](2026-09-21-cloud-pass-bugs.md) | renderer (CloudPass) |
| 2026-09-21 | [The collision wireframe invented the disparity it measured](2026-09-21-collision-wire-slid-with-camera.md) | renderer (CollisionWire) |
| 2026-09-21 | [Remote players never appeared in the game](2026-09-21-entity-sync-dead-in-game.md) | network (EntitySync) |
| 2026-09-21 | [21-09 — HIERBA DENSA EN GPU, que se aplasta (Andoni: «hierba bastante, realista, muy optimizado»)](2026-09-21-hierba-densa-gpu-aplasta.md) | (session log) |
| 2026-09-21 | [21-09 — LOG LIMPIO (Andoni: «limpia los logs de terreno y del selector de GPU, la detección, etc.»)](2026-09-21-log-limpio.md) | (session log) |
| 2026-09-21 | [21-09 — MANDO: el sistema de entrada solo sabía de teclado (Andoni: «¿no está planteado otro device?»)](2026-09-21-mando-sistema-entrada-solo-sabia-teclado.md) | (session log) |
| 2026-09-21 | [21-09 — MÓDULOS FUERA DE `application_*` (Andoni: «ya tengo el renderer; los módulos están todos en application_*»)](2026-09-21-modulos-fuera-application.md) | (session log) |
| 2026-09-21 | [21-09 — PANEL DE DEPURACIÓN (Andoni: «anclado arriba derecha, transparente, fondo estático»)](2026-09-21-panel-depuracion.md) | (session log) |
| 2026-09-21 | [Props burnt to white in the editor](2026-09-21-props-burnt-white-editor.md) | core (render) |
| 2026-09-21 | [It rained with a clear sky](2026-09-21-rain-under-clear-sky.md) | renderer (SkyPass), weather |
| 2026-09-21 | [21-09 — SONIDO POR PUNTOS LÓGICOS, agrupados (Andoni: «un pie sobre una rama crea un punto donde se rompe; el viento… ¿global?; los que hacen el mismo sonido se agrupan»)](2026-09-21-sonido-puntos-logicos-agrupados.md) | (session log) |
| 2026-09-21 | [Terrain node LOD: constants and the measurements behind them](2026-09-21-terrain-node-lod-decisions.md) | world (TerrainNode) |
| 2026-09-21 | ["Ghost frame" in the composite on Vulkan](2026-09-21-vulkan-ghost-frame-composite.md) | renderer (PostPass) |
| 2026-09-23 | [The vsync setting did nothing on Vulkan](2026-09-23-vulkan-vsync-ignored.md) | core (Application), RHI |
| 2026-09-24 | [Remote entities moved in jumps](2026-09-24-remote-entities-jerky.md) | network (EntitySync) |
| 2026-10-10 | [Spells were heard but not seen](2026-10-10-game-hook-foreign-ubo.md) | core (render) |
| 2026-10-10 | [Every subsystem created its own threads](2026-10-10-one-job-system.md) | core (JobSystem) |
| 2026-10-10 | [Craters never cut the ground](2026-10-10-vox-cut-per-chunk-cache.md) | renderer (VoxRenderer) |
| 2026-10-10 | [Vulkan waited for the GPU every frame](2026-10-10-vulkan-frames-in-flight.md) | RHI (Vulkan) |
| 2026-10-16 | [Per-instance data was 96 bytes](2026-10-16-instance-data-96-to-40-bytes.md) | renderer (GPUInstancing) |
| 2026-10-18 | [⏳ Pendiente — nubes y luz (2026-10-18)](2026-10-18-pendiente-nubes-luz.md) | (session log) |
| 2026-10-18 | [📋 Shaders en lista — desactualizados o huérfanos, sin sustituto (2026-10-18)](2026-10-18-shaders-lista-desactualizados-o-huerfanos-sin.md) | (session log) |
| 2026-10-19 | [⏳ En curso — UN solo líquido: física y render de TODO el agua (2026-10-19)](2026-10-19-curso-solo-liquido-fisica-render-todo.md) | (session log) |
| 2026-10-19 | [Sky, light and clouds from physics instead of hand-picked values](2026-10-19-physical-sky-and-light.md) | world (Atmosphere, SkyEphemeris, SkyRadiometry, CloudColumn) |
| 2026-10-19 | [The render queue was rebuilt and reclassified every time](2026-10-19-render-queue-rebuild-cost.md) | core (SceneRenderPolicy) |
| 2026-10-19 | [Sun and Moon invisible on Vulkan (one UBO rewritten per draw)](2026-10-19-vulkan-one-ubo-rewritten-per-draw.md) | renderer (ScenePass, SoftbodyRenderer, VoxRenderer) |
| 2026-11-04 | [HOS ocean tests: what motivated each](2026-11-04-hos-ocean-test-notes.md) | tests (TestHosOcean) |
| 2026-11-05 | [Dónde se pierde la ola camino de la costa (2026-11-05)](2026-11-05-donde-pierde-ola-camino-costa.md) | (session log) |
| 2026-11-05 | [La franja, probada en la costa (2026-11-05)](2026-11-05-franja-probada-costa.md) | (session log) |
| 2026-11-05 | [La ola sí llega, y la suma es lo que se ve (2026-11-05)](2026-11-05-ola-si-llega-suma-ve.md) | (session log) |
| 2026-11-05 | [El traspaso por ms y un dueño por sitio (2026-11-05)](2026-11-05-traspaso-ms-dueno-sitio.md) | (session log) |
| 2026-11-12 | [Opción A (celdas finas) medida en un test, no en el juego (2026-11-12)](2026-11-12-opcion-celdas-finas-medida-test-juego.md) | (session log) |
| 2026-11-14 | [🐛 Bugs abiertos](2026-11-14-bugs-abiertos.md) | (session log) |
| 2026-11-14 | [HOS ocean: changes and what each fixed](2026-11-14-hos-ocean-changes.md) | physics (HosOcean, AirOnWater) |
| 2026-11-14 | [💭 Ideas y decisiones abiertas](2026-11-14-ideas-decisiones-abiertas.md) | (session log) |
| 2026-11-14 | [Each solver had its own world (gravity, ground, wind)](2026-11-14-one-physics-environment.md) | physics (Environment) |
| 2026-11-14 | [🔍 Verificación pendiente (el autor ejecuta; yo no)](2026-11-14-verificacion-pendiente-autor-ejecuta-yo.md) | (session log) |
| 2026-11-14 | [The descriptor-set ring ran out](2026-11-14-vulkan-descriptor-ring-exhausted.md) | RHI (Vulkan) |
| 2026-11-17 | [World tests (terrain seams, clouds, water): what motivated each](2026-11-17-world-test-notes.md) | tests (World) |
| 2026-11-20 | [APIC liquid: changes and what each fixed](2026-11-20-apic-fluid-changes.md) | physics (ApicFluid) |
| 2026-11-27 | [apic_fluid.comp: what each rule fixed](2026-11-27-apic-fluid-shader-notes.md) | shaders (apic_fluid.comp) |
| 2026-11-27 | [2026-11-27 — `ApicFluidCalmFoam` cerrado (sale del TODO)](2026-11-27-apicfluidcalmfoam-cerrado-sale-todo.md) | (session log) |
| 2026-11-27 | [Nested liquid levels: changes and what each fixed](2026-11-27-liquid-levels-changes.md) | physics (LiquidLevels, SwellForcing, SpectralWaves) |
| 2026-11-27 | [LiquidSea (the liquid under the camera): changes](2026-11-27-liquid-sea-changes.md) | world (LiquidSea, OpenSea) |
| 2026-11-27 | [2026-11-27 — el líquido de serie; fuera la franja y las columnas](2026-11-27-liquido-serie-fuera-franja-columnas.md) | (session log) |
| 2026-11-27 | [Shaders: what each rule fixed](2026-11-27-shader-notes.md) | shaders |
| 2026-11-27 | [(TODO §1) Agua: un solo fluido — hasta el 2026-11-27](2026-11-27-todo-1-agua-solo-fluido-hasta.md) | (session log) |
| 2026-11-28 | [APIC liquid tests: what motivated each](2026-11-28-apic-fluid-test-notes.md) | tests (TestApicFluidGPU) |
| 2026-11-28 | [Engine tests: what motivated each](2026-11-28-engine-test-notes.md) | tests (Common, Network, Physics, RHI, Renderer) |
| 2026-11-29 | [Sound could not find the open door](2026-11-29-sound-propagation-nodes.md) | core (Propagation) |
| 2026-11-29 | [Vehicles and hull physics: changes](2026-11-29-vehicle-physics-changes.md) | physics (PhysicsEngine, WheelRig, HullVolume) |
| 2026-12-05 | [Terraces on the ground at the coast](2026-12-05-terrain-equirect-float-steps.md) | terrain (bake sampling, TerrainDetail) |
| 2026-12-05 | [Far clumps upright on slopes: half-circles and steps](2026-12-05-far-clumps-on-slopes.md) | props (PropScatter clumps, PropSystem/PropCollider basis) |
| 2026-12-05 | [Props by nested pixel levels instead of distance rings](2026-12-05-props-nested-pixel-lod.md) | props (PropScatter, PropSystem, lib/instance_lod.glsl) |
| 2026-12-05 | [Coast half-circles come from the data, not the render](2026-12-05-coast-zone-clamp.md) | planet (Planet.cpp baseHeight, bake key; Survival tools/gen_maps.py) |

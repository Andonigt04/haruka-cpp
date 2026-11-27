# Agua {#guia_agua}

El agua tiene que verse, flotar y mojar igual en todas partes: el mar con su oleaje, los lagos donde el terreno realmente no drena, los ríos y charcos alrededor del jugador, y las salpicaduras. Lo que se ve es lo que la física toca. Aspecto anime; y los rizos, rollos y remolinos tienen que **salir de una sola física de líquidos**, no de trucos por tipo de ola. **Un dueño por sitio**: en cada punto hay un solo agua que se dibuja y se nada.

## Cómo funciona

- **Bajo la cámara, el líquido** (`LiquidSea`, de serie desde el 27-11): niveles anidados de `ApicFluid` (`LiquidLevels`) desde una raíz de ~122 m de celda hasta el horizonte (~10 km) y hasta 0,12 m donde hace falta. Cada columna va en **3D** (APIC sobre rejilla MAC en GPU) o **integrada en la vertical** (cota + caudal + presión no hidrostática, `lib/depth_integrated.glsl`), según la física: rotura, pendiente, cuerpos, la ola local frente al fondo. Nunca por distancia.
  - **El plan**: los niveles finos los piden la física y los cuerpos; caben dentro de un **presupuesto de ms** (5 ms × la calidad del agua; High = 7,5) medido en lazo cerrado con los tiempos de GPU de cada nivel y el frame real.
  - **El borde de la raíz** toma el mar de fuera (cota y velocidad del mar abierto). Cada hijo toma el de su padre por una banda (Jacobsen) y le devuelve lo suyo.
  - **Las olas más cortas** que la celda de un nivel entran como física por su borde desde el espectro del mar (`lib/sea_waves.glsl`) o, si ningún nivel las lleva, como dibujo (`SubcellSea`, `lib/subcell_sea.glsl`).
  - **La espuma** es aireación del líquido (`WaterMaterial`: sus parámetros como material, no por tipo de ola).
  - **Dibujo**: superficie por nivel (`iso_surface.comp` + `iso_mesh.vert` + `water_surface.frag`); los integrados a su cota exacta con normal continua.
- **Fuera del líquido, el mar abierto** (`OpenSea`): HOS en GPU (mar de viento de agua honda, `HosOcean`/`GpuHosOcean`), su escalera de bandas (`SeaLadder`, `FineSea`) y el **mar de fondo** del planeta (`PlanetSwell` + `SwellForcing`). Lo dibuja el pase de agua del terreno (`terrain_node_water.*` + `lib/open_sea.glsl`), lo suma la colisión y el líquido lo lee por su borde.
- **Lagos y agua quieta**: `WaterFill` corre un *priority-flood* sobre el bake de altura de todo el planeta al crear el mundo. El mar es la semilla; el agua de un téxel es `nivel − terreno`. Es función pura de la posición: no aparece un lago al caminar y dos clientes ven lo mismo. Sin mar no hay agua (una luna sale seca).
- **La marea**: `SeaState.h` (reloj, `OceanState`, la cota del mar); el líquido la siente como aceleración de cuerpo (`tideAccelAt`).
- **Agua dinámica cerca del jugador** (`FluidHost`, por sustituir): `ShallowWaterSim` (ríos y charcos), `PBFSolver` (salpicaduras), `HybridWater` (acopla); `FluidBridge` los engancha al planeta.

## Archivos principales

| Archivo | Qué hace |
|---|---|
| `src/Haruka/World/Water/LiquidSea.{h,cpp}` | El mar bajo la cámara: coloca, alimenta, planifica y dibuja los niveles |
| `src/Haruka/Physics/Fluid/LiquidLevels.{h,cpp}` | Niveles anidados: plan, presupuesto, paso de cada nivel, retorno al padre |
| `src/Haruka/Physics/Fluid/ApicFluid.{h,cpp}` | Un nivel: APIC 3D o integrado por columna, en GPU |
| `src/Haruka/Physics/Fluid/SubcellSea.{h,cpp}` | Olas del espectro más cortas que la celda |
| `src/Haruka/World/Water/WaterMaterial.h` | El agua como material (aireación, espuma) |
| `src/Haruka/World/Water/OpenSea.{h,cpp}` | El mar abierto (HOS + escalera + mar de fondo) |
| `src/Haruka/World/Water/PlanetSwell.{h,cpp}` | El oleaje del planeta (espectro por sitio) |
| `src/Haruka/World/Water/SeaState.h` | Reloj del mar, marea, cota |
| `src/Haruka/World/Water/WaterFill.h` | Lagos por priority-flood global |
| `src/Haruka/World/Water/FluidBridge.{h,cpp}` | Fluido dinámico local al planeta |
| `assets/shaders/apic_fluid.comp` | Solver del líquido (3D e integrado) |
| `assets/shaders/fluid_nest_feed.comp`, `fluid_relax_to.comp` | Padre → hijo y retorno hijo → padre |
| `assets/shaders/lib/depth_integrated.glsl` | Cuentas de la forma integrada |
| `assets/shaders/iso_surface.comp`, `iso_mesh.vert`, `water_surface.frag` | Superficie del líquido |
| `assets/shaders/terrain_node_water.{vert,frag}`, `lib/open_sea.glsl` | El mar abierto en el pase del terreno |
| `assets/shaders/hos_ocean.comp` | Paso HOS |

## Opciones

| Opción | Efecto |
|---|---|
| Ajuste `Liquid` (consola `liquido 0\|1`) | El líquido bajo la cámara (apagado: solo el mar abierto) |
| Ajuste `waterQuality` / `HARUKA_WATER_QUALITY=<0..4>` | Escala el presupuesto de ms del agua |
| `HARUKA_WATER_LEVELS=0` | Apaga el líquido (para comparar) |
| `HARUKA_WATER_HOS=0` | Apaga el mar abierto |
| `HARUKA_SEA_FIXED="Hs,Tp,dir"` | Mar de fondo fijo y conocido (pruebas; ⚠️ `,analitico` cuelga la GPU en el juego) |
| `HARUKA_HOS_WIND=<m/s>`, `HARUKA_HOS_STATE=<bin>` | Viento / estado arrancado del mar abierto |
| `HARUKA_NOWATER=1` | Sin mar |
| `HARUKA_NO_FLUID=1` | No dibuja el fluido de partículas |
| `HARUKA_LAKE_SHORE=<texels>` | Anchura de la orilla de lagos |
| `HARUKA_WATER_VERTEX_PX`, `HARUKA_WATER_QUAD_MIN` | Densidad de malla del agua del terreno |
| `HARUKA_WATER_ALLNODES=1` | Agua en todos los nodos (depuración) |
| `HARUKA_WATER_CYCLE_SPEED=<f>` | Acelera evaporación/lluvia |
| `HARUKA_LIQUID_TRACE=1` | Traza de los niveles: disposición, paso, coste medido frente al presupuesto |
| `HARUKA_LIQUID_NEEDS_DUMP=<fichero>` | Vuelca las peticiones de una replanificación (medir `plan` fuera del juego) |
| `HARUKA_LIQUID_ONLY=<n>` | Dibuja solo el nivel n |
| `HARUKA_SEA_DIAG=1` | De qué está hecha la cota bajo la cámara |
| Módulo `FLUIDS` | Compila o no el agua dinámica |

## Cómo usarlo

Consultar el agua desde el juego (flotar, ahogarse, mojarse):

```cpp
double cota = planets.sampleWaterLevel(worldPos);     // el líquido donde manda; fuera, el mar abierto o el lago
glm::dvec3 v = planets.sampleWaterVelocity(worldPos); // la corriente (la del líquido; fuera, 0)
double prof = planets.sampleWaterDepth(worldPos);     // > 0 si está bajo el agua
```

Tests:

```bash
./build/haruka_tests liquid_levels          # plan, pasos, presupuesto (CPU)
./build/haruka_tests World/Water             # mar abierto, mar de fondo, lagos
./build/haruka_tests_rhi vk "LiquidLevels|ApicFluid"   # el líquido en GPU
../Survival/tools/autotest_olas.py playa --rompiente --hs 2   # en el juego: ola medida y capturas
```

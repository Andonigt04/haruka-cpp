# Historial — qué se hizo y qué trampas dejó

Archivo de trabajo YA CERRADO, movido aquí desde `TODO.md` para que ese fichero contenga solo
**bugs abiertos y ideas**. Se conserva íntegro porque su valor no es la lista de features: son las
**trampas** que costaron sesiones enteras (el `-ffast-math`, la caché caliente, el bloque UBO que
falla al LINKAR, el orden de `view`/`projection`) y que volverían a costarlas si se borran.

El plan por versiones está en [ROADMAP.md](../ROADMAP.md). Lo que sigue abierto, en [TODO.md](../TODO.md).

> Estado congelado a **2026-07-26**, con la suite en 19437 OK · 1 fallo (`render_collision_parity`,
> que estaba en rojo a propósito; hoy pasa — ver la sección del terreno).

---

---

## Sesión 2026-09-02 — el pase de nubes que nunca dibujó, y lo que costó cuando por fin dibujó

Suites al cerrar: RHI **570 OK · 9 fallos** (los 9 son los conocidos de fp64 en AMD+OpenGL, ajenos).

### 🔴 El pase volumétrico de nubes llevaba desde siempre sin pintar un píxel EN PARTIDA

Síntoma reportado: "se ve la atmósfera pero no las nubes", y luego "no hay nubes" incluso forzando
`HARUKA_CLOUD_COVER=0.80` — o sea con cobertura uniforme en todo el planeta, lo que descartaba de un
golpe el campo de humedad y el de cobertura.

**La causa: `RenderTargetDesc::depthAsTexture` vale `false` por defecto.** Sin él la profundidad del
target es un *renderbuffer* y no se puede muestrear: `getDepthTexture()` devuelve un handle INVÁLIDO,
`bindTexture(0, ...)` no ata nada y en Vulkan un descriptor sin atar es INDEFINIDO. El shader leía
basura como profundidad de escena, `min(tExit, sceneT)` dejaba el recorrido en nada y no se dibujaba
nada. El cielo, que NO lee profundidad, se seguía viendo. En todo el motor solo `Shadow.cpp` ponía
ese flag.

⚠️ **Por qué el banco decía que sí dibujaba (98,4 % del cuadro):** ataba al binding 0 una textura de
1x1 rellenada a mano. **Nunca ejercitó `blitDepth` + `getDepthTexture`, que es lo que hace la
partida.** Un test que fabrica la entrada no prueba el camino que produce esa entrada.

⚠️ **Y una segunda trampa dentro de la primera:** incluso con el handle inválido el banco seguía
dibujando el 98,4 %, porque `bindTexture` con handle inválido deja **pegado lo anterior**. El
discriminante no era el conteo de píxeles sino `valid(getDepthTexture(...))`. Contar píxeles habría
dado verde con el bug puesto.

Arreglado en `ApplicationRender.cpp`: `dd.depthAsTexture = true`, más una comprobación que desactiva
el pase con un aviso si el handle sale inválido, en vez de ocluir contra basura. Test nuevo (caso 6d
de `cloud_volume_draws`) que monta el camino real: target de escena → `blitDepth` → copia → sampler.

### El pase ignoraba los pasos que le manda el motor

`cloud_vol.frag` marchaba la capa principal con **40 pasos fijos** en vez de los 64 de `kCloudSteps`.
Con `kNearStep = 50 m` y crecimiento 1,09 eso deja el alcance rasante en `50·(1,09^40−1)/0,09 ≈ 17 km`
en vez de los ≈137 km de 64 pasos: mirando al horizonte la capa se cortaba a media distancia.

### 🔴 Y en cuanto dibujó de verdad: 150 ms quieto

Antes salía gratis porque la profundidad basura lo recortaba a cero. **El coste no se había medido
nunca.** Caso 6e nuevo, con `HARUKA_NO_VSYNC=1`, a 256x256 y extrapolado a 1920x1080 (el pase es un
triángulo a pantalla completa: lineal en píxeles):

    OpenGL                     256x256   ->1080p      Vulkan    256x256   ->1080p
    cielo vacío (early-out)     0,15 ms     4,8         0,55 ms   17,4
    nube 0,80 · 64 pasos        7,86 ms   248,6         4,00 ms  126,4
    nube 0,80 · 24 pasos        4,58 ms   144,9         2,40 ms   76,0
    nube 0,80 · 12 pasos        4,22 ms   133,4         2,23 ms   70,6

⚠️ **De 64 a 24 pasos el coste solo cae al 58 %** (sería 38 % si fuera lineal en pasos), y de 24 a 12
casi no se mueve. **Bajar los pasos NO arregla esto**, y además rompe el alcance rasante. El término
que manda es el PÍXEL: `harukaCloudField` son 80 hashes por paso (4 fBm de 5 octavas) más 24 del
detalle 3D, por ~88 pasos, por 2,07 Mpx.

**Arreglo: la marcha va a un target propio a 1/4 de lado (1/16 de píxeles) y se compone a resolución
completa.** Divisor en `HARUKA_CLOUD_RESDIV` (1..8, por defecto 4). Ficheros nuevos
`cloud_upsample.vert` / `.frag`.

### Dos trampas del camino reducido, las dos cazadas por el mismo test

1. **El color no se puede interpolar con la bilineal del sampler.** El pase escribe alfa RECTO y donde
   no hay nube el color es NEGRO: la bilineal mezcla ese negro con la nube vecina y deja **ribete
   oscuro** en cada borde. El RHI solo tiene `BlendMode::Alpha`/`Additive`, así que tampoco cabe
   premultiplicar. `cloud_upsample.frag` interpola **ponderando por alfa** (4 lecturas a mano).
2. ⚠️ **EL VIEWPORT NO SE RESTABLECE EN OpenGL.** `beginRenderPass` lo fija al tamaño del target en
   **Vulkan**; en **OpenGL no lo toca**. Dibujar en el target reducido y componer a resolución
   completa dejaba el viewport pequeño y solo se pintaba la esquina: **OpenGL 5,8 % del cuadro
   (≈ (64/256)² = 6,25 %) contra Vulkan 96,4 %**, mismo shader y mismos datos. Regla: `setViewport`
   INCONDICIONAL tras cada `beginRenderPass` que siga a un pase de otro tamaño.

   Esta es la mitad que suele faltar en la lista de trampas de Vulkan: no todo es "GL perdona y Vulkan
   no". Aquí es Vulkan el que hace trabajo de más, y confiar en eso rompe GL.

**El test que las cazó** (caso 6f) dibuja el MISMO cielo por los dos caminos sobre **gris medio** y
compara la LUZ MEDIA. Contar "píxeles no negros", como hacían los casos viejos, no habría servido: ese
umbral lo pasa hasta un alfa de 0,03, o sea que habría dado verde con la nube fantasma. Cierre:

    OpenGL: completa 239,1 · 97,9 % nubosa | reducida 229,4 · 96,4 % · ribete 0,00 %
    Vulkan: completa 239,7 · 98,2 % nubosa | reducida 230,1 · 96,4 % · ribete 0,00 %

### Antes de las nubes, en la misma sesión

- **El validador DGS camina el suelo del cliente.** `src/Haruka/Network/HeightField.h` (nuevo): `HeightField`
  sin dependencias de GL, gemelo exacto de `TerrestrialPlanet::sampleHeight`, con sidecar `.hfield`
  escrito en `bakeHeightMap`. `DefaultRules.cpp` gana `currentField()`, `groundElevM()` y una
  tolerancia de transporte derivada del **medio ulp del float** de la posición, no de una constante.
  ⚠️ El test que existía no probaba nada: su mundo "Tierra" tenía relieve cero, así que solo medía la
  constante vieja de −2,0 m. Reescrito situando al jugador RELATIVO al suelo calculado, con
  contraprueba al triple del techo.
- **Olas: espectro de 8 trenes** (Pierson-Moskowitz, `Hs` preservada en 2,8021), refracción por
  Snell sobre isóbatas, dispersión de profundidad finita, asimetría de rompiente. ⚠️ El salto de 4 a
  8 trenes destapó **tres `4` a fuego**: el bucle de relleno del UBO del test (λ=0 → k=∞ → NaN → el
  agua dibujaba 0 píxeles), un `float wave[4][4]` en el struct (volcado de core) y la referencia
  "EN CALMA" que se quedaba con 4 trenes activos.
  ⚠️ Predije que 8 trenes doblarían el coste de GPU: **medido, +3 % a +30 %**, no +100 %.
  ⚠️ Predije que la elipse de Gerstner habilitaría el pliegue de cresta: **medido 0,818 sin tope, no
  lo habilita.**
- **Relleno de agua a dos niveles** (nivel global de derrame + ventana local), con `LakeWindow`
  publicada por `atomic_store` sobre un `shared_ptr` y compuerta por altitud. Paridad CPU/GPU
  0,000000 m.
- **El árbol de build estaba en `Debug` (-O0)** y eso invalidaba las medidas de coste: la suite
  tardaba 4x. Los dos binarios de test imprimen ahora un banner cuando no van optimizados.

### El banco de GPU pasa a correr en CI, SIN GPU

`haruka_tests_rhi` era lo más difícil de tener del repo —paridad CPU↔GPU del terreno, careos entre
backends, formatos, render targets— y lo único que **no** estaba automatizado: pedía ventana y device
reales. No los pide: el driver de vídeo `offscreen` de SDL más el rasterizador software de Mesa bastan.

    OpenGL sobre llvmpipe, sin pantalla:   282 OK · 0 fallos · 6 XFAIL
    Vulkan sobre lavapipe, sin pantalla:   282 OK · 0 fallos · 6 XFAIL

Registrado en CTest (`haruka_tests_rhi_gl`, `haruka_tests_rhi_vk`) y añadidos dos trabajos a
`ci.yml`, los dos BLOQUEANTES.

⚠️ **TRAMPA DE MÉTODO, y me comí una medida entera con ella: `LIBGL_ALWAYS_SOFTWARE=1` NO ELIGE
SOFTWARE.** En un equipo con NVIDIA, `/usr/share/glvnd/egl_vendor.d/10_nvidia.json` ordena antes que
`50_mesa.json`: gana el vendor EGL de NVIDIA y esa variable —que es de Mesa— no hace **nada**. Publiqué
"288 OK · 0 fallos en 12 s sobre llvmpipe" y era **la NVIDIA dedicada**. Lo destapó una línea que
acababa de añadir por otro motivo: imprimir el nombre del dispositivo activo.

Lo real, ya forzando `__EGL_VENDOR_LIBRARY_FILENAMES`: **llvmpipe da los mismos 6 fallos de fp64 que
lavapipe**. O sea que la conclusión que había sacado —"los rojos son solo de AMD, llvmpipe los pasa"—
era **falsa**. La buena: **NVIDIA pasa el fp64; AMD y los dos rasterizadores software fallan.**

Dos cosas nuevas para que no se repita:
- `Device::deviceName()` en el RHI (`GL_RENDERER` / `VkPhysicalDeviceProperties::deviceName`), que no
  existía: `enumerateAdapters` crea una instancia temporal y en Vulkan lista TODAS, no dice cuál se
  usó. El banco lo imprime siempre.
- `HARUKA_REQUIRE_DEVICE=<subcadena>`: el banco **falla** si el dispositivo activo no es el pedido.
  CI declara sobre qué quiere medir en vez de confiar en que el entorno colabore.

## Fallos declarados de driver (XFAIL), y por qué no es lo mismo que silenciarlos

Los 6 de fp64 en Mesa por software no dicen nada del motor. Pero en AMD **el mismo fallo es el bug
CRÍTICO del suelo** y tiene que seguir en rojo. Así que no se borra el test ni se le baja el umbral:
`g_driverDefects` (en `RHITestMain.cpp`) declara backend + subcadena del dispositivo + test + check
+ **motivo obligatorio**, y sólo ahí cuenta como XFAIL.

⚠️ **La regla que hace que esto no se pudra: una entrada que NO llega a usarse en la tanda de su
backend y su dispositivo es un FALLO.** Si el driver se arregla, o si alguien reescribe el mensaje del
CHECK, la lista deja de describir la realidad y hay que enterarse. Una lista de excepciones que nadie
revisa acaba tapando bugs de verdad.

⚠️ **Y el rasterizador software encontró dos cosas que la GPU de escritorio tapaba:**

1. **Un caso del banco emparejaba shaders que el motor NUNCA arma.** `screenquad.vert` con
   `final.frag`: el primero solo saca `TexCoords`, el segundo lee `Normal`/`FragPos`/`TexCoord`. El
   motor usa `simple.vert`. Pasaba porque **el driver de AMD enlaza varyings que faltan**; Mesa
   aplica la especificación: `error: "FragPos" not declared as input from previous stage`. Un test
   que verificaba algo que no existe, en verde durante quién sabe cuánto.
2. **Una violación de la especificación de Vulkan, real y de portabilidad:** `vkUpdateDescriptorSets`
   ata un rango de SSBO de **136 323 072 B contra un `maxStorageBufferRange` de 134 217 728**. Ese
   límite (128 MB) es el **mínimo que la especificación garantiza**, así que hay hardware real donde
   esto rompe. En la GPU de escritorio el límite es mayor y no se notaba. **SIN ARREGLAR.**

Nota sobre el fp64 de Mesa: lavapipe **anuncia `shaderFloat64 = true`** y aun así degrada los
doubles, igual que el driver de AMD. Que los seis fallos sean los MISMOS en los dos backends es
justamente lo que dice que el defecto es de Mesa y no del motor.

### Lo que queda ABIERTO de esta sesión

- **El coste real EN PARTIDA con el target reducido no está medido.** El 1/16 es geométrico.
- **El upsample no tiene conciencia de profundidad**: la nube puede derramarse hasta 4 px sobre la
  silueta del terreno (halo en las crestas). Se arregla con un upsample bilateral.
- La **niebla atmosférica sobre el disco del planeta** sigue necesitando un pase posterior a la escena
  con la copia de profundidad.
- DGS: persistencia, canal de corrección, y `kUnmeasuredM = 0,50 m` sin medir.
- Vulkan: coste fijo de 32,7 ms/nodo por dispatch contra 0,093 ms en OpenGL (350x). Reportado, sin tocar.

## Sesión 2026-08-18 — arranque, escritor PNG, normal per-píxel, sombreado unificado y un bug de Vulkan

Suites al cerrar: motor **25927 OK · 1 fallo** (`terrain_quality_mapping: default quality is Low`,
preexistente y ajeno) · RHI **158 OK · 0 fallos** en los DOS backends.

### Arranque en frío: 34 s → 21 s

**El primer intento fue al sitio equivocado, y conviene que quede escrito.** Los horneados topaban los
hilos en 8 con 16 disponibles; lo subí a 32 y **no cambió nada** (bioma 22 s antes y después). La
sonda que faltaba lo zanjó: `height 18750x9375: muestreo 2475 ms (16 hilos) · guardar PNG 8704 ms`.
**El 78 % era escribir**, y escribir iba en un solo hilo.

`IO/ImageWriter.cpp` ahora paraleliza las dos etapas:
- **Filtrado de filas** por bandas. Cada fila depende solo de las filas `y` e `y-1` de la imagen
  ORIGINAL (no de las ya filtradas), así que no había cadena que romper.
- **DEFLATE por trozos.** Cada hilo comprime su rango sin referencias LZ77 que crucen la frontera y
  los bloques se pegan con una sincronización a byte (bloque *stored* vacío, 5 bytes por frontera).
- **adler32 con módulo diferido** (bloques de 5552). La versión anterior hacía dos divisiones enteras
  **por byte**: sobre 351 MB son ~700 M de divisiones.

Resultado: guardar la altura **8704 → 2156 ms**, fichero 509 bytes mayor sobre 64 MB (+0,0008 %).

⚠️ **El test que existía no cubría esto**: usaba imágenes de 273×149, por debajo del umbral de
paralelización, o sea que solo probaba el camino serie. Añadidos dos casos grandes (2400×2400 RGBA y
3000×1500 de 16 bits) con ida y vuelta contra el inflate de stb. **Contraprueba**: un off-by-one en una
frontera hace fallar SOLO los casos grandes — los pequeños pasan.

**Lo que NO se hizo:** escritura asíncrona. Con el escritor paralelo, escribir es el 16 % del arranque;
sacarlo a un hilo exige copiar los mapas (+700 MB de pico) para ahorrar 3,4 s.

### La ventana ya no se marca como "no responde"

`Core/ProgressHook.h` (enganche global, vacío por defecto) + los dos bucles de horneado, que ya no
bloquean el hilo principal en `join`: esperan despiertos cada 30 ms sobre un contador atómico y vacían
la cola de SDL. Coste medido: 14 649 ms frente a 14 789 ms — dentro del ruido.
**Límite honesto:** la ventana NO se repinta; esto solo evita el "no responde".

### La normal del terreno era per-vértice donde más se nota

`biome.frag` calculaba la normal per-píxel **solo fuera del clipmap**. Dentro —los ~2 km alrededor de
la cámara— heredaba `vNorm`, del gradiente en cada vértice teselado, y el clipmap satura el nivel en
32: **vértices cada 4 m**. Iluminación per-píxel sobre una normal con detalle cada 4 metros, que se ve
por triángulos aunque la luz no lo sea. Lejos fino, cerca basto.

Añadida la rama que faltaba. No re-ancla (la teselación ya puso bien la posición) y comparte función,
`triM` y marco tangente con `clipmap.tese`. ⚠️ **Su coste en ms NO está medido**: las dos tomas no
eran comparables (el juego arranca en estados distintos) y los rangos se solapan. Revertir es quitar
la rama `else`, que está aislada.

### Cinco copias del sombreado toon, divergidas

Inventario de los 105 shaders. El mismo modelo copiado **cinco veces** con cuatro terminadores (0,25 ·
0,28 · 0,32 · 0,70) y cuatro colores de sombra, **tres de ellos constantes** que no miran ni el cielo
ni la hora: al atardecer todo lo sombreado seguía siendo el mismo gris azulado. Ese era el "color de
sombra plano" reportado.

`lib/surface_shade.glsl`: `harukaApplyNormalMap` (era byte a byte idéntica en 3 ficheros),
`harukaToonBand` (0,30, el término medio) y `harukaToonShadowTint` (ambiente REAL, misma expresión que
`uAmbient` del terreno). Aplicado a `final.frag`, `prop_inst.frag`, `construction_inst.frag`,
`planet.frag` y `Survival/prop.frag`.

⚠️ **No se unificó** el rim, el especular ni el SSS de las hojas: ahí las diferencias son de MATERIAL,
no copias que se separaron.

Verificación de que `applyNormalMap` no cambió un píxel: comparado el **perfil de instrucciones del
SPIR-V** antes y después (8 FAdd · 7 FMul · 5 FSub · 5 Dot · 2 Select · 2 FDiv · 2 DPdy · 2 DPdx ·
1 FOrdLessThan, idéntico), con contraprueba rompiendo el Gram-Schmidt.

### Vulkan: un uso-después-de-liberar, y una hipótesis descartada

`VKContext::forgetBuffer` se escribió para los descriptores y solo limpiaba esos. `m_vbs`/`m_ib`
sobreviven igual entre draws: destruir una malla dejaba un `VkBuffer` muerto y el siguiente draw lo
ataba → `Invalid VkBuffer Object` y **SIGSEGV**. En GL es inofensivo. Lo dispara cualquier cosa que
libere geometría con el streaming andando.

⚠️ **HIPÓTESIS DESCARTADA, no volver a perseguirla.** `Camera.cpp` niega `p[1][1]` en Vulkan y
`frontFace` es la misma constante en los dos backends, así que parece que Vulkan debe descartar las
caras al revés. **No lo hace**: la Y del clip invertida y el origen del framebuffer arriba se cancelan.
Demostrado con `testCullWindingWithProjection`, que existe justamente para que nadie repita el
razonamiento. Ningún test anterior lo cubría porque todos dibujan en NDC, sin pasar por una proyección.

### Sondas nuevas

- `HARUKA_FRAMELOG=1` — media/p95/peor del frame cada 3 s **+ ms de física**. Es lo que hay que usar
  para comparar dos versiones de un shader; el overlay solo da el frame actual.
- Reparto `evaluar X ms · guardar PNG Y ms` en cada horneado.

### Física: medida, y no hay nada que refinar

**0,02 ms de un frame de 16,7 ms (0,1 %).** `maxBodies`, `maxBodyPairs`, el TempAllocator y los pasos
de colisión reparten esos 0,02 ms. **No tocar el `JobSystemSingleThreaded`**: un hilo parece
desperdicio pero Jolt no es determinista entre distintos recuentos de hilos, y eso es requisito del
DGS — a este coste, sale gratis. Lo caro es rehacer la malla (lejano 40 ms = muestreo 28 + shapes 11),
y ya va en `std::async`; el único frame caro es el primer build, que sí es síncrono.

### Trampas de build que costaron tiempo

1. **Un `.spv` que falla es INVISIBLE**: el motor cae al GLSL del driver, se ve igual y los tests
   pasan. Nada vigila que los `.spv` existan.
2. **`build.sh` NO construye los binarios de test.** Estuve leyendo `86 OK` de un binario viejo
   cuando el actual daba `158 OK` — media suite no corría.
3. **`file(GLOB)` copia shaders en tiempo de CONFIGURACIÓN**: un shader nuevo no llega a
   `build/assets` hasta `cmake -S . -B build`.
4. Para incluir una lib del motor desde un shader del JUEGO hacen falta
   `#extension GL_GOOGLE_include_directive : require` **y** el `-I` del motor en el CMake del juego.
   Con `VERBATIM`, `-I"${VAR}"` pasa las comillas LITERALES.

---

## Sesión 2026-08-16 — puertos, raíles, calidad, vehículos y prefabricados

Suites al cerrar: motor **25922 OK · 0 fallos**; juego **53 + 43 + 35 + 24 + 23 + 18 + 77 + 10 OK · 0 fallos**
(los 12-15 fallos de `survival_building_tests` son de determinismo y **ya estaban** — verificado con
`git stash` sobre árbol limpio: 162 OK · 15 fallos).

### Añadido

**Motor** — `Game/Ports/port.{h,cpp}`: puertos AUTORIZADOS en el asset (montaje + interacción) y
**raíles** (mecanismos con un grado de libertad), con puente a Jolt en `PhysicsEngine::addRail/
railSetTarget/railGet/removeRail`. `RigidBody::Shape::Compound` (una caja por pieza → el vehículo
tiene interior). `ConstructionState`: `JointKind::Mechanism`, `rigidIsland`, `islandMass`,
`distancesFrom`. `Game/Prefab/prefab.{h,cpp}`. `HARUKA_LOGDIAG` + `HARUKA_DIAG`.
Plan: `docs/guides/PLAN_PUERTOS.md`.

**Editor** — paneles **Ports** y **Prefabs**, con gizmo de ImGuizmo sobre el puerto/pieza activa,
superposición del eje y el barrido del raíl, selector de items leído del proyecto y vista previa del
prefabricado como objetos de escena.

**Juego** — `build_sockets` (puertos autorizados con respaldo del AABB), `placement_rules` (§9),
`joint_health` (carga/fatiga), `local_frame` + `ride` + `vehicle_spawn` + `vehicle_runtime`
(marco local, desanclar, ir a bordo), `quality` (escala 1..10000 + rendimiento por masa).
Datos: 43 piezas de vehículo, 58 recetas, 12 combustibles, 3 manuales, minerales que faltaban,
`strengthMPa`, y `stats.affinity` migrado de entero a NOMBRE.
Diseño: `Survival/docs/VEHICULOS.md` (§1-§15).

### ⚠️ Trampas (esto es lo que costó la sesión)

- **`glClearDepth` y reversed-Z.** El preview 3D del inventario no pintaba NADA: el motor usa
  reversed-Z (`CompareOp::Greater`) y deja `glClearDepth` en **0.0**; el preview limpiaba la
  profundidad heredando ese 0 y comparaba con `GL_LESS`. Ningún fragmento puede pasar `z < 0`, y el
  clear de COLOR sí escribe → textura vacía **sin un solo error de GL**. `UIWorldPanel.cpp:73` ya
  ponía `glClearDepth(1.0)` por lo mismo. Costó cinco rondas porque el código no comprobaba NADA:
  ni compilación de shader, ni enlazado, ni completitud del FBO, ni `glGetError`.
  **Regla:** un render a textura NO debe heredar estado (scissor, máscaras, depth range, stencil,
  sample coverage, rasterizer discard, clear depth).

- **`SceneManager::getObjects()` devuelve POR VALOR.** Copia la escena entera —cada `SceneObject` con
  sus componentes— en CADA llamada. En el árbol de la jerarquía se llamaba **una vez por nodo**.
  Con un planeta cargado → `std::bad_alloc`. Usar `getObjectsMutable()` (referencia a los
  `shared_ptr`). Arreglado en `prefab_panel`, `scene_hierarchy` (×2) y `objects_panel`.

- **Referencia colgante sobre ese mismo `getObjects()`.** `const auto& o = f()[i]` NO extiende la vida
  del temporal (sí lo hace `const auto& v = f()`). Leerlo después es basura y construir un
  `std::string` de basura da `bad_alloc`. La diferencia entre las dos formas es sutil y es justo la
  que separa `ports_panel` (bien) de `prefab_panel` (mal), escritos con minutos de diferencia.

- **Dos numeraciones de afinidad bajo el mismo nombre.** `materials.json` contaba
  {1 fuego, 2 viento, 3 tierra, 4 agua, 5 vacío} y `elements.json` {fire 1, water 2, ice 3, wind 4…}.
  Además `spell_data.cpp` exigía que `affinities` fuese un **array** siendo un **objeto**, así que el
  bloque nunca corría y TODOS los elementos quedaban con `affinityIdx = 0`: cualquier hechizo solo
  casaba con cuarzo/cristal, y rubí, zafiro, esmeralda y obsidiana **no conducían nada**.
  Migrado a NOMBRE de elemento (un string no se desalinea en silencio).

- **`vSurfKind` no enlazaba.** `s_biomePipeline` empareja `simple.vert` con `biome.frag`, y el vertex
  declaraba salidas hasta la location 4 mientras el fragment espera `vSurfKind` en la 5. El programa
  no enlazaba y esa ruta se quedaba **sin pipeline**. Vale 1.0 (malla base), como `terrain.tese`.

- **`properties["building"]` ignora el `modelPath`.** Manda el objeto al pase instanciado de
  PRIMITIVAS, que dibuja un cubo. Era la razón de ver cubos donde había planchas.

- **Escalar un modelo no uniformemente NO produce la pieza, produce basura.** La caja debe salir del
  MODELO (`getModelBounds`) y las piezas se GIRAN, no se estiran. Y los modelos están centrados en el
  origen: hay que descontar el centro de sus *bounds* o los taladros no alinean.

- **El eje de la malla no se supone, se deduce.** `armor_plate` es 1.2 × 1.2 × 0.08: su eje fino es Z,
  así que sin girar es un panel DE PIE, no un suelo. Igual con la oruga y su eje largo.

- **El cero del ángulo de un `HingeConstraint` es la POSTURA DE MONTAJE.** Con una normal arbitraria
  la hoja nace a un ángulo cualquiera de su propio cero y los límites dejan de significar nada
  (medido: pedía 90° y leía 123,8°). Y dos `BodyLockWrite` sueltos hacen **assertar a Jolt** por orden
  de bloqueo: va `BodyLockMultiWrite`. El muelle por defecto del motor (2 Hz) es de suspensión, no de
  mecanismo. Y `blocked` hay que medirlo sobre una VENTANA: un mecanismo vencido tiembla, no se queda
  quieto.

- **Los props del scatter ya traen sus partes.** `CrawlerTrack` lleva sus rodillos dentro: añadir
  `road_wheel` aparte duplicaba geometría y creaba mecanismos para algo que no gira por su cuenta.

### Decisiones de diseño que conviene no re-abrir

- **Puertas, rampas, escotillas, torretas y suspensiones son MECANISMOS, no animaciones.** Una
  animación no se bloquea contra lo que estorbe, no se cae cuando la unión cede y hay que
  reautorizarla si el objeto se mueve.
- **La banda de rareza NO se guarda**: se guarda el valor 1..10000 y la banda se deriva. Guardarla
  sería volver a los cinco escalones.
- **Un vehículo no es un tipo**: es una estructura NO ANCLADA con un propulsor. Por eso un
  prefabricado no sabe si es un vehículo, y por eso el ensamblaje es el grafo de piezas de
  construcción y no un árbol aparte.
- **El vehículo MODIFICA, no SUSTITUYE**: suma su desplazamiento y su giro a lo que el jugador ya
  hace. Reinterpretar la entrada en marco local sustituiría el significado de "adelante".
- **Un prefabricado no funde piezas en una malla.** Cada pieza conserva item, collider e isla: es lo
  que permite que una puerta gire, que una suspensión ceda y que un impacto arranque un trozo.

### Abierto

- **Marco de referencia móvil**: la matemática y la colisión compuesta están; falta que el wasd y el
  controlador de personaje corran de verdad en el marco del vehículo.
- Sin tracción real (hay `vempuja` como banco de pruebas).
- `bunk_bed.glb` y `couch.glb` referenciados y ausentes.
- Dos capas de props (`pueblo`, `build`) piden humedad [0.35, 0.95] y el terreno da [0.12, 0.13].
- `getObjects()` sigue siendo una trampa para cualquier llamante nuevo.

## ✅ Hecho (no re-abrir sin motivo)

- **RHI + PSO completo.** Renderers sin GL crudo (terrain, water, fluid, ibl, escena, partículas, bloom,
  sombras). Queda: 3 compute al PSO + blits del fluido (falta `blit` en el RHI).
- **Reversed-Z + far infinito + D32F.** Depth uniforme de un guijarro a un planeta.
- **Terreno V3 (F0–F10) + estabilización (jul-2026).** Tectónica→erosión→hidrología→clima→biomas→props,
  todo de UN campo. Detalle en `docs/guides/PLAN_TERRENO_V3.md`. Cerrado esta tanda:
  - **MESO OFF por defecto** (`HARUKA_MESO=1` para desarrollarlo). El relieve de cerca lo da hoy
    `midRelief` (octava en el macro, LOD-continua), que da amplitud pero NO coherencia (es ruido, no
    erosión). Ya NO está bloqueado por estabilidad del suelo — ver §"TERRENO — PAUSADO AQUÍ".
- **UN SOLO SUELO: la superficie de referencia (2026-07-25).** `reference_surface.{h,cpp}`, GL-free (va
  en `haruka_simbase` → el DGS puede evaluar el MISMO suelo que pisa el cliente). Es el terreno
  muestreado en la **retícula de vértices del LOD de referencia**, con la misma bilineal que la malla.
  La leen Jolt, props, scripts, render y tests. Antes había TRES suelos distintos y por eso se veían
  "dos terrenos".
  - **Pin del LOD del suelo** (`LODSystem::setGroundLOD`, derivado de `kGroundSpacingM = 25 m`): dentro
    del keep-radius se dibuja EXACTAMENTE ese nivel. Sin él convivían lod 11 y 12 a <400 m, y el nivel
    dibujado dependía de la resolución de pantalla, del FOV y **de los FPS** (LOD adaptativo).
  - ⚠️ `getMaxLOD()` es un TECHO (vale 20), no el nivel que se dibuja. Usarlo daba una retícula de 6 cm
    = el analítico puntual con otro nombre.
  - **Refactor**: `cube_sphere.{h,cpp}` (Cobb + inversa, GL-free; la fórmula estaba DUPLICADA) y
    `mesoEnabled()` mudado a `planet_meso.h` (salía de una cabecera con glad).
- **Paridad CPU↔GPU (2026-07-25): mediana 0.0424 → 0.0007 m.** No había ninguna rama que discrepara: los
  dos lados evaluaban en puntos separados **1 ulp de `dir`**, que sobre la Tierra son 0.38 m de
  superficie. Arreglos: (1) el ruido reduce la coordenada en **DOUBLE** (`perlin3D(dvec3)` + su copia en
  el shader; las `vec3` delegan → una sola implementación); (2) fuera las re-normalizaciones en float de
  vectores ya unitarios (5 sitios); (3) el SSBO del campo se **COPIA** en vez de re-muestrearse
  (`PlanetFields::cell()`); (4) `pow` fraccionario → formas exactas con `sqrt`.
  ⚠️ `kGenVersion` 4 → 8: **cualquier** cambio de generación lo sube. Olvidarlo hizo que un test saltara
  de 0.6 cm a 3.4 m — parecía regresión, era la caché sirviendo el mundo anterior.
- **"Me caigo al girar / collider falso" ARREGLADO (2026-07-25).** Eran TRES fallos encadenados:
  1. **La cola del streaming se TIRABA en cada recompute**: se mandaba solo `chunksToLoad` (el DIFF) y
     `setDesiredChunks` REEMPLAZA la lista → un chunk pedido y no generado desaparecía y, como luego
     salía en `chunksToKeep`, no volvía a entrar NUNCA (medido: 191 hojas sin generar con `pending=0`).
     Fix: mandar `keep ∪ load`.
  2. **Un hueco tumbaba la CARA ENTERA**: `emitSubtree` solo desciende si las 4 hijas se cubren enteras
     → el draw set caía a la RAÍZ (lod 0) y la colisión con él (~90 m por encima del terreno fino que SÍ
     estaba en GPU). Se cura al quitar los huérfanos.
  3. **La cobertura base no cabía**: `minLOD` 4 = el planeta ENTERO a lod 4 = 1536 chunks (incluido lo
     de detrás del horizonte) → caché 1276/768 MB en thrash. Fix: **`minLOD = 2`** (96 chunks). El suelo
     de LOD es COBERTURA, no detalle. ⚠️ Subir a 3 (384) si desde ÓRBITA se ve basto.
  - **+ keep-radius** (`LODSystem::setKeepRadius`, 512 m): se refina alrededor del jugador **mires donde
    mires** (override del frustum Y del horizonte; el guard-band de 12° es un halo del frustum y no cubre
    lo que tienes debajo ni a la espalda). **+ `meshHeightKmAt` toma `dir` en DOUBLE** (en float, 6371 km
    solo resuelven ~0.5 m → 6.4 cm de error sobre pendiente).
  - **Medido**: draw set 9 chunks (6 raíces) → el cut completo · LOD bajo el jugador 0 → 12 · suelo
    813.350 m (falso) → 723.233 (real) · divergencia 90.117 → **0.000 m** · caché 1276/768 → 231/768.
  - ⚠️ **`validateLOD` NO detecta esto**: con el draw set colapsado decía `OK, holes=0, overlaps=0` (las
    6 raíces cubren la esfera). Valida topología, no detalle. Por eso el bug sobrevivió a toda la suite.
- **Caché de disco ON por defecto** (`HARUKA_DISKCACHE=0` la apaga). Su motivo para estar apagada ("el
  LOD no se asienta") era el mismo bug de la cola huerfanada. ⚠️ El meso NO está en `kGenVersion` (es
  interruptor de runtime) → la caché va en **directorio por variante** (`cache/terrain/base` vs
  `.../meso`), o un run con `HARUKA_MESO=1` envenenaría la caché de los runs normales.
- **Tests nuevos del suelo**: `./haruka_tests giro` (gira 360° y asevera: suelo bajo el jugador ≤0.5 m,
  **suelo bajo los PROPS** —anillo de 16 puntos a 150/340 m, umbral 1 m—, se dibuja malla fina no la
  raíz, y dibujado == residente) · `./haruka_tests vuelo` (sube 30 m → 30 km; en la banda jugable ≤200 m
  el suelo no se mueve). El del ANILLO es el que ve los "dos terrenos": el jugador se corrige CADA FRAME
  y el prop solo al detectar deriva, así que el fallo se ve a 150-340 m, no bajo los pies.
  - **Estancamiento de LOD ARREGLADO**: la cascada contaba solo chunks subidos a GPU → se quedaba gruesa.
    Fix: cuenta también los EN CACHÉ (`ChunkCache::snapshotHashes`), gateado por holgura de memoria.
  - **Colisión == render**: `meshHeightKmAt` replica el morph CDLOD → el suelo ya no queda "por debajo".
  - Test guardián `./haruka_tests earthdiag` (gap malla↔analítico determinista).
- **Props por prototipos + instancing.** Índice + matriz + tinte; `GPUInstancing` al PSO.
- **Construcción F1** (ver §2): núcleo de colocación GL-free + validado + preview/selección en juego.
- **Edificios/imperios/ciudades DESDE ARCHIVOS (2026-07-26, ver §2).** `buildings/materials.json` +
  `buildings/roles/` + `empires/` + `cities/` → `BuildingLibrary`. Añadir un imperio ya no recompila.
  El caparazón sigue procedural y el layout en el core: a datos van los markers de control, no la
  generación. Tests `survival_buildings` (177 OK) — comprueban que los datos MANDAN, no que se parseen.
- **Panel de MUNDO (F3 / `world`)**: estructura por servidor → zona → grupos, lo unido como padre con (N).
- **Perf + memoria.** Frame CPU-bound domado; vigilante de memoria (caché sobre RAM total, no libre).
- **Herramientas.** `SURVIVAL_SPAWN=lat,lon` · `HARUKA_PROF_LOG=N` · consola `chunkmem`/`terrainq`.


---

# Detalle por sistema

### 1. Estilo: CEL-SHADING (anime frondoso, Genshin/SAO) — **antes de producir más arte**
DIRECCIÓN CERRADA (2026-07-20): **mood cálido-aventura con crudeza mística** (luz cálida, sombra FRÍA y algo
desaturada) · **firma = hierba/viento + cielos dramáticos + atmósfera del planeta EN CONJUNTO** · biomas con
paleta propia = lo que lo hace único (Genshin/SAO son mundos cerrados). Tablero de arte publicado (artifact).
- **v1 HECHO (2026-07-20)**: pase de **cel SUAVE + rim-light** en `final.frag` (y espejo en `construction_inst.frag`):
  terminador suave (no duro), sombra fría, rim fresnel frío, specular toon en mancha, luna suavizada. Compila +
  shaders validan. ⚠️ SIN verificar en juego → **ajustar valores con el usuario** (umbrales del terminador, color
  de sombra/rim, potencia del rim).
- **FOLLAJE v1 HECHO (2026-07-20)**: la vegetación (árboles/arbustos/hierba) la dibuja `resource_prop_renderer`
  con `prop.vert`/`prop.frag` (NO final.frag). Metí ahí: (1) **toon** cel-suave + rim frío (mismo idioma que la
  escena), (2) **follaje TRANSLÚCIDO** — las HOJAS (verde) brillan a contraluz (SSS barato), (3) **viento** en
  `prop.vert` (ondeo procedural solo de hojas, más en lo alto, fase por prop; `u_time` desde el renderer). Compila
  + glslangValidator OK. ⚠️ La pasada de SOMBRA (`prop_depth.vert`) NO ondea → sombras no siguen el vaivén (menor).
  Sin verificar en juego → **tunear** con el usuario (amplitud viento, fuerza translucidez, sombra fría).
- **HIERBA DENSA v1 HECHO (2026-07-20)**: (1) `makeGrassTuft` reescrito FRONDOSO (16-27 briznas, más altas/anchas,
  curvadas, punta más clara con el verde dominante → sigue siendo "hoja" para el shader); (2) en `resource_scatter`
  la rama de hierba emite un RACIMO (4-6 matas extra jittereadas por celda) **solo a <34 m** de la cámara (carpeta
  densa donde se ve; lejos = 1 mata, sub-píxel → sin gastar presupuesto). Toda la hierba hereda el toon+viento+
  translucidez del prop renderer. Compila. ⚠️ Sin verificar en juego → tunear (nº extra, radio 34 m, densidad con
  `foliage`); ⚠️ vigilar que el racimo cercano no se coma el cap `maxProps` (si los árboles clarean, subir el cap).
- **TOON DEL TERRENO HECHO (2026-07-20)**: `planet.frag` pasa de `ambient+0.7*ndl+shadow` a cel SUAVE + sombra
  FRÍA (mismos valores que final/prop), manteniendo shadow map (PCF), luna y niebla; sigue MATE (sin spec).
  Valida a SPIR-V. Ahora TODO el mundo comparte el idioma toon: escena + piezas instanciadas + props/follaje +
  hierba + terreno. ⚠️ Sin verificar en juego → tunear con el usuario.
- **BRUMA cálida HECHA (2026-07-20)**: `FOG_COLOR` de planet.frag y prop.frag pasa de gris dieselpunk a
  `mix(vec3(0.66,0.78,0.90), sunLightColor, 0.35)` → bruma anime que se calienta con el sol (hora del día). Validan.
- **CIELO: NUBES "REALES" — sistema de clima por FASES (2026-07-20)**. `sky.frag`:
  - **Fase 1 (volumen+movimiento) HECHA**: 2 capas a distinta escala/velocidad (parallax → profundidad, no pegote),
    auto-sombra hacia el sol (base más oscura), remap "puffy", deriva con el viento. `u_time` añadido a `SkyParams`
    (reusé el `_pad`, sin crecer el UBO; se rellena en application_render con un reloj steady_clock).
  - **Fase 2 (ciclo del planeta) HECHA**: `cloudiness` por `fbm(u_time*lento)` → despejado ↔ cubierto (frentes).
  - **Fase 2b (CINE) HECHA**: `cloudField` con DOMAIN WARP (formas billowy) + erosión; auto-sombra en 3 pasos hacia
    el sol (Beer-Lambert → gradiente luz/sombra 3D); **campo de MASA** de baja frecuencia → las nubes ESCALAN de
    tamaño por zonas (cúmulos grandes/despejado/puffs); SILVER-LINING a contraluz. Palancas en el bloque.
  - **Fase 3 (según CLIMA/humedad) HECHA**: `SkyParams` crecido a 128 B (+`vec4 weather`); se muestrea `humidity`/`tempC`
    en la cámara (`sampleSurface`) → cobertura regional (húmedo=cubierto, desierto despejado).
  - **Fase 4 (LLUVIA) HECHA**: cuando muy cubierto (ciclo+humedad) y no hiela → cielo overcast/gris + **pase de LLUVIA
    de pantalla** (`rain.vert/frag`, fullscreen sobre el composite, blend, 2 capas de gotas con viento). Comando
    `rain <0-1|auto>` (override para probar; `m_rainOverride`). PENDIENTE: suelo MOJADO (specular/oscurecer) + charcos
    + nieve (si frío) + salpicaduras; que el pase reaccione al viento real; y que la nube que da lluvia case en pantalla.
- **PALETA/ACORDE POR BIOMA HECHO (2026-07-20)**: `planet.frag` tiñe la LUZ (0.35) y la BRUMA (0.5) con un acorde
  derivado del clima ya calculado (`tempC`/`humidity`): eje temperatura frío-azul↔cálido-dorado + humedad
  seco-polvo↔verde-lush. Sutil, no recolorea el albedo. Valida. Solo TERRENO (props no muestrean clima → paso aparte).
- SIGUIENTE: **bloom + color grade** (el "glow" anime) → **agua TOON** (water_renderer) → nubes en movimiento
  (u_time en SkyParams) → acorde en props → contorno solo en personajes.

### 2. Mundo habitado: CONSTRUCCIÓN + CAMINOS + asentamientos
Plan: `docs/guides/PLAN_CONSTRUCCION.md`. Estado F1 hecho (colocar/validar/preview una pieza). Siguiente:

- **✅ ARQUITECTURA — construcción SACADA de físicas (2026-07-19).** `construction.{h,cpp}` movido a
  `src/Haruka/Game/Construction/` y a su **propia lib GL-free `HarukaConstruction`** (PIC), fuera de `HarukaPhysics`.
  No es física: es **validación** determinista (para el DGS). La linkan `HarukaEngine` y `haruka_simbase`.
  Verificado GL-free (`nm` sin GL/SDL) + 6/6 tests. Include: `"Game/Construction/Construction.h"`.
- **Kit de PIEZAS**: beams (vigas), paredes, suelo/techo, remates… Kit modular con SOCKETS/puntos de
  anclaje (no modelar 100 paredes: combinar ~15 piezas). AABB real del `.glb` para la colisión (hecho en F1b-3).
- **F2 — PREFABS + FIJACIONES.** Además de beams sueltos, colocar un **suelo/estructura COMPLETO pre-hecho de
  beams** como UNA pieza (prefab = mini-grafo ya ensamblado, un solo placement). **Clavos/tornillos** = las
  ARISTAS del grafo de anclaje que unen piezas (romperlas propaga carga → colapso); el prefab trae sus aristas
  internas resueltas. ⚠️ Render de piezas hoy **ESTÁTICO** (1 SceneObject/pieza, por-objeto); un prefab de N
  beams NO pueden ser N draws → **instancing/malla compuesta** por estructura (ver punto de instancing abajo).
  - **F2a HECHO (2026-07-19)**: grafo de anclaje en `ConstructionState` (fijaciones=aristas, `isSupported` por
    BFS al suelo, `structureComponent`, `relabelStructures`). GL-free, determinista. Es la base de F3 (cortar
    aristas → recomputar soporte → cae lo no soportado) y de agrupar/mover estructuras.
  - **Catálogo DATA-DRIVEN desde items HECHO (2026-07-19)**: las piezas salen del `ItemRegistry` (item con tag
    `construccion` + modelo `.glb`); `typeId` estable por orden de id. items.json: foundation/block_stone/table_wood.
  - **Reglas "sobre qué" HECHO (2026-07-19)**: `PieceType.supports` (terreno/pieza) + `needsFlat` → `validate`
    da `WrongSupport`/`TooSteep`. Reglas desde tags del item (`apilable`, `llano`). 17/17 tests.
  - **Sockets/SNAP (b) HECHO (2026-07-19)**: sockets derivados del AABB (cara arriba + 4 lados); la pieza
    engancha al socket más cercano a la mira (`kSnapRadius`). Cliente-only (snap→validar); el DGS no ve sockets.
    PENDIENTE: (a) override de sockets por pieza (`.glb`/item) para piezas no-caja o semánticas.
- **TERRENO = HERRAMIENTA APARTE (decisión 2026-07-19), no auto-deform.** Las piezas SOLO se apoyan (quité el
  rechazo por penetración del core: `PenetratesTerrain`/`kPenetrateTol` fuera). El relieve se moldea con una
  herramienta de terreno en modo build (nivelar/subir/bajar/**roller** para tierra) que reusa el `DeformationField`
  (mismo que la tecla G): `app->editTerrain`/`levelTerrain`/`levelTerrainBox`. Los brushes son estado del mundo
  (se guardan) y `DeformationField` es GL-free → el DGS valida contra el mismo terreno deformado.
  - **HECHO (2026-07-19)**: herramienta de terreno cableada en modo build. **F** alterna pieza↔terreno; en
    terreno **C** cicla nivelar/subir/bajar y **B** aplica bajo la mira (`app->levelTerrain`/`editTerrain`).
    PENDIENTE: radio del pincel por RUEDA (hoy fijo 3 m) y el **roller** (va con la clase ROAD).
- **DOS MODOS de colocación HECHO (2026-07-19)** (herramienta cíclica con **F**: pieza → terreno → camino):
  1. **Básico**: un punto → coloca la pieza (con snap a sockets + preview verde/rojo).
  2. **Puntos de referencia (Path)**: **B** marca puntos; entre dos puntos coloca una HILERA de la pieza
     seleccionada a lo largo del tramo (proyectada al suelo, sigue el relieve); encadena **dobleces**. Reusa
     `validateBatch`/`addBatch`. PENDIENTE: **yaw** (alinear la pieza con la dirección del tramo — hoy +Y
     radial, sin girar), curva suave (spline en vez de polilínea) y **escaleras** (escalonar la altura).
- **ROADS / TRACK** (clase aparte). **Base HECHA (2026-07-19)**: `Survival/scripts/roads.{h,cpp}` — `RoadSystem`
  con API `createRoad(waypoints, tipo, material)` REUTILIZABLE por el generador; aplana el terreno a lo largo del
  trazado (`levelTerrainBox` por tramo, anchura por tipo). Comando CLI `road start|mark|build <tipo>|list`. **4
  tipos**: principal 12 / secundaria 8 / urbana 6 / general 5 m. PENDIENTE: superficie/visual de la vía (hoy solo
  aplana), **roller/apisonadora** para tierra, spline suave (sigue valles/collados), y que el GENERADOR lo invoque.
- **Asentamientos por IMPERIO**. **HECHO (2026-07-19)**: (paso 1) generador de EDIFICIOS por MATERIAL + estilo de
  imperio (`building_gen`): lista de materiales, markers por imperio (materiales/formas de tejado/tamaños-plantas
  normales), forma procedural por semilla; CLI `building [imperio] [seed]`. (paso 2) generador de CIUDADES
  (`city_gen`): un imperio → rejilla de parcelas + cruz de calles (`RoadSystem`); CLI `city [imperio] [seed] [grid]`.
  Items con esquema de tallas/variantes/bulk/proc.
  **(2026-07-26) TODO ESO SALE YA DE ARCHIVOS**, no de tablas en el .cpp: `assets/data/buildings/materials.json`
  (color + la PIEZA con la que se teje), `buildings/roles/*.json` (el PROGRAMA: huella, plantas, ritmo de huecos,
  fixtures), `empires/*.json` (el ESTILO: materiales por id, formas de tejado, proporciones, tallas) y
  `cities/*.json` (el TRAZADO: mezcla de roles con peso, clase/anchura de calle, avenidas cada N, densidad).
  Cargados por `BuildingLibrary` (`scripts/data/building_data.{h,cpp}`), que VALIDA y lo canta por log. CLI
  `building [imperio] [seed] [rol]` · `city [imperio] [seed] [grid] [plano]` (+ `building styles|roles`,
  `city plans`). Tests `survival_buildings` (159 OK): comprueban que los datos MANDAN, no que se parseen.
  PENDIENTE: **el usuario hace los modelos base de casa por ROL** (van en los huecos como fixtures);
  instancing de edificios a escala; mallas procedurales de items naturales (proc).
- **PANEL DE MUNDO (debug) HECHO (2026-07-26)**: `Survival/scripts/ui/world_debug.{h,cpp}`, arriba a la
  derecha, **F3** o consola `world`. Árbol **SERVIDOR → ZONA → grupos** con la regla del autor: lo que está
  UNIDO sale como **PADRE con (N)** — `city7_1_0 (487)` y dentro `muro 3 (96)` / `losa 0 (12)` / `tejado (30)`;
  las piezas del jugador se agrupan por `Piece::structureId` (componentes conexas del grafo de fijaciones).
  ⚠️ El cliente **no puede enumerar las zonas del DGS** (`ZoneHandle` es opaco): muestra el nodo conectado
  (`Network::serverLabel()`) y la partición en zonas que calcula ÉL (250 m/1 km/4 km) — lo dice en el panel.
  Se reconstruye a **2 Hz**, no por frame (recorrer 25 000 objetos con consultas JSON por frame es el coste
  que se quitó del bucle de dibujo). PENDIENTE: que el DGS exponga la propiedad de zonas (entonces el árbol
  deja de ser una estimación); recursos (scatter procedural) no salen porque no son SceneObjects.
- **BUG ARREGLADO (2026-07-26) — el vidrio de las ventanas era del TEJADO**: nacía sin `segId` y la pasada
  final (la que adopta lo suelto como tejado) se lo quedaba → romper el tejado borraba las ventanas del
  edificio ENTERO y cada cristal registraba una caja de colisión en un vano que debe poder cruzarse. Ahora va
  con el `segId` de SU muro + `BuildingPart::kind` (muro/losa/tejado, prop `bkind`) para poder nombrar la
  parte. Test `parentesco` en `survival_buildings` (177 OK); comprobado que falla si se revierte.
- **Rotura estructural (F3) HECHO (2026-07-19)**: `breakPiece(id)` → colapso en cascada de lo no soportado;
  `setProtected` = zona irrompible + ancla del mundo. Cliente: tecla **X** rompe la pieza apuntada. 23/23 tests.
  PENDIENTE: rotura por FUERZA (Jolt, cuando la carga supera `breakThreshold` → constraints rompibles / islas
  rígidas). Ver [[jolt-fisica]] Fase 4 y `PLAN_CONSTRUCCION.md`. Hoy el disparador es manual; falta el físico.
- **Prefabs (colocación por lote) HECHO (2026-07-19)**: core `validateBatch`/`addBatch`; cliente tecla **Z**
  coloca un suelo 3×3 de la pieza seleccionada de una. 29/29 tests. Hoy 1 SceneObject por parte.
- **Instancing de piezas — IMPLEMENTADO (2026-07-19), FALTA VERIFICAR EN JUEGO.** Pase instanciado: los
  SceneObjects con prop `construction` se acumulan por modelo `.glb` y se dibujan con `GPUInstancing` (1 draw
  por modelo) en el MISMO render pass/depth que la escena. Shaders nuevos `construction_inst.vert/.frag`
  (fork de simple.vert/final.frag: model+color por instancia, misma luz y UBO per-frame). PSO `m_constInstPSO`
  (binding0=Vertex pos/normal, binding1=instancias vía `appendInstanceLayout`). `Model::drawInstancedRHI`.
  ⚠️ NO verificable headless → probar en juego (ver notas). Riesgos: offset de posición (origin-shift),
  luz distinta, o el fantasma de preview (también lleva prop construction → se instancia, con su tinte).

### 3. SISTEMA DE CLIMA — CERRADO A→E (2026-07-25/26). Falta VALIDARLO EN JUEGO

**El bug que reportó el autor** ("la lluvia sale donde sea, no es lluvia que cae de las nubes") tenía
DOS causas independientes, y las dos están arregladas:
1. **La lluvia y las nubes eran dos relojes distintos.** La CPU decidía la lluvia con
   `0.5+0.5·sin(t·0.05)` y `sky.frag` decidía SUS nubes con `fbm(t·0.008)`. No hay motivo por el que
   dos fórmulas así coincidan, y no coincidían: llovía con cielo despejado y salían nubarrones secos.
2. **La lluvia era un filtro de pantalla**, no lluvia. `rain.vert/frag` pintaba rayas sobre la imagen
   ya compuesta: sin profundidad ni posición → caía dentro de las cuevas, tras los muros y bajo los
   tejados.

- **✅ FASE A — el clima lo posee el MUNDO** (`core/weather_system.{h,cpp}`, GL-free, en
  `haruka_simbase` como la superficie de referencia → el DGS puede evaluarlo). 14 frentes recorren el
  planeta (cada uno gira sobre su propio eje, radios 0.25–0.72 rad); la cobertura en un punto es la
  suma de los que lo tapan, modulada por la humedad del CAMPO. **Función pura de (seed, tiempo,
  dirección)**: sin estado acumulado → dos clientes y el servidor ven la misma tormenta compartiendo
  solo el reloj (`PlanetarySystem::simulationTime()`, el mismo que las órbitas de Kepler).
  - **La precipitación SALE de la cobertura** (`smoothstep(kPrecipCover=0.62, 0.94, cover)`): sin nube
    encima da exactamente 0. Es un invariante del sistema, no un ajuste, y tiene test.
  - Lluvia o NIEVE según la temperatura del campo (`kSnowTempC = 1 °C`).
  - Consola: `weather [escala]` (estado aquí + acelerar los frentes) · `rain <0-1|auto>` sigue valiendo,
    y ahora el override sube TAMBIÉN la nube que lo justifica (si no, reintroducía el bug a mano).
- **✅ FASE B — la precipitación existe en el MUNDO** (`renderer/precipitation_renderer.{h,cpp}` +
  `precip.vert/frag`). Gotas y copos son GEOMETRÍA dentro del pase de escena, con el depth del mundo:
  lo que está delante las tapa. Sin buffers ni trabajo de CPU por frame — la posición de cada gota sale
  de un hash de `gl_VertexID`, y la rejilla se ENVUELVE alrededor del observador anclada al mundo (el
  módulo se hace en DOUBLE en CPU: a 6.4e6 m un float no tiene esa fracción y la lluvia se quedaría
  pegada al jugador). El pase fullscreen de lluvia se ha ELIMINADO.
  - La NIEVE es la misma precipitación con otra forma/velocidad/deriva (copo lento que el viento
    arrastra ×0.9; la gota, ×0.35).
  - ⚠️ **Ancho mínimo de ~1.4 px**: una gota real es sub-píxel y NO se rasteriza (medido: 0 píxeles).
    El tamaño en mundo se sube al que ocupa ~1.4 px a esa distancia → deja de depender de la resolución.
  - ⚠️ Dos trampas que costaron el primer intento, ambas comentadas en el código: el UBO per-frame
    declara **`view` ANTES que `projection`** (al revés compila pero no dibuja nada), y
    `glClear(GL_DEPTH_BUFFER_BIT)` **obedece a `glDepthMask`** (el PSO lo deja en false → el clear del
    test no escribía y medía dos veces el mismo caso).
- **✅ VIENTO ÚNICO**: un solo vector del clima mueve las nubes (`sky.frag`), inclina la precipitación
  y ondea el follaje (`prop.vert`, que además ondea HACIA el viento en vez de en ejes fijos).
- **✅ Fuera la nieve por TEMPERATURA del terreno** (`planet.frag`): el suelo no cambia de material
  porque haga frío. La nieve pasa a ser una CAPA que se acumula encima (fase D).
- **Tests**: `./haruka_tests weather` (frentes deterministas + "sin nube no llueve" + los frentes se
  mueven + otra seed = otro clima) · `./haruka_tests precip` (PÍXELES: la lluvia se dibuja Y la geometría
  delante la oculta — la propiedad que el pase de pantalla no podía tener).

- **✅ FASE C — MÁSCARA DE EXPOSICIÓN AL CIELO** (pase ortográfico CENITAL, ±48 m a 1024² = 9.4 cm/téxel).
  Es el shadow map con la "luz" en el cénit: dice qué tienes ENCIMA. Reusa el hook `onRenderShadow` del
  juego (props, edificios, piezas), así que no hay casters nuevos que registrar, y solo se dibuja cuando
  precipita o el suelo sigue mojado. **No es el shadow map del sol**: la sombra viaja durante el día, la
  zona cubierta no — por eso son dos máscaras y no una.
  - **No llueve bajo cubierto**, y se decide POR GOTA (`precip.vert` la muestrea): en el borde de un
    alero llueve fuera y no dentro, en la misma imagen. Un interruptor global no puede hacer eso.
  - **El suelo se moja con silueta SECA bajo cualquier collider** (`planet.frag`): oscurecer + saturar
    (el 80 % del efecto), especular + fresnel del agua, y CHARCOS donde el agua puede quedarse (llano +
    `flow` del campo hidrológico). PCF 3×3 en la máscara → el borde de lo seco es difuso, no un recorte.
  - **Salpicaduras** (anillos que se abren) solo mientras CAE, solo a cielo abierto y solo cerca (a 40 m
    un anillo de 20 cm es sub-píxel y solo daría aliasing).
  - **El mojado se INTEGRA** (`Application::m_groundWetness`): ~30 s de chaparrón para empaparse, ~4 min
    para secarse. Por eso el suelo sigue oscuro y brillante un rato después de escampar, en vez de
    apagarse con la última gota. Cuando exista `GroundLayer` será un canal suyo.
  - Fuera del alcance de la máscara se asume EXPUESTO (el mundo es cielo abierto; el error se va a donde
    no se mira de cerca).
  - ⚠️ Trampa nueva: el bloque UBO debe declararse **IDÉNTICO** en vértice y fragmento — añadirlo solo en
    uno da "definitions of uniform block do not match" **al LINKAR**, no al compilar, y el pase queda mudo.
  - **Test**: dentro de `./haruka_tests drawn` — seco 79.1 → mojado 48.6 → mojado BAJO CUBIERTO 64.1
    (vuelve hacia seco). Y en `precip`: 0 px bajo techo · 13367 px a cielo abierto.
- **✅ FASE D — LA CAPA GRANULAR con MATERIA + HUELLAS** (`core/ground_layer.{h,cpp}` GL-free +
  `renderer/ground_stamp_renderer` + `ground_stamp.vert/frag`).
  - **La nieve es una CAPA, no un bioma**: se acumula ENCIMA de lo que haya (tierra, hierba, roca) y
    cuaja según (a) la máscara CENITAL —bajo el alero no nieva, igual que no llueve—, (b) la PENDIENTE
    (en la pared resbala) y (c) un ruido de borde para que la línea no sea un recorte. `m_snowAccum`
    se integra: cuaja nevando y **FUNDE con la temperatura** — no es "hace frío ⇒ suelo blanco".
  - **La MATERIA gobierna el comportamiento**, y es la feature: nieve (huella profunda y persistente,
    te hundes 14 cm y andas al 62 %), arena (huella somera que se DESMORONA en ~35 s), barro (queda y
    brilla), ceniza. Vida, curva de desvanecido, hundimiento y agarre salen del material.
  - **Las huellas son una LISTA acotada de pisadas**, no una retícula persistente: cada frame se
    re-proyectan en una ventana cenital de ±24 m. Eso elimina de raíz el scroll toroidal (desplazar el
    contenido de la textura al moverse) y hace que re-centrar sea gratis. Tope de 384 pisadas ≈ 290 m
    de rastro: es un rastro, no un historial.
  - **La huella se ve por su SOMBRA, no por su color**: sobre nieve blanca no hay contraste de albedo.
    El pase escribe *hundido* (R) y *reborde levantado* (G) — el material desplazado tiene que ir a
    algún sitio — y `planet.frag` perturba la NORMAL con su gradiente. Blend ADITIVO: pisar dos veces
    el mismo sitio hunde más (con alfa, la pisada nueva sustituiría a la vieja).
  - **Se NOTA al andar**: `Character::getGroundSpeedFactor/getGroundSink`. El factor se aplica dentro
    de `getSpeed()` para que lo respeten todos los caminos (andar/correr/agachado) sin poder olvidarse.
    El jugador estampa **por ZANCADA** (0.85 m), no por frame — si no, sale una banda continua.
  - ⚠️ **NO va sobre `DeformationField`**, y la nota vieja que decía lo contrario era un error caro:
    sus brochas invalidan y regeneran chunks (rebuild por pisada) y moverían la SUPERFICIE DE
    REFERENCIA, el invariante cerrado a 6 mm. La capa va POR ENCIMA: albedo+normal en el shader y un
    ESCALAR de hundimiento para el controlador. Hundirse 8 cm no exige que el suelo baje 8 cm.
  - **Test**: `./haruka_tests huellas` — la materia manda (a media vida: nieve 0.88 vs arena 0.25),
    cola acotada, la pisada marca dentro de su radio y NO fuera, `update()` retira lo caducado.

  - **ARENA (2026-07-25)**: la segunda capa, y NO depende del clima del día — el desierto es de arena
    llueva o no. Sale de la ARIDEZ del campo (`humidity`, mismos umbrales 0.08–0.26 en shader y CPU) y
    de la ORILLA, ambas limitadas por la pendiente (en la pared no se sostiene un manto suelto). La
    nieve, si la hay, manda encima. `PlanetarySystem::groundCoverAt()` es la versión CPU de lo que
    `planet.frag` calcula por píxel: **tienen que decidir lo mismo**, o dejarías huella donde no se ve
    capa. La huella en arena es AL REVÉS que en nieve: el hueco saca material húmedo de debajo (más
    OSCURO) y el reborde es arena seca removida (más CLARO); y el manto suelto tiene rizos de viento
    que la pisada BORRA — por eso una huella en duna se lee tan bien.
  - ⚠️ **Bug que cazó el test (2026-07-25)**: `update()` tiraba huellas caducadas SOLO por el frente
    de la cola, asumiendo que caducan en orden de llegada. Con dos materiales es FALSO (arena 35 s vs
    nieve 180 s): al cruzar de la duna a la nieve, las de arena muertas quedaban atrapadas detrás de
    una de nieve viva, seguían proyectándose cada frame y ocupaban sitio en la cola acotada.

**Lo que queda:**
1. **VALIDARLO EN JUEGO** — nada de esto se ha visto jugando; qué mirar, en §0. Mandos: `weather
   [escala]` (estado aquí + acelerar los frentes) y `rain <0-1|auto>`.
2. **Los PROPS no se mojan ni se cubren de nieve** (solo el terreno): misma `u_skyMask`, falta
   cablearla en `prop.frag`. Es lo que más se va a notar tras una lluvia — un árbol seco en un bosque
   empapado canta.
3. **Que el clima se OIGA** (lluvia/viento por bioma; la propagación de sonido ya existe) y que afecte
   a la jugabilidad más allá de la capa (visibilidad, agarre, temperatura del jugador).
4. **Frentes en el HUD/minimapa y sincronía con el DGS** (el estado ya es replicable: seed + reloj).

### 4. SPELLCASTING + IDIOMA ANTIGUO — gramática, manifestación y LENGUA hechas (2026-07-25/26)

**Decisiones del autor (2026-07-25)**: la gramática llega a **raíz + MODIFICADOR + forma** (sin
objetivo ni condicionales, de momento) y la canalización se queda **instantánea** (tier por ruedita).

- **✅ LA GRAMÁTICA** (`assets/data/magic/language/modifiers.json` + `SpellData::modifierByPrefix` + el parser de
  `SpellSystem::resolve`). Un modificador es un INFIJO entre la raíz y el sufijo: `kaer·ul·ith` =
  saeta de fuego INTENSA. Se encadenan (hasta 4) y sus efectos se ACUMULAN por producto.
  - 3 ejes, uno por pregunta que el jugador se hace: **intensidad** (menor/mayor/supremo), **alcance**
    (cerca/lejos), **duración** (breve/duradero) y **área** (amplio/preciso). 9 infijos.
  - **Regla de diseño: si un infijo no cambia un NÚMERO, no debe existir.** Nada decorativo. Por eso
    `ResolvedCast` gana `rangeMult` y `durationMult`, ejes que antes no tenían dónde vivir.
  - **11 elementos × 19 formas × (9+1) = 2090 hechizos** con un solo infijo, y se encadenan.
  - **Lectura inequívoca**: gana el infijo MÁS LARGO (`ulrak` = supremo, no `ul` + basura). Sin eso,
    un hechizo supremo saldría torcido en silencio.
  - **La GLOSA** (`ResolvedCast::gloss` = "fire · mayor · lejos · bola") se muestra al lanzar: un
    idioma que no te enseña cómo te ha entendido no se puede aprender jugando.
  - ⚠️ **La precisión se mide contra lo NO reconocido**, no contra el largo de la palabra: si no,
    encadenar modificadores (palabras legítimamente largas) penalizaría igual que hablar mal — la
    gramática castigaría usarla. Tiene test.
  - El **vocabulario** crece solo: 2101 palabras (raíz, raíz+forma y raíz+UN modificador+forma). Se
    para en un modificador a propósito: con dos pasaría a ~17.000, y eso solo tenía sentido cuando
    alimentaba a un reconocedor de voz (ahora retirado, ver abajo). Hoy sirve de glosario.
- **✅ LA MANIFESTACIÓN** (`abilities/spell_manifest.{h,cpp}`). Había 19 formas y **solo se
  manifestaba una**: todo se mapeaba a `Motion{Saeta,Lanza,Bola,Serpenteante}` y salía un proyectil,
  así que un MURO de fuego volaba como una flecha y el domo, la niebla, el meteorito, el orbital, la
  cadena y el parpadeo hacían exactamente lo mismo. Ahora el `kind` de la forma decide QUÉ aparece:
  - **instantáneas**: proyectil (con el abanico de la ley L3) · multi (enjambre) · cono (ráfaga) ·
    caida (meteorito que nace ARRIBA y cae) · area (golpe inmediato con caída por distancia) ·
    cadena (salta perdiendo fuerza) · utilidad (parpadeo = blink real).
  - **persistentes** (`SpellField`): estatico (muro) · zona (niebla/domo) · orbita · **vortice**. Son los que hacen
    que el eje de DURACIÓN signifique algo — sin campos que duren, "duradero" no multiplica nada.
    Se dibujan con PARTÍCULAS (encaja con el toon, cuesta poco, no hay que inventar geometría).
  - `strike()` está factorizado: el área y la cadena pegan EXACTAMENTE como el proyectil (daño por
    zonas + effects + reacciones). Si no, el mismo elemento reaccionaría distinto según la forma.
  - El pulso de daño de los campos va a 4 Hz, no por frame: atarlo al framerate haría que pegara el
    triple a 180 fps que a 60.
  - **TORNADO DE VERDAD (2026-07-26)**: `torbellino`/`tornado` eran `kind:"area"` = un golpe
    instantáneo con nombre bonito. Ahora `vortice`: **persiste, AVANZA y ARRASTRA** hacia su eje con
    componente hacia ARRIBA — lo que define un tornado no es que empuje, es que te LEVANTA mientras
    te traga. El arrastre va por FRAME (no en el pulso de 4 Hz): una succión a tirones se sentiría
    como empujones. Se dibuja como columna en espiral que se estrecha abajo, no como un anillo.
- **✅ Tests**: `Survival/tests/test_language.cpp` → `./build/bin/survival_tests assets/data/magic/language/`
  (**53 OK**; `ctest` lo lanza solo). Cubre: los infijos mueven los números · se encadenan (producto, no "el último gana") ·
  el más largo gana · decir de más tuerce pero no falla · encadenar NO penaliza · la glosa · el
  vocabulario · **que TODA forma de `forms.json` tenga manifestación** (`spell_kinds.h`) — el fallo
  silencioso de añadir un `kind` nuevo al dato y que caiga al proyectil por defecto — y la LENGUA
  (frase completa, caso, tiempo, imperativo, negación, pregunta, y que el elemento sea la MISMA
  palabra al hablar que al conjurar; si eso falla, hay dos idiomas y el lore se cae).
- **✅ EL IDIOMA ES UNA LENGUA, no un teclado (2026-07-26, petición del autor)**
  (`abilities/language.{h,cpp}` + `magic/language/{lexicon,grammar}.json`). Hasta aquí solo servía
  para dar órdenes al mundo: con eso no se lee un grimorio, ni una lápida, ni habla un NPC.
  - **LA IDEA QUE LO SOSTIENE: las piezas se comparten.** Las raíces de elemento SON los sustantivos
    (`kaer` = fuego, se conjure o no) y los modificadores SON los adjetivos (`ul` = grande). Se leen
    de `SpellData`, **no se copian**: añadir un elemento da un sustantivo el mismo día. Duplicarlos
    sería garantizar que un día digan cosas distintas.
  - **Consecuencia de lore, hecha código**: conjurar es hablar la lengua en IMPERATIVO con el verbo
    ELIDIDO. Por eso `kaeruloro` no lleva caso ni tiempo: no es una frase *sobre* el fuego, es una
    orden *al* fuego. `ParsedPhrase::isIncantation` distingue las dos cosas.
  - Aglutinante y **SOV**: casos por sufijo (`-ka` sujeto · `-ta` objeto · `-ni` a/para · `-sa` en ·
    `-mo` de · `-du` desde), tiempo en el verbo (`-a` presente · `-o` pasado · `-e` futuro · `-u`
    IMPERATIVO · `-ai` condicional), `nu-` niega, `-ru` pregunta (al final, coherente con el verbo al
    final), `-or` plural. 81 palabras. Consola: `speak <frase>` glosa y traduce · `speak words`.
  - ⚠️ La misma sílaba puede ser caso o tiempo (`-a`): desambigua la CLASE de la raíz — por eso el
    léxico guarda clase y no solo significado.
- **✅ DATOS REORGANIZADOS (2026-07-26)**: todo lo mágico bajo `assets/data/magic/` — `language/`
  (elements · forms · modifiers · lexicon · grammar) · `effects/` (effects · reactions) · `items/`
  (foci · magic_cores · grimoires · runes · seals · motions) · `abilities.json`. Estaban los diez
  sueltos en `data/` junto a recetas y monstruos.
- **✅ Dato muerto**: `SpellDef`/`m_spells` ya no existen (solo queda la nota histórica en un comentario).

**Lo que queda:**
1. **Validar EN JUEGO** (yo no ejecuto el juego): que el muro se lea como muro, que el meteorito caiga
   donde apuntas, que el parpadeo no te meta en el suelo. Consola: `spell <incantacion>` muestra la
   glosa y todos los números; `spell list` lista raíces, infijos y sufijos.
2. **El jugador no es un `Combatant`** (solo lo son los monstruos): por eso `caster` llega null y los
   hechizos no pueden excluirle ni curarle. Está explícito en `SpellManifest::Params`; el día que se
   registre, empieza a funcionar solo.
3. **`bolsillo`** (utilidad de almacenaje) necesita el sistema de inventario espacial. Avisa en vez de
   fingir que funciona.
4. **Forma ESCRITA**: runas/grimorios como objetos del mundo (`runes_creation`, `spell_books`).
5. **VOZ RETIRADA (2026-07-26, decisión del autor)**: fuera el reconocedor propio (Vosk,
   `abilities/voice_input.*`, la opción `VOICE` de CMake y `assets/voice/`). Motivo del autor: el STT
   del juego ya hace ese trabajo y el chat de voz por proximidad no necesita una gramática de
   conjuros. La incantación se **ESCRIBE**: `CastPhase::Listening` → `Typing`, y el cuadro muestra la
   **GLOSA EN VIVO** mientras tecleas (elemento · modificador · forma) + aviso si la incantación es
   imperfecta — que enseña el idioma mejor de lo que lo hacía el dictado. `SpellSystem::vocabulary()`
   y `LanguageSystem::vocabulary()` siguen generando las palabras por si vuelve un reconocedor.
6. **El DGS tendrá que validar un hechizo como VERBO** — ahora que el flujo está cerrado, ya se puede
   diseñar esa validación sin que cambie debajo. Ver [[dgs-generico-opaco]].

### 5. Vida: cuerpos procedurales + audio
- Monstruos con generación de cuerpo (esqueleto→miembros, IK); el BIOMA decide qué aparece. En testing.
- Audio ambiental por bioma; la propagación (sonido rodea paredes) ya existe.

### 6. Jugabilidad
- Interacción física, mínima UI (grimorios = objetos del mundo). HUD: chat, grupo, inventario.
- Progresión — solo cuando existan materiales/recursos de verdad.


---

---

## 🟢 TERRENO — EL 1 CM CUMPLIDO (2026-07-26). Y el "desaparece a veces" era AGUA FALSA

`render_collision_parity` dentro del keepRadius: **0.0001 m de media · 0.0003 m el peor · 0/200 fuera
de 1 cm** (venía de 0.0060 / 0.0177 / 34). Suite **19438 OK · 0 FALLOS** en frío y en caliente, y
también en una build **Release** (que es donde podía romperse en silencio, ver abajo). Detalle
completo y las trampas en memoria [[terreno-v3]].

**1. "El terreno desaparece a veces" = lagos-sello LEGACY que solo existían en la GPU.**
`terrain_gen.comp` conservaba de antes de F3 una rama de lagos por voronoi+hash que `sampleTerrainV2`
ya no tiene. Tallaba 60 m de cuenca solo en la malla y —lo grave— fijaba el nivel del lago en
`regionalElevKm` (una función del ruido de continentalidad, sin relación con la altura real) hasta
**1 km**, y para TODA la celda del hash (**~53 km de lado**). Con el terreno a 0.4 km eso es una lámina
de agua plana **600 m por encima del suelo**: el terreno desaparece debajo. Solo se emitía en chunks
finos → aparecía y desaparecía al refinar. Ahora el agua sale del CAMPO, igual que en la CPU.
⚠️ **Ningún test miraba el AGUA** — toda la escalera medía alturas. Nuevo guardián en `cpu_gpu_parity`
(hoy 0.0000 m), verificado no vacuo.

**2. El residuo de 6 mm NO era "ruido de float32 repartido"** (esa conclusión anterior era falsa): el
`sqrt`/`inversesqrt` de **double** del driver (Mesa/ACO) es ~**1e-8**, no IEEE, y ese desvío de la
dirección se multiplica por la escala del ruido. Arreglado con Newton sobre el recíproco
(`rsqrtExact`). ⚠️ **No rematar con Herón**: la división de double también es aproximada y empeora 50×.
**Regla: en el camino que casa con la CPU, en double solo `*`, `+` y `−`; raíces y divisiones, con
Newton.**

**3. `-ffast-math` era una mina.** Release compila con `-O3 -march=native -flto -ffast-math`, que
autoriza reasociar y fundir en FMA → la paridad se rompería **solo en Release**, con los tests (sin
`BUILD_TYPE`) en verde. Los ficheros del camino de altura llevan ya `-fno-fast-math -ffp-contract=off`.

**Lo que queda del terreno** (nada de esto bloquea): el meso sigue OFF por defecto — ya no mueve el
suelo (`giro` en frío 0.000 m) y ahora tampoco rompe el 1 cm, así que la decisión es solo si su detalle
compensa su coste. Y fuera del keepRadius el error sigue siendo de decímetros a metros **a propósito**
(ahí el LOD adelgaza); el 1 cm es el requisito donde se juega.

## ⏸️ (histórico) TERRENO — PAUSADO AQUÍ (2026-07-25, decisión del autor). Estado y qué queda

Detalle completo en memoria [[terreno-v3]]. Resumen para retomar sin re-derivar nada:

**El suelo es UNO solo y ya no se mueve.** La superficie de referencia (`reference_surface.{h,cpp}`)
sustituyó a los TRES suelos que había. `giro` con meso ON **en frío** pasó de 118.889 m a **0.000 m**
(props 150.524 → 0.000). El meso ya NO mueve el terreno.

**⚠️ Dos premisas de este archivo eran FALSAS y están corregidas:**
- **La "pirámide de mips" NO hace falta.** Se derivaba de "la colisión lee la malla dibujada", y eso ya
  no es cierto. Además, contra el analítico PUNTUAL el 1 cm es inalcanzable con pirámide o sin ella
  (medido: 7.81 m de pico — una malla lineal a 23 m/vértice no reproduce detalle de 40 m/téxel). Lo que
  hacía falta era que ambos lados leyeran **la misma retícula**.
- **Los 42.783 m del geomorph eran CACHÉ CALIENTE.** En frío daba 118.889 m. **Medir el terreno con
  `HARUKA_DISKCACHE=0`**, que es el caso del jugador que estrena mundo.

**Lo único que falta para el 1 cm**: `render_collision_parity` da **0.0060 m de media y 0.0177 m el
peor** dentro del radio de juego (venía de 0.5989 / 5.09). El test queda EN ROJO a propósito: es el
requisito del autor, no un umbral cómodo.
- Ya no depende de LOD, cámara, streaming ni meso. Es **ruido de float32 repartido** entre términos
  (peor, en m: montañas 0.131 · midRelief 0.052 · campo 0.048 · lecho marino 0.047), cada uno de unos
  pocos ulps sobre su amplitud = el suelo de evaluar la misma fórmula en dos procesadores.
- Bajar de ahí = llevar más de la cadena de términos a **double en los dos lados**, y eso hay que
  MEDIRLO en `terrain.draw` antes de comprometerse (fp64 en GPU va a ~1/32 de rate). La alternativa
  razonable es aceptar ~2 cm de pico con 6 mm de media.
- **Más visible que eso: los outliers de `parity` (max 37.5 m, 3/4096).** Están en las RAMAS de después
  de la suma (recorte de costa `landMask>0.5` y lagos), no en los términos. Ir a por esto primero.

**Herramienta que dejó la sesión, y su lección**: tres hipótesis razonadas a ojo salieron NEUTRAS
seguidas. Lo que resolvió fue instrumentar: `u_dbgTerm` (shader) + `terrainDebugTerms()` (CPU) →
`./haruka_tests parity` compara **término a término**. Así se cazó que el SSBO del campo se
RE-MUESTREABA en vez de copiarse (0.58 m de pico él solo).

**Si se retoma el MESO**: ya no está bloqueado por estabilidad del suelo. El criterio de aceptación
sigue escrito en `mesoEnabled()`: `HARUKA_MESO=1 HARUKA_DISKCACHE=0 ./haruka_tests giro` ≤ 0.01 m
(hoy: 0.000 m). Lo que falta es decidir si su detalle aporta lo suficiente frente a su coste.

## 🧹 Cosmético / ⏸️ Aparcado

- **Namespaces**: clases a mover a sub-namespaces por carpeta. File-by-file.
- **Código muerto**: `MeshLOD`, `SoftbodyRenderer` sin call-site.
- **Cuevas** e **islas flotantes**: aparcadas hasta que la superficie sea creíble (prerrequisito ya hecho).
- **MESO**: desbloqueado (ya no mueve el suelo) pero SIN encender — decisión pendiente de si su detalle
  compensa su coste. Ver §"TERRENO — PAUSADO AQUÍ".

---

# Archivo del TODO hasta el 2026-11-04 — el detalle, tal cual

Todo lo que había en `TODO.md` el 2026-11-04 antes de limpiarlo, **sin tocar una letra**: medidas,
hipótesis descartadas, comandos y trampas. Lo que sigue ABIERTO está resumido en [TODO.md](../TODO.md),
que apunta aquí por el nombre de cada sección. Los encabezados son los del TODO de entonces.

## ✅ Sesión del 2026-08-25 — los pinchos del terreno, cerrados

Andoni los reportó y sobrevivieron a nueve causas medidas y descartadas. **La causa era de precisión y
ningún test podía verla: todos calculan en double.** Lo destapó mirar el VS Output en RenderDoc
(los pinchos estaban en la GEOMETRÍA) y medir el período de la estría sobre el PNG.

| qué | antes | ahora |
|---|---|---|
| **Dirección del vértice en FLOAT** (`terrain_node.vert` usaba `harukaCubeFaceToDirF`, el compute la de double) | **0,2148 m = 36 % del téxel**, ruido a la frecuencia de la malla | double, y el producto de magnitud planetaria también |
| Grietas entre nodos (T-junction del cosido) | 8-21 px en 7 encuadres | **0 en los 7** |
| Escalón entre niveles | 2,747 m | **0,785 m** (mapa del ABUELO en el hueco) |
| Grieta del morph por nodo | 10,07 m | **0 exacto** (morph por VÉRTICE) |
| Corrugado del sombreado | marco tangente inventado | ejes reales del téxel |
| Suelo de colisión reesculpiéndose al andar | ancla saltaba 3,785 m = **0,430 de celda** | **0,000 de celda** |

**Reglas que salieron de los intentos fallidos, y conviene no volver a romperlas:**

1. **El morph tiene que ser función SOLO de (nivel, posición del vértice).** En cuanto mira a los
   vecinos, dos nodos del mismo nivel con vecindarios distintos evalúan distinto el punto que
   comparten. Cinco parches murieron por esto (rampas, estrechamiento, apagado junto a vecino fino,
   clamp de arista, mapa por stride sin ajustar el morph).
2. **Un gemelo en double no puede medir un fallo de precisión float.** Es estructural: el instrumento
   y el fallo viven en aritméticas distintas.
3. **Un cambio que deja los números EXACTAMENTE iguales es un no-op.** Pasó dos veces en la sesión.
4. **¿Sobre cuántos puntos se ha medido?** El test de grietas daba 0 con UN encuadre (1030 m) y 21 con
   siete — la altitud que se medía era la más limpia de todas.

**Borrado por medida:** el morph por ARISTA entero (2,747 m con y sin él; 8/11 px en GPU antes y
después). Eran dos capas de parche que no cerraban nada.

**Herramientas nuevas:** vista de depuración **5** (nivel/cara/stride exactos por píxel, para leer con
`readPixels` y atribuir un agujero) y **6** (la normal como color). `HARUKA_CHAR_STEPUP` /
`HARUKA_CHAR_STEPDOWN` para A/B-ear el controlador sin recompilar. El autotest del alambre de colisión
ahora dice **dónde** está el peor vértice, no solo cuánto.

---

## ⏳ En curso — UN solo líquido: física y render de TODO el agua (2026-10-19)

Decisión de Andoni: *"la api del fluido sería el render principal de TODO líquido, no habría otra
cosa como mar o lago o río"*. Un sistema (`Physics/Fluid/ApicFluid`, `apic_fluid.comp`) simula y
dibuja mar, lagos, ríos, charcos y salpicaduras. Sin recortes ni dos renders a la vez: el líquido
está APAGADO en el juego (`Liquid=0`) hasta que sustituya al agua de siempre.

~~Plan del 2026-10-19~~ (nivel de energía espectral + azulejo): **SUSTITUIDO el 2026-10-23** — el nivel
de energía describe la ola en vez de dejarla salir de la física (ver "LAS OLAS NO SE ESCRIBEN" abajo).

### 🗺️ TODO LO QUE QUEDA (2026-10-23, Andoni: "apunta todo lo que hay que hacer")
Orden acordado; cada punto con su test (la física contra su solución conocida, y su contraprueba).

**A. Las olas salen de la física** (opción 2: solo física, "como lo hace la Tierra")
1. ✅ Columnas no hidrostáticas (dispersión) · ✅ advección (resaltos) · ✅ acelerar el tiempo.
2. ✅ **El aire sobre el agua, como PRESIÓN** (`WaterColumns::setWind`, mismas constantes que
   `ApicFluid::setWind`): ráfagas = ruido congelado que viaja a 0,8·U y se renueva cada 20·U/g
   (Phillips, A·ρa·u*²) + abrigo p = s·ρa·|U|·(U·∇η) (Jeffreys, s 0,3); entra en la tubería como cota
   (Δp/ρg). Escalas en U²/g y U/g (Froude exacta). Test `columns_wind`: desde la calma σ 0 sin viento /
   5,2e-4 m con 20 m/s en 600 s y creciendo; paquete λ 150 m con 30 m/s: a favor +10,9 %, en contra
   −9,8 %, tasa 6,9e-4 1/s frente a 7,5e-4 de la teoría (−8 %). Sin viento: 0 coste (A/B 15,2 ns/tubería).
   Lo que sale de aquí para lo demás:
   - ✅ (2026-10-24, Andoni "si") **Solve no hidrostático a tol 1e-4** (antes 1e-9): dispersión idéntica,
     mitad de coste. Sigue siendo lo más caro con olas (en serie): punto 14.
   - ✅ **El suelo de Manning (`kTurbU0`) solo en CORRIENTES**: velocidad media por celda (ventana 120 s,
     muestreada cada 1 s; una tesela nueva toma la de ahora); el suelo entero desde 0,05 m/s de media.
     Una ola va y viene: sin suelo. Consecuencia: un vaivén ya no lo frena el rozamiento falso →
     `columns_parallel_same` 53 despiertas en vez de 25 (más teselas despiertas en el juego: medir).
   - ✅ **El océano ya no es un depósito fijo**: sus celdas se simulan (olas, no hidrostática); la marea
     fija su COTA MEDIA (`holdSeaMean`: todo el océano sube/baja a la vez; corrección en el paso si se va
     > 1 cm). `columns_tide` igual (2,51 m), `sea_enters_canal` mejor (hondonada a la cota del mar).
   - ⚠️ Coste: el núcleo pasó de ~15,2 a ~16,0 ns/tubería (+5 %, A/B por mínimos). Es leer el suelo por
     celda en vez de una constante; probado sin ganar: array aparte, par float, registro de 16 B,
     forzar inline. Queda así salvo idea mejor.
   - Las ráfagas cuestan ~100 ns por celda y refresco (cada 0,125·U/g s).
3. ✅ **El esfuerzo del viento** (τ = ρa·Cd·|U|·U, Cd de Wu 1982; en `setWind`, `drag` lo escala):
   test `columns_wind_setup`: canal cerrado de 4,4 km, 10 m, 20 m/s → pendiente 10,497e-6 frente a la
   exacta τ/(ρw·g·h) 10,489e-6 (+0,1 %), 4,6 cm de sobreelevación; sin viento plana; al revés, al revés.
   - 🐞 Lo destapó: **fallo de antes en el reparto del paso** — "subpasos de CFL + un resto corto"
     cambiaba el paso de golpe y el esquema (salto de rana) criaba el modo de 2 celdas (una ola de 1 cm
     → 1,64 m de ruido en 3000 s, con o sin viento). Ahora k subpasos IGUALES. Test
     `columns_uneven_steps` (3e-11 m). Afectaba al juego (0,1 s sobre subpasos de ~0,01 s).
     `columns_time_scale` ahora sale idéntico a 0,05 s y a 5 s (antes 255,6 / 264,2 m).
   - Calado de la cara = media de las dos mojadas (antes el de la más alta): rotura de presa contra
     Stoker −0,3 % / −1,2 % (antes −2,5 / +2,3).
4. ✅ **Asomeramiento y rotura en la playa** (2026-10-24, test `columns_runup`): ola solitaria sobre
   talud 1:19,85 (Synolakis 1987), d = 30 m, celdas de 2,2 m (d/dx ≈ 14), sin rozamiento. Arranca de un
   estado dado con `WaterColumns::setFlow` (velocidad por celda; servirá para cargar el mar arrancado, A5).
   - Sin romper (H/d 0,0185): R/d 0,0777 frente a 0,0861 (−9,8 %), 0 columnas rompiendo. Es el FRENTE
     mojado/seco, de primer orden: en aguas someras −12,4 / −9,1 / −5,2 % con celdas de 4,3 / 2,2 / 1,1 m
     (converge). Mejorable (reconstrucción del frente) si se ve corto en el juego.
   - 🔴→✅ Rompiendo (H/d 0,3): la presión no hidrostática IMPEDÍA romper (la dispersión no deja formarse
     el resalto): la ola llegaba entera a la orilla (1,34 H) y remontaba +15,5 %. Andoni eligió el
     **frente hidrostático** (SWASH, Smit et al. 2013 / NEOWAVE): la columna cuya superficie sube a más
     de 0,6·√(g·h) va hidrostática (sigue mientras suba a más de 0,3·√(g·h) y ella o una vecina de la
     tesela rompía) → resalto. Ahora: 0,86 H en la orilla, R/d 0,610 frente a 0,550 del ajuste a las
     medidas (+10,8 %; las medidas tienen rozamiento y dispersión de ±10 %). `setBreaking(false)` = la
     contraprueba. Coste: sin diferencia medible (A/B 47,4/48,3 s frente a 47,3/49,2 s).
   - ⚠️ La persistencia mira solo vecinas DENTRO de la tesela (no cruza el borde). ⚠️ El test tarda
     ~2,5 min (el solve no hidrostático: 30 iteraciones por subpaso con d/dx 14) → punto 14.
5. ⏳ **Arranque del mundo** ("el mundo es viejo"), EN CURSO (2026-10-24):
   - ✅ `WaterColumns::wrap` (fronteras periódicas, test `columns_wrap`: pulso vuelve con correlación
     1,0000; con pared 0,0000).
   - 🔴 DESCUBIERTO (`columns_spinup`): el no hidrostático de UNA capa solo vale hasta kh ≈ 3; con
     kh ≫ 1 da ω² → 4g/h (todas las olas cortas casi paradas). En el mar abierto del juego TODAS las
     olas de viento tienen kh de cientos: las columnas no pueden llevarlas, y con viento revientan en la
     escala de la celda. Andoni eligió **HOS para agua honda** (`Physics/Fluid/HosOcean`, nuevo).
   - ✅ `HosOcean`: trozo periódico, η y φs en Fourier, desarrollo HOS de orden M (3) con truncamiento
     CONSISTENTE (West 1987) en malla rellenada (M+1)/2·N (sin aliasing), RK4 con factor integrante
     (lo lineal exacto), FFT radix 2 propia en double. Tests: `hos_linear` (Airy −0,0001 % en agua
     honda y con fondo, energía 1e-8 en 20 periodos), `hos_stokes` (ka 0,2: +2,18 % sobre la lineal,
     Stokes; la baja +0,02 %; energía −8e-6).
   - ✅ Andoni: **Jeffreys tal cual, p = s·ρa·(U−c)|U−c|·∂η/∂ξ**, modo a modo (cada modo = ola hacia +k
     y hacia −k). Test `hos_wind`: tasas idénticas a la teoría a favor (+8,27e-3), en contra
     (−2,64e-2) y con viento más lento que la ola (−1,08e-4). ⚠️ PENDIENTE en `WaterColumns` (allí sigue
     |U|·U): una celda no tiene "su c" — hay que decidir cómo.
   - ✅ Andoni: **rotura en agua honda** = criterio de Barthelemy (2018, B = u/c > 0,85, cresta y c de
     la señal analítica) + viscosidad de Tian, Perlin y Choi (2012: ν = 0,02·H·L/T con sus leyes de
     S_b). Test `hos_breaking` (Benjamin-Feir, ka 0,25): rompe 168 veces, pierde 14 %; sin rotura
     GANA +15 % (imposible: el modelo ya no vale); la baja no rompe.
   - ✅ Andoni: el aire solo empuja lo RESUELTO (≥ 8 puntos por onda, `kWindPointsPerWave`) + sumidero
     de la cola (Hou y Li 2007, como tasa); ráfagas de Phillips con octavas hasta la malla (también en
     columnas, normadas con la serie entera). Sin eso la ola de 2 puntos reventaba.
   - ✅ Andoni: **s de las MEDIDAS** (Plant 1982: γ/ω = 0,04·(u*/c)² → s ≈ 0,047), una sola constante
     para los tres solvers en `Physics/Fluid/AirOnWater.h` (antes 0,3 de la teoría: ~6× lo medido en
     olas cortas). `columns_wind` y `hos_wind` siguen pasando contra su teoría con el s nuevo.
     ⚠️ Los tests GPU de `ApicFluid` con viento (`ApicFluidSeaTile`) NO se han vuelto a pasar.
   - ✅ **ARRANQUE POR ETAPAS** (`HosOcean::doubleDomain`): trozo de 0,25·U²/g que se dobla cuando el
     pico pasa de L/4 + respaldo de rotura de Tian (pendiente 0,95, Andoni). DESDE LA CALMA, solo
     física: g·t/U 865 / 1297 / 1500 → Hs 0,116 / 0,166 / 0,203 m frente a 0,109 / 0,148 / 0,165
     observados (JONSWAP, 10 m/s), λ pico 1,70 / 3,40 / 3,40 m frente a 1,66 / 2,50 / 2,89. Antes de
     g·t/U ≈ 400 va con retraso (la semilla: en la Tierra, olas de cm con tensión superficial).
     857 s de CPU para 1 530 s simulados (un hilo). Test `hos_spinup` (corto en la suite;
     `SPINUP_T=1500` compara con lo observado).
   - ✅ **Repartido por el pool del motor** (`HosOcean::setParallel` → `Core::Jobs::parallelFor`, como
     las columnas): líneas de las FFT, filas de las ráfagas y bucles por punto. Test `hos_parallel_same`
     (128², 5 s con viento y 1 036 roturas): IDÉNTICO bit a bit; serie 25,0 → 18,6 s (caja de cada
     rotura en vez de la malla entera + tabla de ∂ⁿ/∂zⁿ en vez de `pow`), repartido 5,4 s con 12 hilos
     (×4,6 sobre el principio). Lo que queda en serie: la pasada de columnas de la FFT (salto de
     memoria) y los productos del lado derecho.
   - ✅ Andoni "avanzando el tiempo": subpaso ω·h ≤ 2 (antes 1): mitad de tiempo, Stokes igual, energía
     de una ola sola −8e-5 en 100 s. Estado guardado/cargado (`HosOcean::save/load`, puntos de control
     del arranque con `SPINUP_SAVE`, en `build/bakes/hos_sea*.bin` + `.log`).
   - 🔴 **ARRANQUE A DESARROLLADO, PENDIENTE DE DECIDIR (Andoni: "pensarlo")**. Medido hasta g·t/U 6 568:
     · N 64: trozo atascado en 41 m (doblaba con el pico en L/4: pocos modos largos) → a g·t/U 20 000
       Hs 0,55 / λp 22,6 m frente a 1,15 / 38,5 observados (`build/bakes/hos_sea_n64.*`).
     · N 128 (dobla con el pico en N/16 y solo si hay mar, Hs·k > 0,01; empieza en 1·U²/g — más fino
       revienta en la ola más corta forzada): λp ya acompaña (9,1 frente a 8,4 m a g·t/U 4 379) pero Hs
       se queda (0,31 frente a 0,50 a 6 568). PARADO ahí (Andoni): `build/bakes/hos_sea_n128.*` (sigue con `SPINUP_SAVE` apuntando a él).
     · DIAGNÓSTICO (`hos_breaking_diag` desde el punto de control): NO es la rotura (en 200 s se lleva
       0,3 % de un +2,6 %); entra POCA energía: ~1,3e-4/s frente a ~2,2e-4/s de la ley observada. Causa:
       con N fijo, al doblar deja de caber la cola corta (el viento solo empuja ≥ 8 puntos por onda: a
       82 m, λ ≥ 5,1 m con el pico en 9 m), y es ahí (λp/2–λp/9) donde el viento mete casi toda su
       energía, que baja al pico por interacción no lineal.
     · Opciones: N 256 (trozo ~6 λp + cola hasta ~λp/5; ~6× el coste de N 128, varias horas, una vez);
       dejar el estado de N 128 (Hs ~40 % bajo) y seguir con lo demás; otra idea.
     · ✅ Andoni (2026-10-24): **AFINAR, no rehacer**. `HosOcean::refine()` (2N, mismo L; comparte
       `remesh` con `doubleDomain`): exacto, test `hos_refine_exact` (misma energía y cota; 10 s después
       igual que el mismo mar puesto en la malla fina, 1,6e-15 m; la gruesa se separa 1,5 cm). EN MARCHA:
       desde el punto de control de N 128 (g·t/U 6 568) afinado a 256 hasta g·t/U 20 000, doblando con el
       pico en 3 modos (trozo ~6 λp): `SPINUP_SAVE=build/bakes/hos_sea_n256.bin SPINUP_REFINE=256
       SPINUP_DOUBLE_K=3 SPINUP_T=20000 ./build/haruka_tests hos_spinup` (log en `hos_sea_n256.log`; si se
       corta, se relanza igual y sigue).
     · 🔴→✅ (2026-10-24 noche) N 256 REVENTÓ en g·t/U ≈ 9 057 y, relanzado con informes cada 250
       (`SPINUP_EVERY`), no reventó pero el mar se APAGABA (Hs 0,368 → 0,327 m de 8 250 a 10 000). El
       balance (`hos_breaking_diag` con `HOS_DIAG_BUDGET=1`) decía que debía crecer: recargado del punto
       de control crecía, seguido no. Causa: ROTURAS ZOMBI. Donde las olas se cruzan, la señal analítica
       da ω ≈ 0 → rotura con T = (18,4·S + 1,4)/ω de 7 800 s, la mitad del trozo con viscosidad en 30 s,
       sin roturas nuevas (`inside`), y c = ω/k ≈ 0 hacía saltar el criterio cinemático en falso.
       Arreglo: ω de la rotura acotada a [½, 2]·√(g·k) y sin criterio cinemático donde la señal se sale de
       ahí. Desde g·t/U 9 000, 600 s: Hs 0,348 → 0,379 m (+18 % de energía; JONSWAP +10 % a esa edad: un
       mar que se quedó corto crece más deprisa), 48 roturas (antes ~600 cada 30 s), ninguna de más de
       2 s. `hos_breaking` (un solo tren) casi igual: 331 roturas / 44,5 % frente a 363 / 44,1 %.
       ⚠️ El DIAGNÓSTICO de N 128 ("entra poca energía, falta la cola") se hizo CON este fallo: el retraso
       de Hs pudo ser las roturas zombi, no la cola. Hay que rehacer el arranque desde la calma.
     · ⏳ Andoni (2026-10-24): opción 1 = rehacer desde la calma con N 128 y el arreglo (si Hs sigue a
       JONSWAP, N 256 no hacía falta). PREPARADO, SIN LANZAR (~2 h de CPU):
       `SPINUP_SAVE=build/bakes/hos_sea_n128fix.bin SPINUP_N=128 SPINUP_L=1 SPINUP_T=20000 SPINUP_EVERY=500
       stdbuf -oL nice -n 10 ./build/haruka_tests hos_spinup > build/bakes/hos_sea_n128fix.log 2>&1`
       (archivo nuevo: no toca `hos_sea_n128.bin`; si se corta, el mismo comando sigue).
     · ⏳ (2026-10-25, Andoni: "N256 con caos predefinido ... semilla pero temporal para tests") EN MARCHA:
       N 256 desde RUIDO BLANCO con semilla (`SPINUP_SEED=7 SPINUP_SEED_HS=1e-3`: un valor al azar por
       punto, sin forma de espectro, solo en el test), trozo inicial 2·U²/g, con el arreglo de las roturas.
       Binario copiado aparte (`build/bakes/spinup_bin/`) para poder compilar mientras corre:
       `SPINUP_SEED=7 SPINUP_SEED_HS=1e-3 SPINUP_N=256 SPINUP_L=2 SPINUP_T=20000 SPINUP_EVERY=250
       SPINUP_SAVE=build/bakes/hos_sea_n256seed.bin stdbuf -oL nice -n 10 ./build/bakes/spinup_bin/haruka_tests
       hos_spinup > build/bakes/hos_sea_n256seed.log` (si se corta, el mismo comando sigue). Primer informe:
       g·t/U 250 Hs 0,0417 m frente a 0,0429 observado (desde la calma iba con retraso a esa edad).
       ⚠️ Mientras corre, las medidas de tiempo NO valen (`columns_cost_awake` falla por carga).
       ⚠️ PRIMER INTENTO MAL LANZADO (yo): sin `SPINUP_DOUBLE_K` dobla con el pico en N/16 = 16 modos y, tras
       doblar, el pico queda en 8 puntos = el corte del viento. Medido (`hos_sea_n256seed_k16.log`): hasta
       g·t/U 1 750 sigue o pasa lo observado (Hs +50 % a 500-750, λp ×2: el exceso de la semilla); al doblar a
       163 m (1 500) la cola salta a 0,47-0,67 y Hs se estanca (0,17 frente a 0,22 a 2 250).
       Con `SPINUP_DOUBLE_K=3` (`hos_sea_n256seed_k3.log`) REVIENTA en g·t/U 622: no dobla a 500 y la malla
       de 8 cm con el exceso de la semilla llega a pendiente 0,77, 3 418 roturas, NaN.
       LA REGLA: tras doblar el pico queda en N/(2K) puntos; tiene que pasar de 8 (el corte del viento) con
       margen → K ≤ N/24 ≈ 10 para N 256. Con K=10 (`_k10.log`) revienta IGUAL (a 500 el pico estaba en
       10,05 modos: no dobló).
     · ✅ (2026-10-25, Andoni: "arreglar el reventar") LA CAUSA: no era la rotura ni su viscosidad. Desde el
       estado de g·t/U 575 (`hos_blowup.bin`, `hos_breaking_diag` ampliado con pendiente, ν máx y
       2ν·k²·h): la difusión va a 0,2-0,5 (estable); SIN rotura revienta ANTES (16 s frente a 24 s); el
       salto es brusco con la pendiente en 0,7-0,8. Es el límite de la serie HOS en la escala de la malla
       (k_máx·η ≈ 39·0,15 ≈ 6). El SUMIDERO DE LA COLA lo decide: ×0 revienta en 3 s, ×1 en 24 s, ×10 y ×100
       aguantan 60 s con la misma física (Hs 0,1277 / 0,1279). `HosOcean::kTailSinkRate` = 10 por defecto
       (solo toca lo de < ~3 celdas, κ > 0,6). Tests HOS + columnas 147 OK, lineal y Stokes iguales.
       ⚠️ NO BASTABA: el largo con ×10 reventó en g·t/U 678 (`_sink10.log`); el sumidero solo retrasa.
     · ✅ (2026-10-25) LA REGLA DE VALIDEZ en el arranque (`hos_spinup`, `SPINUP_KH`, 2 por defecto): dobla
       también cuando k_máx·Hs = π·N/L·Hs > 2 — la malla engrosa a la vez que crece el mar (con olas de
       viento de pendiente ~0,05 es compatible con dejar el pico en ≥ 12 puntos). Desde el estado de 500:
       dobla a 500 (5,1) y 625 (2,81), llega a 1 250 sin reventar, pendiente 0,22-0,26; Hs +52 % → +21 % →
       +10 % (0,158 frente a 0,144): olvida el exceso de la semilla. λp 4,0 frente a 2,41 (+66 %): el ruido
       blanco siembra también olas largas. SIGUE el largo desde ese estado (1 250 → 20 000, log/estado
       `hos_sea_n256seed.*`; el mismo comando sin `SPINUP_SEED` continúa).
     · ✅ DECIDIDO (2026-10-25, Andoni: "aceptarlo y seguir"): el largo sigue a lo observado hasta g·t/U 2 000
       y luego se queda (Hs −39 %, λp −37 % a 8 750). Límite ESTRUCTURAL: HOS pide celdas ≥ ~1,6·Hs (k_máx·Hs
       ≤ 2) y el viento solo empuja olas de ≥ 8 celdas ≈ 0,6·λp, pero mete su energía en λp/9..λp/2: esa no
       entra. Se usa el mar de HOS tal cual (física pura, más calmado que el real); revisitar con un HOS más
       robusto (filtrado/orden, como HOS-Ocean) si hace falta.
     · ✅ TERMINADO (2026-10-25 21:38): g·t/U 20 000 → Hs 0,416 m (observado 1,148: −64 %), λp 16,2 m (38,5:
       −58 %); el retraso crece con la edad del mar (−39 % a 8 750). Estado en `build/bakes/hos_sea_n256seed.bin`
       (N 256), listo para servirlo por Froude. La máquina queda LIBRE: las medidas de tiempo vuelven a valer.
     · HERRAMIENTAS de diagnóstico (2026-10-24/25): `hos_spinup` con `SPINUP_EVERY=Δ` (informe y punto de
       control cada Δ de g·t/U; imprime también "cola" = varianza en olas < 8 puntos y subpasos),
       `SPINUP_REFINE=N` (afina el estado cargado) y `SPINUP_DOUBLE_K=k` (dobla con el pico en k modos);
       `hos_breaking_diag` con `HOS_DIAG_LOAD=archivo`, `HOS_DIAG_BUDGET=1` (todo / sin viento / sin
       sumidero / sin rotura), `HOS_DIAG_ONLY=i`, `HOS_DIAG_T=s` y `HOS_DIAG_EVERY=s` (Hs y roturas en curso
       con `HosOcean::breakerStats`: vida, largo, área con viscosidad).
     · ESTADOS GUARDADOS en `build/bakes/`: `hos_sea_n128.bin` (N 128, g·t/U 6 568, CON el fallo de las
       roturas), `hos_sea_n256.bin` (= el de N 128, sin avanzar: el primer N 256 reventó sin guardar),
       `hos_sea_n256diag.bin` (N 256, g·t/U 10 000, mar apagado por las roturas zombi),
       `hos_sea_n256_t9000.bin` (N 256, g·t/U 9 000: el de las pruebas del arreglo). Todos con el fallo:
       sirven para depurar, no como mar arrancado.
     · ⚠️ No pausar un arranque con SIGSTOP: el entorno lo da por fallido y lo mata (se perdieron 6 min,
       se siguió del punto de control). Y las medidas de tiempo con un arranque corriendo NO valen (carga
       14 en 12 núcleos: `columns_cost_awake` falló por eso y pasó con la máquina libre).
   - ✅ (01-11, Andoni: "el uno" = llevarlo a desarrollado) LA CAUSA DEL −64 % NO ERA LO CORTO: con la escalera de lupas
     conectada (fuentes y cascada al grueso, `ladder_spinup` 300 s desde el estado servido) el grueso gana lo MISMO
     (+2,62 / 2,64 / 2,64 %). El balance (`hos_breaking_diag`, HOS_DIAG_BUDGET): rotura 0, sumidero 0,1 %; FALTA ENTRADA:
     el viento +0,9 %/100 s (~9e-5/s) frente a ~2,9e-4/s de un mar real de ese tamaño. Jeffreys (U − c)|U − c| con el s
     calibrado para U ≫ c empuja 3-5× menos que lo MEDIDO en el pico (c/U ~0,5). Andoni: "la ley medida" →
     `HosOcean::shelter` y `hos_ocean.comp` con PLANT (1982), γ/ω = β·(u*/c)²·cos θ (`AirOnWater::kPlant` 0,04,
     u*² = Cd de Wu·U², `AirOnWater::dragCd`), como presión en fase con la pendiente (X = β·u*²·cos θ·g·k/ω²), cortada
     cuando la ola alcanza al viento (c ≥ U·cos θ, como WAM), freno contra él. `sheltering` = escala sobre la ley
     (kShelter = ×1). Test `hos_wind` contra Plant (exacto: +2,53e-3 / −2,53e-3 / 0); `HosGpuStep` igual CPU/GPU;
     `hos_froude_scale`: la Cd(U) no es semejante por Froude (física), el test la compensa y lo demás sigue exacto
     (1e-14). Balance desde el estado servido: +0,4 % → +3,9 % en 100 s.
     ⏳ ARRANQUE NUEVO desde la semilla (la receta del 25-10) con la ley medida, hasta g·t/U 20 000, a comparar con lo
     observado a cada edad: `cd build && SPINUP_SEED=7 SPINUP_SEED_HS=1e-3 SPINUP_N=256 SPINUP_L=2 SPINUP_T=20000
     SPINUP_EVERY=250 SPINUP_SAVE=bakes/hos_sea_n256plant.bin stdbuf -oL nice -n 10 ./bakes/spinup_plant_bin/haruka_tests
     hos_spinup > bakes/hos_sea_n256plant.log` (binario congelado; si se corta, el mismo comando sin SPINUP_SEED sigue).
     Mientras corre, las medidas de tiempo NO valen. Al acabar: si sigue a lo observado, a `bakes/hos_sea.bin`.
     ⏸ PARADO (01-11, Andoni: "para") antes del primer punto de control: no hay `hos_sea_n256plant.bin`. Relanzar = el
     mismo comando (desde cero). El juego sigue sirviendo el estado viejo (`bakes/hos_sea.bin` = copia de
     `build/bakes/hos_sea_n256seed.bin`, de la época de Jeffreys); el código ya usa la ley medida.
     ▶ RELANZADO (04-11 18:24, mismo comando). Va SIGUIENDO lo observado (con Jeffreys a estas edades ya iba −30 %):
       g·t/U 250 Hs 0,075 (obs 0,043) · 500 0,122 (0,072) · 750 0,098 (0,098) · 1 000 0,134 (0,121) · 1 500 0,217
       (0,165) · 2 000 0,197 (0,204) · 2 250 0,217 (0,223). Empieza por ENCIMA (la semilla de caos) y se asienta. ~1 s
       de CPU por unidad de g·t/U → ~5-6 h hasta 20 000.
   - SIGUIENTE (tras decidir): llevarlo a desarrollado (g·t/U ~ 2·10⁴),
     guardar el estado, servirlo por Froude (rotación + escala U²/g), acoplarlo a las columnas en la
     costa (kh < 3). Pendiente: Jeffreys (U − c) en `WaterColumns` (una celda no tiene "su c"), pérdida
     de la rotura contra canal (Tulin y Waseda 1999), `columns_spinup` es ya solo el experimento que
     enseña el límite de una capa.
6. **Enchufarlo al juego**: el viento del clima (`WeatherSystem`) a las columnas; el estado arrancado
   en las teselas de mar abierto; nada de saltos al entrar y salir de resolución.
   - ✅ (2026-10-25, Andoni: orden 2,3,6,5,1) EL VIENTO DEL CLIMA a las columnas: `WeatherSystem::windAt` (el
     viento de `sampleAt` sin la columna de aire), `PlanetWater::Frame::weather` ← `PlanetarySystem::m_weather`
     (vía `TerrestrialPlanet::setWeatherSource`; ⚠️ el planeta tiene OTRO `m_weather`, duplicado),
     `WaterColumns::refreshWind` (1 tesela por frame en rueda: el clima se mueve). Test `columns_wind_refresh`.
   - ✅ (2026-10-25, Andoni: "no hay mar lejano o cercano si no por coste de ms") EL REPARTO POR FÍSICA: las
     columnas reciben la presión del viento (lo que hace olas) solo donde hay alguna ola que quepa en la celda
     (≥ 2 celdas), que el viento alimente (más lenta que él: λ < 2π·U²/g, por el (U − c) de Jeffreys) y que
     sea somera para su modelo (kh < 3) ⇔ 2·celda < 2π·U²/g y h < 3·U²/g (`windFeedsCell`). Lo demás es
     de HOS. El arrastre (corrientes, subida contra la costa: onda larga) en todas.
     Medido en el juego (31.08,126.06, con el N256 cargando): sin el reparto 315 despiertas y 81 ms/frame;
     con él las gruesas ya no despiertan (nivel 2: 90 → 6-12), pero las ~130 FINAS de la costa somera (13 m
     de fondo < 44 m) siguen: 55-63 ms/frame, pasos de 200 ms (440 000 tuberías, 2 subpasos). Es física
     legítima: lo resuelve el LOD TEMPORAL por px/ms y/o el núcleo en GPU (ver B15).
   - ⏳ (2026-10-25, Andoni: "coste") EL COSTE CON VIENTO, medido (costa 31.08,126.06, N256 cargando la CPU):
     el solve NO HIDROSTÁTICO es ~85 % (`HARUKA_WATER_NH=0`: 55 → 7 ms/frame; el log da ahora montar/resolver).
     ILU(0) por tesela como precondicionador: la mitad de vueltas pero cada una el doble de cara → nada (quitado;
     el solve va por ancho de banda, cada vuelta recorre ~400 000 incógnitas). El LOD temporal tampoco: lo caro
     son las ~130 teselas finas QUE SE VEN (máximo ritmo). Lo que sí: el suelo del detalle del controlador de ms
     estaba en 0,25 (clavado): con 0,02 (`kDetailMin`) 55 → 3,5-4,3 ms/frame, peor paso ~22 ms, NH 7-19 vueltas.
     Aún 4× el presupuesto → SIGUIENTE: el núcleo de las columnas en la GPU.
     · ✅ FASE 1 (2026-10-25, Andoni: "si"): el SOLVE no hidrostático en la GPU. `WaterColumns::setNhSolver`
       (el sistema CSR de cada subpaso a quien lo resuelva; sin él, o si falla, la CPU) + `Renderer/
       GpuSparseSolver` + `assets/shaders/sparse_bicgstab.comp` (GENÉRICO: BiCGSTAB con Jacobi en double,
       escalares en la GPU, reducciones por grupo en orden, tandas de vueltas según el solve anterior).
       Test GPU `ColumnsGpuSolve` (grupo agua): mismas vueltas que la CPU, superficie a 1,7e-5 m (65 536
       celdas) y 1,7e-6 m (262 144, `COLUMNS_NH_BIG=1`), mismo volumen. Tiempo GL: 65 536 celdas empate
       (64 → 63 ms/paso); 262 144: 746 → 417 ms/paso (×1,8; 14,7 ms por solve de pared). ⚠️ Vulkan: cada
       espera a la GPU es un beginFrame/endFrame entero → 40 ms por solve. NO enchufado al juego.
       Techos: lo que sigue en la CPU (montar la matriz, el flujo: ~314 de los 417 ms) y la ida y vuelta por
       subpaso. → FASE 2: el estado de las columnas EN LA GPU, el paso entero allí, el render lo lee directo.
     · ⏳ FASE 2 (2026-10-25, Andoni: "fase 2"). Hitos: M1 paso hidrostático · M2 advección + viento · M3 no
       hidrostático SIN MATRIZ (el producto sale de las tuberías) · M4 en el juego (subir solo lo que cambia,
       leer asíncrono, sin sincronizar el frame).
       ✅ M1: `WaterColumns::setExternalStep` (vista cruda del paso: celdas por hueco, scratch, despiertas,
       tuberías interiores y de borde activas; solo si es hidrostático) + `Renderer/GpuWaterColumns` +
       `assets/shaders/water_columns.comp` (fricción → caudal → factor → escalar → agua; cada tubería escribe
       su caudal y cada celda RECOGE las suyas: sin atómicos, determinista). Margen de CFL `kExtCflMargin`
       1,5 (la GPU no reajusta a mitad de paso; un desplome de 222 m se descontrolaba sin él).
       Test GPU `ColumnsGpuStep`: con los mismos subpasos que la CPU, superficie a 6,3e-8 m (GL) / 7,4e-10 m
       (Vulkan), volumen 1e-15; lago en reposo quieto; el desplome estable y conservando.
       ⚠️ Lecciones del RHI (también arreglan la fase 1): (1) lo que ESCRIBE la GPU, `BufferMemory::Static`
       (en Vulkan un Dynamic se versiona por frame en vuelo); (2) `copyBuffer` FUERA del frame (en Vulkan va
       por `submitOneShot`, al momento: dentro del frame adelantaba a los dispatches). Aún síncrono y subiéndolo
       todo: GL 1,8 ms/paso de pared, Vulkan 7,6 (el coste real es M4).
       ✅ M2: advección (velocidad de celda de Perot → flujo de momento) y aire (∇η por Green–Gauss → abrigo
       de Jeffreys + ráfagas; arrastre en la cara) en `water_columns.comp`; buffers agrupados (15: GL deja 16).
       Con advección + viento de 15 m/s: 1,2e-7 m sobre 0,19 m (GL y Vulkan). La GPU rehace las ráfagas una
       vez por paso (la CPU también a mitad): el test va sin ráfagas para carear la aritmética.
       ✅ M3: presión no hidrostática SIN MATRIZ en `water_columns_nh.comp` (cada tubería guarda ca, cb, ka,
       kb y cada fila los recoge; rotura con α/β igual que la CPU) + `lib/bicgstab.glsl` GENÉRICO (el
       producto lo pone quien lo incluye; `sparse_bicgstab.comp` también lo usa). El solve no vuelve a la CPU:
       PRESUPUESTO de vueltas por subpaso (2·las que hicieron falta + 2; el doble si alguno se quedó corto;
       tope 200 como la CPU). Paso entero (hidro + advección + viento + NH): 4e-8 m GL / 8e-10 m Vulkan,
       mismas vueltas que la CPU (1215). ⚠️ Solves encadenados: bajar `done` antes del primer SPMV (si no,
       A·x0 era el del subpaso anterior: 6 cm desde el 2º subpaso).
       Coste aún síncrono y subiéndolo todo (test pequeño: CPU 1,2 ms/paso, GPU GL 2,1 / Vulkan 5,7) → M4.
       Pendiente: las incógnitas son TODAS las celdas de scratch (filas identidad fuera): compactarlas si
       pesa en el juego.
       Test `ColumnsGpuStep` (grupo agua, GL y Vulkan): M1 bulto + desplome, M2 viento, M3 paso entero.
       Mandos: `COLUMNS_GPU_DEBUG=1` (paso a paso: diferencia, vueltas, rotura, incógnitas y |b|² de las
       dos), `COLUMNS_GPU_NH_ONLY=1` (sin advección ni viento), `COLUMNS_GPU_DT=<s>` (segundos por paso;
       < CFL = un subpaso por paso: así se cazó lo de `done`). En el grupo agua siguen en rojo solo los 3
       de APIC ya apuntados abajo (BANCO periodo/amortiguación, `ApicFluidChannel`).
     · ⏳ M4 — EN EL JUEGO. HECHO (2026-10-26): ASÍNCRONO dentro del frame del juego, detrás de
       `HARUKA_WATER_GPU=1` (y `HARUKA_WATER_COLUMNS=1`):
       - RHI: `Context::copyBuffer` (copia GRABADA en el frame, con barreras; `Device::copyBuffer` en Vulkan
         se envía al momento, antes que lo grabado). Vulkan: `signalFence` a mitad de frame ya NO salta antes
         que el frame (se envía tras él, `VKDevice::flushFrameFences`); `waitFence` de una fence del frame que
         se graba devuelve false al momento (antes: 10 s colgado); `deleteFence` segura en vuelo.
       - `GpuWaterColumns::launch` (en el frame de `c`, sin cerrarlo) + `collect(wait)`; `step` (síncrono,
         tests) es launch + collect. `WaterColumns::setAsyncStep` + `finishStep` + `abandonStep`: con un
         paso en vuelo, toda mutación pública (partir, unir, cavar, marea, viento…) lo recoge antes
         ESPERANDO; si no se pudo (−1), ese paso lo hace la CPU. `PlanetWater`: recoge sin esperar →
         topología solo si está libre (cavar se encola) → un paso de n·kStepS. El lazo de ms suma CPU +
         GPU (`agua.columnas`, timestamps; GL no los tiene). Registro: lanzados/recogidos/frames esperando.
       - Test `ColumnsGpuStep` (bloque M4, frames como en el juego): 300 pasos, 300 recogidos sin esperar,
         0 a la CPU; 4e-8 m GL / 8e-10 m Vulkan; volumen 1e-15. Lanzar (CPU): GL 0,25 ms, Vulkan 2,95 ms
         (la subida a buffers Static va por staging que ESPERA — siguiente). Paso síncrono Vulkan
         7,6 → 2,6 ms (las copias de vuelta ya van en el frame).
       ✅ SUBIDA en el frame y SOLO LO QUE CAMBIÓ (2026-10-26): `BufferMemory::Upload` (+ `Device::mappedWrite`:
         la CPU escribe el mapeo, sin copias por frame ni esperas) + `Context::copyBufferRegions` (varios tramos,
         un par de barreras). Cada buffer guarda un ESPEJO de lo que la GPU ya tiene (lo subido + lo devuelto
         al recoger) y sube solo los tramos de 4 KB distintos. Test M4: lanzar Vulkan 2,95 → 0,41 ms, GL
         0,24 ms; subida 1545 KB el primero, luego 271 KB/paso (estado NH de teselas sin NH que la CPU
         re-sube 168 KB, `uFloor` 64 KB, ráfagas 40 KB). Paso síncrono Vulkan 5,5 → 2,6 ms.
       PENDIENTE: medir en el juego con la máquina libre (punto 5); suite RHI completa tras el cambio de
       fences de Vulkan (solo corrido el grupo agua); A/B de `columns_cost_awake` (dio 19,8 ns con la
       máquina ocupada: no vale).
       Plan original:
       1. Estado RESIDENTE en la GPU: subir solo lo que cambia (teselas que entran/salen, split/merge,
          viento refrescado, addVolume), no todo cada paso. Geometría (lecho, área, tuberías) una vez por
          tesela.
       2. ASÍNCRONO: despachar el paso N en el frame y leer el N−1 (copia a Readback con fence, sin
          `waitFence` en el frame). Sin beginFrame/endFrame propios: ir dentro del frame del juego, fuera
          de un render pass (ver `VKContext::dispatch`).
       3. Qué necesita la CPU de vuelta y cuándo: `h` (colisión, `surfaceAt`, sueño), caudales de borde
          (despertar dormidas), W/q (sueño, `velocityAt`). Lo que solo usa el render, que lo lea el render
          directo del buffer (sin volver).
       4. Lo que hoy hace la CPU entre subpasos y la GPU no: despertar dormidas a mitad de paso (la GPU
          lo hace en `updateSleep`, al final), ráfagas a mitad de paso (la GPU, una vez por paso).
          Comprobar en juego que no se nota (retraso de una ola al cruzar teselas: era 5 % con pasos de 60 s).
       5. MEDIR en juego con la máquina libre: ms/frame de columnas CPU vs GPU (hoy 3,5–4,3 ms CPU con
          `kDetailMin` 0,02, ~4× el presupuesto). Si compensa, subir el detalle (bajar el suelo de
          `kDetailMin`) dentro del presupuesto de ms.
       6. El servidor sigue con la CPU (la referencia); la GPU solo en el cliente.
     · Orden de Andoni para después (2026-10-25: "2,3,6,5,1"): ✅2 límite de HOS aceptado · ✅3 viento a las
       columnas · ⏳6 quitar Gerstner (solo columnas: punto 7 de abajo) · ⏳5 espuma de la física · ⏳1 coste
       en juego (= M4.5). Y servir HOS por Froude (render + colisión).
     · ⏳ UN MAR VIVO CON MEMORIA (2026-11-04, Andoni: "clima a ritmo físico" + "reproducir su pasado"). Fuera las 4
       bandas de viento fijo mezcladas por el viento de cada punto (sin memoria: amainaba y el mar desaparecía; dos
       mares sumados). Ahora `OpenSea` lleva UN mar (`kBands` = 1, también en `lib/open_sea.glsl`; sin mapa de viento):
       · su física va con el viento REAL junto a la cámara (velocidad y dirección, `driveWind`: cada 2° o 2 %);
       · el trozo se DOBLA cuando el mar crece, con la regla del arranque, ahora en `HosOcean::needsDoubling[Of]` (Hs
         del espectro, por Parseval: el espejo y el estado de la GPU no tienen η al día); amainando no dobla;
       · LA VALIDEZ al cambiar de malla (`resizeBand`): ninguna con k_máx·Hs > 2;
       · EL PASADO AL LLEGAR: arranca `kReplayHours` (6 h) antes, por Froude al viento de entonces, y corre ese pasado
         con el viento que hubo (copia del clima, `m_wx`; determinista) a N 64 y `kReplaySubsteps` (32) subpasos por
         frame; sin dibujar ni nadar hasta estar al día; luego a la malla del juego. Lo mismo tras una pausa larga.
         `HARUKA_SEA_REPLAY_H` / `_N` / `_SUBSTEPS`.
       Test `hos_storm_memory` (del mar arrancado a N 64: 300 s de temporal y amaina a 0,5 m/s 10 min): Hs 0,311 →
       0,287 m (92 %), λ pico 16,2 m igual, trozo igual; contraprueba (el mar del viento de ahora) 0,006 m.
       VISTO EN EL JUEGO (04-11, 31.08,126.06, estado viejo de Jeffreys): arranca 6 h antes a 5,3 m/s (trozo 90 m), se
       pone al día en 65 s de juego (subpasos por frame por un presupuesto de carga de 30 ms de GPU, `kReplayBudgetMs`;
       con 32 fijos eran 17 ms y 83 s), afina a N 256 → el lazo lo deja en 128 (0,36 ms), escalera 2-3 niveles, rms 1
       cm a 4-5 m/s (el viento flojo del clima), sin reventar. Arreglado: el lazo de ms saltaba 128 ↔ 256 cada 3 s
       (ahora sube solo si ×`kUpCost` cabe) y cada cambio de malla rehacía la escalera (ahora solo al cambiar el trozo).
       POR VER: la carga (65 s) es larga — horizonte (6 h) a decidir con Andoni; la racha global del clima (±25 % cada
       ~3 s) llega ahora a la física del mar (3,6 → 5,2 m/s en 5 s); el estado nuevo (Plant) en `bakes/hos_sea.bin`
       cuando acabe el arranque.
     · ⏳ HOS EN EL JUEGO (2026-10-27, Andoni: HOS antes que quitar Gerstner, para que el mar no quede liso;
       "HOS sería mejor completo ... por ms ... opciones/parámetros para acotarlo"). En la CPU no cabe: el
       arranque gastó 18 344 s de CPU para 20 387 s de mar (≈0,9 s/s ≈ 15 ms/frame repartidos) frente a 1 ms.
       → HOS COMPLETO EN LA GPU, con los mandos que mueva el lazo de px/ms: N (64/128/256), orden M (1-3),
       paso exterior, bandas de viento. Froude exacto pide un estado por banda (uno solo escalado en espacio
       da la velocidad de las olas mal por U'/U). Estimado: ~80 FFT de 512² por subpaso a N256/M3, 3-5 ms
       de GPU cada ~0,4 s de mar → ~0,1-0,3 ms/frame repartido por etapas. En float (la RX 6600 va a 1/16
       en double); el cliente no tiene que salir idéntico (nota de red), el servidor valida por la envolvente.
       Hitos: H1 núcleo (FFT 2D genérica + lado derecho + RK4 con factor integrante + sumidero) igual que
       `HosOcean` en un test · H2 aire (Jeffreys + ráfagas) · H3 roturas en la GPU · H4 en el juego: bandas
       desde el clima cargadas del estado `hos_sea_n256seed.bin` escalado por Froude, lazo de ms, render y
       colisión del MISMO campo (vuelta asíncrona como M4) · H5 acople con las columnas en la costa (kh < 3).
       ✅ H1 (2026-10-27): `Renderer/GpuHosOcean` + `assets/shaders/hos_ocean.comp` (pases punto a punto: rellenar,
       ×k, productos, Zakharov, factor integrante, sumidero) + `assets/shaders/fft2d.comp` (GENÉRICA: varias
       líneas por grupo, hasta 8 rejillas por dispatch, twiddles en double desde la CPU). El paso se arma UNA
       vez como lista de pases con UBO estático (335 por subpaso a M 3, 94 UBOs distintos) y se repite. Test
       GPU `HosGpuStep` (grupo agua, GL y Vulkan): desde el mismo estado, lineal 7,6e-6 y no lineal M 3 8,7e-6
       de diferencia relativa en 20 s, misma Hs al 1e-4; N 256 M 3 8,6e-7.
       COSTE (Vulkan, timestamps, N 256 M 3, 2 subpasos = 0,4 s de mar): 25,7 → 16,0 ms de GPU (CPU: 1 164 ms
       en un hilo). Medido: las FFT eran ~80 % y van por TRABAJO, no por dispatch (rejilla suelta 0,137 ms,
       en tanda de 5 0,095); la división entera por butterfly era un tercio (→ desplazamientos); varias
       líneas por grupo: 2048/n la mejor (barrido en el shader). NO era: el acceso por columnas (sin cambio)
       ni la barrera de Vulkan ALL_COMMANDS (con una solo de SSBO, igual: quitada).
       ✅ (2026-10-27) PAREJAS: los campos en puntos (todos reales) van de dos en dos en una FFT compleja, sin
       las dos derivadas de φs repetidas, y cada etapa del lado derecho es UN pase punto a punto (18 → 9 FFT
       y ~60 → 7 pases por lado derecho; 335 → 99 por subpaso; rejillas 21 → 10): 16,0 → 8,35 ms. RADIX 4 en
       `fft2d.comp` (dos etapas en registros, media barrera): → 6,9-7,2 ms. Misma diferencia con la CPU
       (8,6e-6 a M 3). = ~0,29 ms/frame a 60 fps con la malla más alta.
       ✅ H2 AIRE (2026-10-27): `GpuHosOcean::setWind` (lo toma de la CPU en `load`). Jeffreys modo a modo en el
       pase final; ráfagas de Phillips con el MISMO ruido que la CPU (hash de 64 bits hecho con 32 bits:
       `umulExtended`, sin int64; campo a 6,6e-11 del de la CPU) y el MISMO calendario de renovación (la CPU lo
       repite al lanzar, en double, por evaluación: `uEvalK/Shift/Wt`), en la parte B de la FFT de φ² (sin FFT
       de más). Tabla de nodos del ruido (`O_GUST_LAT`, Σ P² ≈ 22 000 por renovación) + interpolación por punto:
       el hash en cada punto eran +3 ms, ahora +1,4. Test: Jeffreys solo y con ráfagas, 1,2e-5 de diferencia
       (GL y Vulkan). ⚠️ Cazado: el filtro de la CPU deja el modo k = 0 de las ráfagas (presión media: sube φs
       entero, un gauge que no mueve el agua); la GPU lo quitaba y φ salía un 1 % distinta con η igual.
       Coste N 256 M 3 con viento: 8,1-8,4 ms por 0,4 s de mar (~0,35 ms/frame).
       ✅ H3 ROTURA (2026-10-27): como `HosOcean::detectBreaking` al principio de cada subpaso. `O_BRK_SPEC` (señal
       analítica + pendientes, 7 FFT en tanda) → `O_BRK_SCAN` en UN grupo, en el MISMO orden que la CPU (Tian en
       orden de malla, luego Barthelemy; "dentro de otra" cuenta las nuevas): 256 hilos evalúan 256 puntos y el
       hilo 0 acepta en orden → `O_NU` (ν por punto) → 2ν·∇² en el lado derecho ((∇²η, ∇²φs) en la primera tanda
       de FFT). Roturas residentes en la GPU (binding 5, 2 048 como mucho); cuántas, en `collect`. Test: mar
       empinado (k·Hs/2 0,25) 20 s: 200 roturas en CPU y GPU (196 Barthelemy, 4 Tian, IGUALES), η a 2,2e-5, Hs
       0,5879 sin rotura → 0,5694 con ella (contraprueba). Coste N 256 M 3 con viento y rotura: 9,9 ms por 0,4 s
       (~0,41 ms/frame). Palanca pendiente: la detección solo necesita los N² puntos del estado y hace sus 7 FFT
       en la rellenada (4×). Siguiente: H4 en el juego.
       ⏳ H4 EN EL JUEGO (2026-10-27, Andoni: "bandas de viento"). HECHO, SIN PROBAR EN EL JUEGO:
       - `HosOcean::froudeScale` (exacto: test `hos_froude_scale`, s = 2 bit a bit, mismas 61 roturas;
         contraprueba φ ×s² en vez de ×s³ 0,22 m) y `HosOcean::coarsen` (N/2).
       - `GpuHosOcean` A GOTEO: `beginSubstep` + `recordPasses` (un subpaso repartido en frames: ningún frame
         paga los ~5 ms) y `display` cada frame: los DOS últimos estados enteros llevados a la hora del frame con
         la parte lineal y mezclados por la hora. Test: goteo = de golpe bit a bit; la vista en los extremos ES
         la física y no salta al llegar el siguiente (0,0 m); contraprueba: UN estado llevado h segundos se
         separa 3,2 cm de una ola de 22 cm (lo no lineal de 0,2 s: saltaría 4 veces por segundo).
       - `World/Water/OpenSea` (detrás de `HARUKA_WATER_HOS=1`, con `HARUKA_WATER_COLUMNS=1`): 4 bandas
         (2,5/5/10/20 m/s) cargadas del estado arrancado (`HARUKA_HOS_STATE`, o `bakes/hos_sea.bin`, o
         `assets/water/hos_sea.bin`) a N 128 (`HARUKA_HOS_N`) y escaladas por Froude; mapa de viento del clima
         (equirect 128×64, en rueda) en CPU y GPU; activas solo las bandas del viento a la vista (cámara + anillos
         a 20 y 60 km); dirección = la del viento junto a la cámara como viento de la FÍSICA de cada banda (si
         gira, el mar responde, no se gira el dibujo); trozo anclado bajo la cámara, recentrado cada 1 km con
         desplazamiento por banda (continuo); apagado donde fondo < ~λp/2. Render: `lib/open_sea.glsl` en
         `terrain_node_water.vert` (rama del estado: cota + pendiente en la normal), UBO 27 + SSBO 22/23 con
         rellenos. Colisión: `OpenSea::elevationAt` en `sampleWaterLevel` (la cota de la GPU devuelta un frame
         después, mismas cuentas).
       - ⚠️ El estado arrancado se copió a `Survival/build/bin/bakes/hos_sea.bin` para probar; cómo se distribuye
         (assets del motor, 2 MB) lo decide Andoni.
       ✅ VISTO EN EL JUEGO (2026-10-27). Funciona (vista 8 de `HARUKA_TERRAIN_V5_DEBUG`: todo el mar por la rama
       del estado; vista 7: la normal se mueve), pero Andoni: "el oleaje es minúsculo y no veo olas como tal".
       Medido, cuatro causas que se suman: (1) en 31.08,126.06 se nada en la COSTA (pocos m de fondo): HOS es
       agua honda y se apaga ahí (H5 pendiente); (2) el viento del juego es 3-5 m/s → Hs ~9 cm en el nuestro;
       (3) el mar arrancado va −64 % de Hs frente a lo observado (límite del HOS aceptado el 25-10): a 14 m/s Hs
       ~1,2 m frente a ~4 m real; (4) con N 128 no quedaba ninguna ola de < 5-20 m: solo ondulaciones largas
       (pendiente 5-6 %). Arreglado de paso: el mapa de viento se subía una vez y en Vulkan un Dynamic lleva una
       copia por frame (ahora cada frame). Captura: `HARUKA_HOS_WIND=<m/s>` fija el viento que lee el mar.
       ✅ N 256 por defecto (la nativa): algo más de relieve lejos, sigue suave cerca. 0,9-1,4 ms de GPU/frame con
       dos bandas a 14 m/s (45,10).
       ⏳ REGLA (Andoni, 27-10): "no tiene que estar especificado/hardcodeado que son olas, son fluidos". Fuera la
       "capa de olas cortas" (otro mar encima sin interactuar = dos fluidos pegados, pensar en olas). Revisado lo
       de H4 con esa regla, también va contra ella: el APAGADO por λp (`OpenSea::taper`, smoothstep de fondo/λp) y
       la MEZCLA de bandas por viento (suma con pesos de dos estados): sirven de andamio, no son el fluido. Lo que
       queda, todo del MISMO fluido:
       (a) RESOLUCIÓN del mismo fluido por px/ms (N 256 → 512/1024 donde los píxeles lo pidan y el ms lo deje):
           lo corto aparece porque la malla lo contiene, no porque se añada.
       (b) H5: UN fluido de lo hondo a la orilla — HOS y columnas intercambian el MISMO estado en su frontera
           (por validez física, kh), sin desvanecer nada a mano (quita `taper`).
       (c) EL DÉFICIT DEL ARRANQUE es del solver: el aire no llega a meter energía en las escalas cortas (límite de
           validez del HOS en la escala de la malla). Arreglarlo en la física del aire/agua, no reescalando.
       (d) Las bandas: mientras existan, que el reparto salga de la física (el viento que hay), y buscar cómo pasar
           a un estado de fluido por sitio sin sumar mares (pendiente de diseñar con Andoni).
       ⏳ H5 EN MARCHA (2026-10-27, Andoni: "si"):
       ✅ El CAUDAL de la columna del HOS en la vista de la GPU (Q̂ = i·k̂·φ̂s·tanh(kh), del mismo potencial, con φ
          mezclado igual que η): test `HosGpuStep` 4e-8 frente a la serie de Fourier (contraprueba de signo 0,55).
          `OpenSea::stateAt` (η, Q en el mundo, λ) con la vuelta a la CPU de las dos rejillas por banda.
       ✅ `WaterColumns::setRelaxation`: las celdas (y sus caras) se acercan al estado de fuera un α·w por paso
          (α = 1 − e^(−dt/τ)), al principio del paso (las forzadas se despiertan ese paso; la GPU asíncrona lo
          recoge con su subida por diferencias). Test `columns_relax_coast` (canal 20 m + talud 1:20): donde manda
          el de fuera las columnas lo siguen a 5 mm rms de 0,25 m; cruza lo hondo libre (0,253) y llega a 5 m de
          fondo (0,257); volumen 1e-4; sin relajación no llega nada. 173 tests de columnas OK.
       ✅ En el juego: el mar abierto se dibuja (y se nada) donde las columnas NO pueden contener ese fluido
          (resolución: `OpenSea::drawWeight`, celda/λ de 1/8 a 1/4; la celda de columnas del nodo va en `misc.z`
          desde `PlanetWater::view`), y las columnas se relajan hacia él donde SÍ pueden y el fondo es hondo para
          ellas (kh 2 → 3, el límite de una capa no hidrostática): la misma frontera vista desde los dos. FUERA el
          apagado por λp. Con la celda mínima de 4 m las columnas aún no contienen el mar de 10 m/s (λp 16 m):
          hoy la costa lleva el HOS (física de agua honda) hasta que afinen (px/ms, punto (a)).
       VISTO (31.08,126.06, 12 m/s): la vista 7 (normal) ya enseña el mar en la costa (antes lisa); la imagen
       sombreada casi no: mirando abajo desde el nadador domina el color del agua y la normal apenas cambia la luz.
       PENDIENTE: (1) el sombreado (cuánto lee la luz la forma de la superficie); (2) franja oscura en el horizonte
       a 12 m/s; (3) coste 2-4 ms con bandas de poco viento (trozos de 20 m: ω alta, subpaso 0,1 s) → lazo de ms;
       (4) columnas más finas que 4 m cerca de la cámara para que la orilla sea de ellas.
       ✅ (27-10) La franja oscura del horizonte: `harukaOceanShade` decidía "bajo el agua" POR FRAGMENTO (una cresta
          lejana que asoma tras el horizonte se ve desde debajo de su plano tangente); ahora lo decide quien llama
          (`eyeInWater`; el pase de agua lo sabe por la CPU: ojo frente a la cota que se nada, `WaterDraw.y`; −1 =
          la regla de antes). Visto: el nadador SUBE Y BAJA con las olas (ojo de −0,96 a −0,13 m, 5-24 cm sobre su
          agua): la colisión es el mismo campo que se dibuja.
       ✅ (27-10) La normal por píxel a media distancia volvía a NINGUNA pendiente de mar (`− gSea·keep`) en vez de a
          la del vértice: el mar salía liso (1 nivel de luz de variación → 5-7).
       ⏳ POR QUÉ AÚN NO HAY "OLAS COMO TAL" (Andoni: "lo que haga que haya posibilidad de olas como tal"), medido:
          la pendiente rms de nuestro mar a 12 m/s es ≈ 0,04 (λ 30-60 m, σ 0,25 m) y la de uno real ≈ 0,25 (Cox-Munk,
          σ² ≈ 0,003 + 0,00512·U): la ponen las escalas cortas (cm-m), que la malla no tiene; y la energía va −64 %
          (a 3-5 m/s, Hs ~10 cm frente a ~0,5 m real). LA MISMA RAÍZ: el viento mete su energía en λp/9..λp/2 y el
          trozo no lo tiene, así que el mar crece poco. Más N en el mismo trozo NO: la serie HOS diverge en la escala
          de la malla con mar empinado (k_máx·Hs ≤ 2: con Hs 1 m, celda ≥ ~1,6 m).
          PROPUESTA: un DOMINIO FINO del MISMO fluido que viaja sobre la superficie del grueso (su cota medida desde
          ella, no desde z = 0: esquiva el límite), con el movimiento, la aceleración y la pendiente del grueso como
          fondo, lo corto resuelto con su física y su viento; DE IDA Y VUELTA (lo que el viento mete en lo corto pasa
          a lo largo: es como crece el mar de verdad). Validación como test (crecimiento por fetch, pendientes de
          Cox-Munk), nunca como entrada. Arranques largos de CPU para probarlo.
          Andoni (27-10): "antes, lo barato" (el lazo de ms y columnas más finas en la orilla); el dominio fino después.
          ⏳ (30-10) EL DOMINIO FINO, EN MARCHA. Andoni eligió el diseño A ("dos lupas") y dejó lanzar los arranques largos.
          Antes, el punto (a) (más malla en el mismo trozo) se descartó MEDIDO: el estado servido (N 256, L 326 m, Hs 0,42
          m a 10 m/s) está en k_máx·Hs = 1,02; N 512 → 2,05 (donde el arranque reventó), N 1024 → 4,1; y con el mar a su
          tamaño real ni N 256 valdría. Hitos:
          ✅ F1 EL MARCO (`HosOcean::setRide`): un trozo MATERIAL pegado a la superficie de otro mar: g_eff normal a ella
             (en la superficie libre la fuerza tangente es 0: la inclinación se va sola), su lado se estira con el flujo
             largo (los k se mueven), su agua se aplasta (−(exx+eyy)·η). Ninguna fórmula de olas. La cuenta de energía da
             dE/dt = −(3/2)·D·E (= −E·div u − S_xx·∂u/∂x) y con la acción a, k ∝ 1 + ε·cos θ. Test `hos_riding_modulation`
             (ola corta de 0,25 m sobre una de 40 m): modulación 0,0500 / 0,1000 con ε 0,05 / 0,1 (Longuet-Higgins y
             Stewart: lo mismo), en fase, k igual; sin marco 0. Sin estirar, los k bit a bit como antes.
          ⏳ F2 GRUESO → FINO (CPU):
             ✅ `HosOcean::frameAt(x, y, kMax)`: el marco lineal de un mar en un punto (u = ∇φs, e_ij = −k_i·k_j·φ̂,
                a_z = −g·Kt·η̂), solo modos |k| ≤ kMax. Test `hos_surface_frame` (ola en x y en diagonal + una corta
                excluida): 1,7e-15.
             ✅ `Physics/Fluid/FineSea`: el trozo fino material (sigue un punto de la superficie gruesa, marco de
                principio a fin del paso interpolado en el RK4, ejes del trozo = viento, sin cizalla). RE-ANCLAJE: en un
                mar aleatorio el estiramiento acumulado camina al azar (mezcla); se devuelve ln(L/L0) a 0 con τ 60 s.
                Contraprueba `fine_calm_coarse`: grueso en calma → el HOS de siempre bit a bit (0 de 1024 modos).
             ⏳ ARRANQUE (`fine_spinup`, Andoni dejó lanzarlo): grueso = hos_sea_n256seed (10 m/s) a N 128, fino L/32 =
                10,2 m, N 128 (celda 8 cm), desde la CALMA. 1,45 s de CPU por s de mar. En 20 s: aún calma (la semilla de
                Phillips tarda, como el grueso: g·t/U ~400-800), estiramiento 1,2 %. LANZADO 30-10 a 3600 s:
                `cd build && FINE_SPINUP_T=3600 FINE_SAVE=bakes/fine_u10 ./bakes/fine_bin/haruka_tests fine_spinup >
                bakes/fine_u10.log` (relanzar = sigue). Mide: pendiente² total frente a Cox-Munk (0,054; solo grueso 0,0025).
                PARADO por Andoni en t 300 s (g·t/U 294): el fino AÚN EN CALMA (Hs < 5e-5 m), grueso 0,0021. Punto de
                control en bakes/fine_u10_{fino,grueso}.bin (relanzar el comando sigue desde ahí). Por mirar antes de
                relanzar: si la semilla (ráfagas de Phillips) levanta algo en un trozo de 10 m (el grueso desde la calma
                iba retrasado hasta g·t/U ~400 con la misma celda; si a ~800 sigue en 0, es la semilla, no el tiempo).
                MIRADO (30-10 noche, Hs ahora en %e): NO es 0, crece EXPONENCIAL (Jeffreys sobre la semilla forzada):
                Hs 4,26e-5 m (330 s) → 7,78e-5 (390 s), ×1,83 en 60 s (energía e-fold ~50 s); pendiente² 2,65e-9 →
                1,24e-8 (×4,7: lo corto crece más deprisa, como Plant). La semilla arranca a ~p/(ρw·g) ≈ 5e-5 m: es
                tiempo, no un fallo. Estimado: se nota hacia t ~900-1000 s. RELANZADO desde 390 s a 3600 s (mismo
                comando, binario nuevo en bakes/fine_bin, log añadido a bakes/fine_u10.log).
                RESULTADO (desde la calma): lo exponencial acaba a ~800 s; la PENDIENTE² SE QUEDA en 0,017-0,020 (la
                frena la rotura; Cox-Munk 0,054 cuenta también lo < 0,64 m que aquí no tiene viento), pero Hs SIGUE
                SUBIENDO (0,068 m a 810 s → 0,139 a 1 230): la energía se amontona en los modos más largos del trozo,
                sin salida (es lo que F3 tiene que llevar al grueso). Desde 810 s k_máx·Hs > 2 (5,5 a 1 230): fuera de
                la validez de HOS, lo de ahí no vale. Sin F3, solo la pendiente² tiene atractor.
                CAOS (Andoni: "se puede crear caos y así reducir la cantidad de días"): `FINE_SEED=s` (+ `FINE_SEED_KH`,
                k_máx·Hs inicial, 1): amplitud plana y fase al azar en los modos con viento (|k| ≤ windKMax), φs = 0.
                Sembrar por pendiente (0,1) dio k_máx·Hs 7 y NaN al primer paso: la semilla la pone la regla de
                validez. 20 s aguanta (kH 0,7, 3 roturas). Carrera a 300 s: bakes/fine_u10_caos.log: pendiente² 0,021
                a 180 s, 0,019 a 300 s = el MISMO tope que desde la calma (que llegó a 810 s): ×4,5 antes. Hs se
                amontona igual (0,095 m a 300 s).
                L/16 N 128 (Andoni: "prueba con 128"; 20,4 m, celda 16 cm, viento desde λ 1,27 m), con caos, 600 s
                (bakes/fine_u10_l16.log, 0,9 s CPU por s de mar): pendiente² 0,0010 → 0,0134 y aplanándose (lo más
                corto, lo que crece más deprisa, aquí no tiene viento); Hs SE AMONTONA OTRA VEZ (0,037 → 0,123 m) y
                k_máx·Hs pasa de 2 a 480 s. Estiramiento 0,001 (el marco solo con λ ≥ 41 m). CONCLUSIÓN: sin salida a
                escalas más largas el trozo fino no tiene estado válido de equilibrio a ningún tamaño: F3 es necesario.
             · Pendiente: viento relativo a la superficie (U − u), cizalla, dónde va el trozo en el juego (bajo la cámara,
                re-sembrado al alejarse).
          ⏳ F3 FINO ↔ GRUESO (Andoni 30-10: "tu recomendación" = fuentes, no relajar el estado como H5; fino L/16 N 128).
             "Un trozo sigue UN punto, el grueso necesita todos": el grueso ya es ESTADÍSTICO (trozo periódico servido
             por todas partes), así que lo que necesita del fino es la estadística por escala, y el trozo material
             recorre todas las fases del grueso (ergódico).
             ✅ `FineSea::exchange` (+ `band`, `Params::exchangeS`/`bandCells`): la banda que tienen los dos (desde donde
                acaba el marco, λ < 2·L_f, hasta 3 celdas gruesas) se intercambia ENERGÍA por intervalo (2 de |k| × 8
                direcciones, en los ejes del grueso): lo que uno tiene de más pasa al otro con τ, cada lado conserva sus
                fases. Conservativo por área. Dirección de cada ola por su par: A = ½(η̂ + i·ω/g·φ̂) hacia +k, B hacia −k
                (el campo sigue real). Intervalo vacío en un lado: espera. Es la SALIDA que le faltaba al fino.
                Test `fine_exchange` (sin pasos, trozo girado 30°): energía +1,75e-15, cada intervalo e^(−t/τ) a 3e-15,
                fuera de banda y lo que no se intercambia bit a bit, hermiticidad 1e-17. `fine_calm_coarse` sigue bit a bit.
             ⏳ Carrera con F3 (`FINE_EXCHANGE=20`, L/16 N 128, caos, 600 s): bakes/fine_u10_l16x.log frente a
                fine_u10_l16.log (sin F3). Se mira: ¿deja de amontonarse Hs del fino (k_máx·Hs < 2)?, ¿sube la banda
                del grueso?, pendiente².
                ❌ MAL (medido 30-10, parada a 360 s): en 60 s pasó 4,65e-2 del grueso al fino (grueso Hs 0,36 → 0,30,
                fino 0,28 m con k_máx·Hs 5,5). `fine_band_budget` (FINE_BUDGET=bakes/fine_u10_l16): la banda del grueso
                tiene ~5 000× la del fino (8,5e-2 frente a 1,7e-5): la banda llega a λ 2·L = 41 m = el PICO del grueso;
                y la energía del fino NO está en sus modos largos (lo supuse sin medir) sino en λ 1-7 m. Rotura en la
                banda ~0 en los dos (0 roturas del grueso en 10 s): no es ella. ERROR DE FONDO: las dos copias son LAS
                MISMAS olas; conservar la suma = doble inercia y fuentes promediadas (cuenta doble todo, viento incluido).
             ✅ (Andoni: "correcto") UN DUEÑO POR ESCALA, hecho: `HosOcean::setForeignBand` (en la banda no pone su
                aire ni su rotura; la viscosidad va aparte solo si hay banda: sin ella, bit a bit), `setBandRates` (tasa
                por OLA, A hacia +k / B hacia −k, dA/dt += ½γA), `sourceTendency` (aire + rotura término a término).
                `FineSea::exchange`: copia (λ ≥ 3 celdas gruesas) del trozo relajada al grueso con τ (el grueso no se
                toca); fuentes del trozo (3-8 celdas gruesas) medidas sobre la copia, promediadas 10 s, al grueso.
                Tests: `hos_band_rates` (×1,648721 = e^(γt); la otra ola ×0,9999999), `fine_exchange` (grueso intacto,
                copia e^-1 a 1e-14, fuera bit a bit, hermiticidad 3e-18, tasas solo en banda, signo del aire 382 olas
                sin fallo). OJO al medir sin pasos: Phillips congelado y el cruce Re(A*·B) del abrigo (gira a 2ω) no
                promedian — la prueba usa solo abrigo y una ola por modo.
                Carrera: grueso N 256, fino L/16 N 128, caos, τ 20 s, 600 s → bakes/fine_u10_f3.log.
                ❌ PARADA (y τ 10/40) a 60 s: fino Hs 0,41 m, k_máx·Hs 8: la copia (hasta λ 41 m) se trae TODO el grueso
                (0,107 = g·Hs²/16). Espectro del servido (N 256): PICO λ 16 m (mar joven, el −64 %); Hs(λ<3,8) 0,007,
                (<7,7) 0,077, (<10) 0,127, todo 0,416 m. Un nivel de celda dx solo aguanta Hs ≤ 2·dx/π en su η (16 cm →
                0,10 m: del grueso solo caben λ ≲ 8 m). LÍMITE DE FONDO: cada lupa lleva en su η solo lo que cabe en su
                celda; lo más largo, en el marco (λ ≥ 2·L) → la lupa PEQUEÑA, ~20-30 celdas (16 cm → L ≈ 5 m, N 32), y
                varios niveles hasta los cm (×8-16 cada uno; `FineSea` se puede pegar a otro `FineSea::sea()`).
             ✅ LA CASCADA DESDE LO CORTO, medida: `HosOcean::nonlinearTendency`; en `exchange`, lo no lineal de la copia
                del estado entero menos el del estado sin lo corto; con `Params::cascade` (FINE_CASCADE=1) pasa al grueso
                como tasa en toda la copia. Test `fine_cascade` (sin olas cortas ~0: 3,9e-20 frente a −4,2e-7). Sin medir
                aún en un estado válido.
             · PROPUESTA (pendiente de Andoni): el tamaño de cada lupa por la regla de validez (L máximo con k_máx·Hs ≤
                2); primer nivel 16 cm, L ≈ 5 m, N 32; carrera F3 y luego con cascada.
             · (lo de antes, ya hecho) PROPUESTA: UN DUEÑO por escala. Grueso N 256 (el servido, celda 1,27 m); banda de 3
                celdas gruesas (3,8 m) a L_f/2 (10 m), lejos del pico; en el fino la banda es COPIA que sigue al grueso
                (no conservativa); el grueso recibe por intervalo las FUENTES que mide el fino (viento + rotura, término
                a término) y apaga las suyas en la banda. Falta: la cascada desde lo corto (medirla aparte).
          ⏳ (31-10) LA ESCALERA DE LUPAS (`Physics/Fluid/SeaLadder`; Andoni 31-10: tamaño de cada nivel DEL ESPECTRO DEL
             PADRE, nivel capilar DESPUÉS, validar con Cox-Munk CON MANCHA ahora (0,008 + 0,00156·U) y LIMPIA cuando haya
             capilar). Hecho: `SeaLadder` (niveles `FineSea` encadenados, `sizeFor` = la L más grande con
             k_máx·Hs_padre(λ < 2L) ≤ `khTarget`, entre 3 celdas del padre y 4× más fino; si no hay, la más pequeña,
             marcada), marco ENCADENADO (`SurfaceFrame::g`: un nivel siente g_eff y estiramiento de todos los de encima;
             sin marco bit a bit), `ownedBand`/`meanSquareSlope` (cada escala UNA vez, en su dueño), `FineSea::seedChaos`
             (directo en Fourier; `fine_spinup` lo usa). Tests: `ladder_calm_nested` (bit a bit), `ladder_sizing`,
             `ladder_spinup` (`LADDER_T`, `_N`, `_SEED`, `_TAU`, `_KH`, `_GROW_S`, `_DT`). Los F de siempre siguen OK.
             ❗ MEDIDO: con N FIJO (32) LA REGLA NO SE PUEDE CUMPLIR en un mar saturado. Con espectro de Phillips
                (|η̂|² ∝ k⁻⁴) k_máx·Hs(λ < 2L) NO depende de L (test: 0,447 / 0,424 en toda la rejilla): vale
                ≈ √B·λ_c/dx, es decir, un nivel solo aguanta en su η olas de λ ≲ 2/√B celdas (B 0,007, el que alcanzó el
                trozo fino: ~24 celdas) → con el marco desde 2L, L ≲ 12 celdas: N 8-16, no 32. El grueso servido está en
                B ≈ 0,001 (joven): sobre él el nivel 0 sale en el mínimo (3,8 m, k_máx·Hs del padre 1,97).
                `ladder_spinup` 10 s (N 32, paso 0,02): estable, nivel 0 k_máx·Hs 0,99 → 0,66 (la semilla se va), total
                0,0035 frente a mancha 0,0236; 9,8 s CPU por s de mar (el grueso N 256 a paso 0,02: ahora 0,1 por defecto).
             ✅ (Andoni: "si") N TAMBIÉN DEL ESPECTRO: `SeaLadder::sizeFor` = la N más grande (32 → 16 → 8) con lado
                válido; si ninguna, 8 en su lado mínimo, marcado. `minRatio` 2,5 (con N 8 el lado mínimo, 3 celdas del
                padre, es 8/3) y TOPE L ≤ L_padre/2 (el marco, λ ≥ 2L, tiene que caber en el padre: sin él un nivel
                sobre otro en calma salía MÁS GRANDE que su padre). Test `ladder_sizing`: saturado ×3 → N 16 válido; ×12
                → N 8 marcado. Sobre el mar servido el nivel 0 sale N 16, L 3,82 m (padre 0,98: válido).
             ❌ 1ª CARRERA (bakes/ladder_u10_n32_revento.log): nivel 0 N 16 válido todo el rato (0,5-0,8); nivel 1 nació
                N 32 (su padre traía 0,25) y sus escalas propias SATURARON: k_máx·Hs 2,3 (30 s) → 6,2 (60 s) → NaN a
                127 s (≈ √B·2N con B ≈ 0,009). El padre no ve lo que el viento levanta en el hijo.
             ✅ LAZO DE VALIDEZ (`SeaLadder::step`, `khLimit` 2): un nivel que lo pasa baja a N/2 (`coarsen`, mismo lado), los
                de debajo se quitan (`dropBelow`, con su banda y tasas) y vuelven a crecer. `HosOcean::remesh` ahora
                conserva el marco y el estiramiento (antes `init` los borraba: un trozo engrosado se soltaba de su padre).
                Test `ladder_validity_loop`.
             ❌ 2ª CARRERA (bakes/ladder_u10_lazo_revento.log): el lazo bajó el nivel 1 de 32 → 16 → 8 y ahí VALE (0,8-1,2,
                suyo 0,010-0,022). Con 3 niveles, a 240 s, TOTAL 0,0241 frente a mancha 0,0236. Pero el nivel 2 nació
                N 8 SIN tamaño válido (su padre traía 2,45 en su banda) y reventó a 280 s (ya en N mínima: sin salida).
                → Arreglo: en N mínima y sin valer, el nivel se QUITA y la escalera no baja de ahí (`maxDepth`;
                `ladder_validity_loop` lo prueba).
             ❗ NINGÚN NIVEL ROMPE (rot 0 en todos, toda la carrera). k_máx·Hs no es pendiente: la rms del nivel 1 es
                ~0,13, lejos de los criterios de rotura (pendiente 0,95, u/c 0,85, crestas de pocas celdas con N 8). Sin la
                microrrotura que frena lo corto, las escalas propias saturan de más (B ≈ 0,017 en el nivel 1 frente a
                ~0,008 real) y eso es lo que saca de la validez a los niveles de debajo. PREGUNTA PARA ANDONI: cómo
                disipar en los niveles pequeños (rotura que no necesite resolver la cresta).
             ✅ 3ª CARRERA (sin saturación, con el quitado; bakes/ladder_u10_sin_sat.log): estable 600 s, pero la escalera
                SE DESMONTA: nivel 2 quitado a 253 s; 2 niveles (N 16 + N 8, celda 10,5 cm) con TOTAL 0,018-0,021 (mancha
                0,0236) hasta 570 s; a 582 s el nivel 0 también pasa de 2, baja a N 8 y se lleva el 1. Sin disipación lo
                corto sigue subiendo.
             ✅ (Andoni: "lo más versátil sin dejarse los dientes en rendimiento") DISIPACIÓN POR SATURACIÓN
                (`HosOcean::setSaturationSink`, Ardhuin et al. 2010 / ST4): Γ = 2,2e-4·ω·((B − B_r)/B_r)², B_r 9e-4,
                B = ∫k³F·cos² en ±80°, por intervalos (razón 1,25 × 10°) en cada subpaso, O(N²). Apagada por defecto (el
                grueso y la GPU igual), encendida en los niveles (`SeaLadder::Params::saturation`), fuera de la banda
                ajena, contada en `sourceTendency`. Test `hos_saturation_sink` (bajo el umbral 0; encima, la tasa de
                sourceTendency a 1 %).
             ✅ 4ª CARRERA (con saturación, bakes/ladder_u10.log): 600 s sin reventar, 2 NIVELES ESTABLES hasta el final
                (nivel 0 N 16 k_máx·Hs 0,7-1,0 y 15 roturas resueltas; nivel 1 N 8 0,5-0,6, su pendiente² 0,002-0,009 frente
                a 0,009-0,015 sin saturación). El nivel 2 nace sin tamaño válido (padre 1,7) y se quita a 256 s igual que
                sin saturación. TOTAL 0,009-0,012 frente a mancha 0,0236: faltan las escalas de < 10 cm.
             ✅ (Andoni: "banda del padre al marco") el corte del marco ya no es fijo: `SeaLadder::frameFor` = el corte más
                bajo (≥ π/L, ≤ 3 celdas del padre) con el que lo del padre por encima cabe en la cota; `sizeFor` lo usa
                si ninguna N vale con el marco de siempre (la opción que MENOS estira el marco, L·k_marco/π); el lazo lo
                prueba antes de quitar un nivel en N mínima. `FineSea::setFrameKMax` + vaciado de esos modos en cada paso
                (con el corte de siempre no hay ninguno: bit a bit). Test `ladder_sizing` (×12 → N 8, marco ×1,25; energía
                en lo corto → marcado). Lo que la dinámica empuja a los modos del marco se pierde (sin medir).
             ✅ 5ª CARRERA (marco con banda, bakes/ladder_u10_marco.log): el nivel 2 NACE VÁLIDO (marco ×1,53, padre 0,22)
                pero pasa de 2 en ~20 s y se quita (231,8 s): lo que sobra son SUS escalas (4-34 cm), el marco no ayuda.
                2 niveles hasta 540 s (TOTAL 0,009-0,0125); a 563 s el nivel 0 salta de 1,0 a > 2 en ~20 s (como en la 3ª
                a 582 s) y baja a N 8. ESTIMA del equilibrio con saturación a λ ~10 cm (Plant γ = 0,04(u*/c)²ω frente a
                ST4): B ≈ 13·B_r ≈ 0,011 → con N 8, k_máx·Hs ≈ 16·√B ≈ 1,7: al borde del límite 2 por la física, no por
                la semilla. Prueba de la semilla (k_máx·Hs 0,1, `LADDER_SEED_KH`) → bakes/ladder_u10_semilla01.log.
                Reventones medidos: 2,3 aguanta, 3,6 revienta en 10 s → el límite real está entre 2 y ~3,5.
             ✅ PRUEBA DE LA SEMILLA (k_máx·Hs 0,1; bakes/ladder_u10_semilla01.log): CONFIRMADO que es la física. Los
                niveles profundos nacen casi en calma (0,03-0,2) y aun así sus escalas propias crecen y pasan de 2
                (172, 208, 217, 324 s); acaba en 2 niveles. (Al engrosar N 16 → 8 se pierde casi todo lo suyo: 0,06.)
             ✅ (01-11, Andoni: "parar en 10 cm y F4") la escalera se queda en lo que aguanta (2 niveles, ~10 cm); lo de
                menos de 10 cm, con el nivel capilar (después).
             (comando de la 4ª:) 600 s, un nivel cada 60 s, caos, τ 20 s → build/bakes/ladder_u10.log (binario
                congelado en bakes/ladder_bin). Se mira: k_máx·Hs de cada nivel ≤ 2, pendiente² total frente a mancha
                0,0236. Relanzar: `cd build && LADDER_T=600 LADDER_GROW_S=60 ./bakes/ladder_bin/haruka_tests
                ladder_spinup > bakes/ladder_u10.log`.
          ⏳ (01-11) F4, LA ESCALERA EN EL JUEGO (`World/Water/OpenSea`, SIN PROBAR EN EL JUEGO):
             · DÓNDE CORRE: en la CPU, en un TRABAJO DE FONDO (`Core::Jobs`, Background) a paso de 0,1 s (`kLadderDt`; cada
               nivel lo parte en ω·h ≤ 2), una escalera bajo cada banda viva; lo que se ve, la foto del último paso
               llevada a la hora del frame con la parte lineal (como `GpuHosOcean::display`). El grueso que ve es un ESPEJO del de la GPU: `GpuHosOcean::requestState`
               cada `kMirrorS` (2 s, la misma petición que el cambio de malla) y entre vueltas `HosOcean::carryLinear`
               (solo los modos del marco; lo demás solo se mira en energía, que lo lineal no cambia). Un paso por frame
               (`SeaLadder::step(dt, avanzaGrueso)`). Crece con caos, un nivel cada `kGrowS` (20 s), hasta `kLevels` (3).
             · DIBUJO: lo SUYO de cada nivel (`ownedBand`) a kUp·N puntos (DFT separable, exacta en Fourier), detrás del
               mapa de viento en el SSBO 23; en mosaico periódico desde su punto material y en sus ejes (encadenados
               nivel a nivel; el recentrado del trozo se descuenta: `Band::wrap`). Solo donde el píxel lo resuelve (celda
               del nivel ≥ píxel, `footM`): en el fragmento (la normal), no en el vértice (la malla no lo lleva).
             · COLISIÓN: `elevationAt` suma los niveles enteros (`levelsEta`, mismas cuentas que `lib/open_sea.glsl`).
             ✅ (01-11) F4b, LA VUELTA AL GRUESO DE LA GPU: `hos_ocean.comp` con banda ajena (`uForeign`: sin ráfagas ni
               abrigo en |k| ∈ [kLo, kHi]) y las tasas ola a ola (SSBO 6, `GpuHosOcean::setForeignBand/setBandRates`;
               `load` las toma de la referencia). En el juego el nivel 0 las mide en sí mismo y las deja en el espejo;
               al acabar cada trabajo de la escalera, si son nuevas (`HosOcean::bandRatesVersion`), van a la GPU
               (`OpenSea::pushRates`; con otra malla en la GPU que en el espejo, sin banda). Test `HosGpuStep` (VK y GL):
               mismo mar que la CPU con banda y tasas (1,5e-5), contraprueba 0,46. OJO, aprendido: las tasas tienen que
               ser de la OLA por dirección (rateA(−k) = rateB(k)); otras dejan el campo no real y la GPU (dos campos
               reales por rejilla) revienta. Diferencia que queda: la viscosidad de rotura en la banda sí va en la GPU
               (la CPU la quita; medido ~0 en la banda, F3).
             · El viento al girar: los niveles no se giran, su viento sí (`SeaLadder::setWind`).
             · MEDIDO (01-11): `ladder_mirror` (config. del juego) 132 ms de CPU por s de mar y banda, en el trabajo de fondo
               (~13 % de un núcleo); casi todo el paso del nivel N 32 (5,3 ms/subpaso; N 16: 1,2). Primera versión con
               un paso por frame y en el hilo del frame: 11 ms/frame → fuera. `exchange` sin tasas al grueso ni medida
               de la cascada (`FineSea::Params::sendRates/measureCascade`, `SeaLadder::Params::coarseRates/
               exchangeEveryS`; por defecto como siempre): 4,3 → ~1 ms. En el juego (31.08,126.06, 10 m/s): 2-3 niveles,
               sin reventar; el frame paga 0,11-0,33 ms (la FFT de las mallas de dibujo; con DFT directa eran 1-8,7 ms).
             ✅ (01-11) EL PASO HOS EN LA CPU, MÁS BARATO (sin cambiar la física; HosGpuStep da las mismas cifras CPU/GPU):
               dos campos reales por FFT (`toPhys2`/`toSpecP2`, como la GPU), las ∂z de cada φ^(m) una sola vez (`m_D`:
               las usaban φ^(m+1) y W por separado), FFT solo donde hay algo (`inverseBand`/`forwardBand`), columnas
               fila contra fila (vectorizadas) y sin `pow` en la tabla de ∂z. Medido (`hos_cost_small`, máquina libre):
               nivel N 32 5,5 → 2,5 ms/subpaso, N 16 1,24 → 0,60; escalera (`ladder_mirror`) 136 → 62 ms de CPU por s
               de mar; grueso N 256 en CPU 1318 → 435 ms/paso; suite Physics/Fluid 907 → 488 s. Lo que queda: FFT ~40 %,
               cuerpo del lado derecho ~18 %.
             ✅ (01-11) LAS RÁFAGAS, BIT A BIT IGUALES Y CASI GRATIS (`refreshGusts`): octavas con P = 1 (más largas que el
               trozo: ruido constante) sin recorrer puntos, x e y del ruido por columna y por fila, hashes de los P×P
               nodos en tabla, filtro con FFT por banda, y nada con Phillips 0. Huellas del estado idénticas en los 8
               casos de `hos_cost_small` (`HOS_COST_SUM=1`). Ráfagas ~0,5 → ~0,03 ms/subpaso; N 32 2,45 → 2,0 ms/
               subpaso; escalera 62 → 51 ms de CPU por s de mar. Suite Physics/Fluid 209 OK.
             ✅ (01-11) LA FFT Y EL CUERPO DEL LADO DERECHO, BIT A BIT IGUALES (huellas de `hos_cost_small` idénticas):
               FFT: etapas radix 2 de dos en dos (4 filas por pasada, mismas cuentas), twiddles seguidos por etapa, w = 1
               sin multiplicar, pase de filas como columnas tras `transposeRev` (trasponer + bits invertidos en una
               pasada); repartir la FFT solo con n ≥ 512 (`Fft2::kMinParN`: a 256 los ayudantes tardaban más en despertar
               que el pase y repartida iba más lenta). Cuerpo: multiplicadores reales/imaginarios con aritmética real
               (`Mul`, sin el producto complejo ni su NaN), −k², −k y pad/unpad en tablas, bucles vectorizados, las
               pasadas de W/W²/tendencias por tramos repartidos. N 32 2,0 → 1,38 ms/subpaso (desde 5,5 hoy), N 16
               0,39 → 0,35. `hos_cost_small` mide también la FFT sola en serie y repartida.
             ✅ (01-11) EL RESTO DEL PASO, BIT A BIT IGUAL: los coeficientes de la parte lineal (cos/sin por modo) una vez
               por τ mientras no cambien las ω (el RK4 usaba h/2 y h 6 veces por subpaso), `maxOmega` guardado,
               `dzMult(k, 1)` sin `pow`, vectores del RK4 de la casa. N 32 1,38 → 1,29 ms/subpaso (orden 1: 0,44 →
               0,26). `hos_parallel_same` pasa a N 256 (la malla en que se reparte: x1,5; con N 128 la FFT ya no se
               reparte y el reparto daba x1,0-1,2, en el filo del test).
             ✅ (01-11) LA SATURACIÓN, BIT A BIT IGUAL: intervalos guardados mientras no cambien los k (`saturationBins`; con
               marco se rehacen cada subpaso), convolución sin los pesos cero, una exp por intervalo al aplicarla, sin
               reservar memoria. Ya era poco: 0,050 → ~0,042 ms/subpaso en N 32 (~3 % del paso). Lo que queda son los
               log/atan2 de los intervalos, que con el trozo estirándose hay que rehacer (más barato cambiaría algún modo
               de intervalo en las fronteras).
             ✅ (01-11) Y LOS INTERVALOS SIN log NI atan2, BIT A BIT IGUALES: el anillo una vez por (|i|, |j|) (|k| es el
               mismo double con los cuatro signos) y por comparación con los bordes kMin·1,25ʳ; la dirección por el
               cuadrante (signos) y productos cruzados con los bordes de 10°; los ejes, cuatro constantes. Se fía solo a
               más de 1e-9 de un borde (la cuenta de siempre yerra ~1e-14); si no, log/atan2 de siempre: 0 modos en
               `hos_cost_small` (`saturationFallbacks`). `HOS_SAT_VERIFY=1` compara cada modo con la cuenta de siempre:
               0 discrepancias en hos_saturation_sink, ladder_*, fine_*, hos_cost_small. (Comprobado aparte que en esta
               libm atan2(−y, x) = −atan2(y, x) bit a bit, ~3·10⁶ pares.)
             ✅ (01-11) La detección de roturas sin atan2 ni cos por punto (cos(arg Z) ≥ 0,92 como (Re Z)²/|Z|² frente a
               0,92², con margen y la cuenta de siempre dentro): mismas roturas (233, 42,0 %; 4 a N 256), mismas huellas.
             · PENDIENTE: VERLO de cerca sobre agua honda (con la captura automática la cámara queda bajo el agua en
               31.08,126.06, y en la orilla 31.08,126.10 el HOS está apagado por el fondo). 
          · Validación: pendientes de Cox-Munk, crecimiento por fetch (JONSWAP), energía sin viento.
       ✅ (27-10, SIN PROBAR EN EL JUEGO) EL LAZO DE MS del mar abierto: ms de GPU de `agua.marAbierto` por ventanas de
          1 s frente a `HARUKA_HOS_BUDGET_MS` (1 por defecto); por encima, la banda más cara (la de menos viento: trozo
          pequeño, subpasos cortos) baja su malla a la mitad; con holgura (< 60 %), la de más viento sube (hasta la del
          estado, 256); uno a la vez, 3 s entre cambios. El cambio: `GpuHosOcean::requestState`/`pollState` (la vuelta
          del estado sin parar el frame), `coarsen`/`refine` exactos en los modos que quedan, `load`. Cada banda con su
          malla: el hueco del buffer es el de la más fina, la malla de cada una va en `uSeaBandK[b].y`. GL no tiene
          timestamps: ahí la malla no se mueve.
       ✅ (27-10, SIN PROBAR EN EL JUEGO) `PlanetWater::kMinCellM` 4 → 1 m: el reparto por px y su lazo de ms deciden
          cuánto se afina junto a la cámara.
       ⚠️ `columns_cost_awake` 18,5-19,6 ns (umbral 18) también con la máquina libre; A/B intercalado con un binario SIN
          la relajación: igual (18,5-19,6 frente a 18,5-18,8) → no es la relajación; ya estaba (¿otro cambio sin
          commit, o la máquina?). Pendiente de mirar aparte.
       MEDIDO EN EL JUEGO (27-10, máquina libre, 31.08,126.06):
       - Lazo de ms del mar abierto: bajaba todas las mallas a 32 con el coste clavado en 1,3-1,6 ms y el mar
         desaparecía (rms 0,5 cm a 12 m/s): había un COSTE FIJO — la vuelta a la CPU copiaba el hueco entero de cada
         banda (2 × 512², ~8 MB/frame). Arreglado (solo lo que usa la banda) → 1,1 ms con mallas 128/256 a 12 m/s, rms
         0,13 m. Suelo del lazo: malla 128 (`kMinN`).
       - Columnas con celda de 1 m: 100-150 ms/frame en CPU con 12 m/s (la relajación despierta teselas de nivel 18
         con su solve no hidrostático); con las columnas en GPU (`HARUKA_WATER_GPU=1`) Vulkan avisó "anillo de
         descriptor sets agotado: > 2048 draws" y un frame tardó 2 s (sin reinicio de la GPU en el kernel): cada
         dispatch consume un set (UBO por pase), y el solve NH (~11 pases × hasta 200 vueltas) + el goteo del HOS
         pasan de 2048. VUELTO a 4 m: 0,7-1,3 ms/frame (picos 17-20 ms), igual con y sin mar abierto.
       SIGUIENTE para que la orilla sea de las columnas: (1) el RHI de Vulkan sin un set por dispatch (o un tope de
       dispatches por frame del que se entere quien graba), (2) el solve NH de las columnas finas en la GPU, (3) bajar
       `kMinCellM` con el lazo de ms decidiendo.
       ⏳ (27-10, Andoni: "arregla primero este problema de rendimiento") (1) DISEÑO, SIN EMPEZAR: caché de descriptor
          sets POR CONTENIDO en `VKContext`. Hoy cada bind tras un draw estrena un set del anillo (`nextDescSet`,
          `kDescRing` 2048 por frame en vuelo; cada set reserva 96 descriptores) y `flushShadowInto` + escritura por
          bind. Cambio: los `bind*` solo actualizan `m_shadowUbo/Ssbo/Tex` y marcan sucio (la transición de layout de
          `bindTexture` se queda); `ensurePipeline` busca un set con EXACTAMENTE ese estado (hash de los tres mapas +
          comparación completa contra colisiones) en un pool PROPIO; si no, escribe uno nuevo y lo guarda (nunca se
          reescribe: sin update-after-bind). `forgetBuffer`/`forgetImageView` lo sacan de la caché (índice inverso
          VkBuffer/VkImageView → claves) y lo liberan tras `kMaxFrames` (cementerio con su frame); `remapBuffer` igual.
          Pool lleno: echar los no usados en `kMaxFrames`; si no, el anillo de siempre. Reset de `m_curSet` al empezar
          el frame (VKDevice.cpp:2100) sigue. Los programas del HOS y el solve NH repiten ~100 estados: de miles de sets
          por frame a decenas. Test: los GPU de agua (`HosGpuStep`, `ColumnsGpuStep`) + suite RHI con validación.
          ✅ HECHO (27-10): `VKContext::cachedSet` (+ `dropFromCache` desde `forgetBuffer`/`forgetImageView`,
          `reclaimCache`), pool propio de 4 096 sets. Suite RHI de Vulkan con validación: 910 OK · 11 fallos (los de
          siempre: 3 APIC + 8 nubes), las mismas 4 VUID, ninguna nueva. En el juego (columnas en GPU + mar abierto a
          12 m/s, lo que antes desbordaba): sin aviso de anillo, sin frames de segundos, sin nada en el kernel (el del
          22:34 sí dejó `ring gfx timeout` en el kernel: era peligroso). Mar abierto 1,1 → 0,6-1,2 ms de GPU.
          QUEDA (columnas en GPU con la relajación): lanzar ~6 ms de CPU y subir 2,8 MB por lanzamiento (la relajación
          toca la cota de las celdas forzadas en cada paso: la subida por diferencias no ahorra), GPU 2,5-3 ms/frame →
          la relajación EN la GPU (pase propio que lea el estado del mar abierto del buffer que ya está allí) en vez
          de en la CPU antes de subir.
          ⚠️ CORREGIDO (27-10): NO era la relajación — sin mar abierto, igual (6,2 ms, 2,4-2,7 MB). Era el paso de las
          columnas en GPU (M4) tal cual en el juego (la medida pendiente). `HARUKA_WATER_GPU_DIAG=1` (bytes por buffer,
          compactar/subir). Arreglado:
          · El 6.º valor del estado NH por celda (`N_NEW`, ¿incógnita?) lo rehace la GPU en cada solve; la CPU lo
            subía a 0 → no coincidía con el espejo en ninguna celda mojada → 2,4 MB de 8 subidos en cada lanzamiento.
            Ahora se deja el del espejo. Subida 2,7 MB → ~0,4 MB (test M4: 270 → 107 KB/paso).
          · `WaterColumns::m_geoEpoch` (sube en `relink`, `editBed`, `setManning`) + `m_cpuSteps` en la vista: con la
            misma época, el mismo reparto de huecos y las mismas despiertas, lo estático (lecho/área sin aire, geometría
            de tuberías, bordes, el estado NH, que con el paso fuera lleva la GPU) ni se rehace ni se compara.
          · El espejo del estado NH se queda en el buffer de vuelta y solo se copia si el lanzamiento lo rehace.
          Juego (12 m/s, columnas en GPU + mar abierto): lanzar 6,1 → 3,5 ms, recoger 1,3 → 0,65 ms; test `ColumnsGpuStep`
          igual (4e-8 GL / 8e-10 Vulkan). Solo ~19 % de lanzamientos rehacen (casi todos al empezar).
          ✅ (28-10) Lo dinámico por TRAMOS: `WaterColumns::m_extDirty` (bits `kExtWind` en `sampleWind`, `kExtGust` en
          `refreshGusts`/`clearAir`, `kExtFloor` en `sampleCurrents`) en la vista; con la misma topología `launch` solo
          reescribe eso de los huecos marcados y lo sube con `uploadRanges` (sin comparar), y pone las marcas a 0. La
          cota y los caudales se siguen comparando (~2 MB; la CPU los toca desde muchos sitios). Cambiar el aire fuerza
          rehacer. Juego: compactar 0,16 ms, subir 0,14 ms en régimen; lanzar 6,1 → 1,1-1,35 ms de media, recoger
          0,6 ms. `ColumnsGpuStep` igual (4e-8 / 8e-10); columnas CPU 172/173 (el de tiempos de siempre).
          QUEDA: picos de 5-14 ms en `planet.agua.columnas` (cambios de teselas: enlaces ~3,4 ms + rehacer), la GPU
          de las columnas 2,5-4 ms/frame, y el lazo de ms de las columnas clavado en el suelo.
          ✅ (30-10) LOS PICOS, medidos (juego, 31.08,126.06, 12 m/s, columnas en GPU + mar abierto; nuevo en el
          registro: `relajar X (N celdas en M teselas)` aparte de `enlaces`):
          · "enlaces ~3,4 ms" NO era `relink` (0,0 ms sin cambios de teselas): era la RELAJACIÓN (H5) metida en el
            mismo cronómetro, 13 400 celdas × ~260 ns en cada paso. Ahora `RelaxFn` va POR TESELA (`RelaxBatch`),
            `OpenSea::relaxTargets` guarda el viento de cada celda por tesela hasta que cambia el mapa (`m_windEpoch`),
            máscara en vez de `%` y las teselas en paralelo (pool; despertar en serie, mismo orden): 3,5 → 0,4-0,6 ms.
            Bit a bit igual (comprobado en el juego 18 M celdas; test `columns_relax_coast` repartido == serie).
          · Lanzamiento GPU 4,5-9,8 ms 1 de cada 8: cada cambio de despiertas o hueco nuevo rehacía TODO (geometría
            interior por despierta ~5 MB + estado NH ~6,7 MB). Ahora la geometría interior va POR HUECO de scratch
            (shaders `water_columns*.comp`), y `launch` solo rehace los huecos que CAMBIAN DE DUEÑO (también si crecen
            los huecos, dentro de la holgura del buffer); `kExtNh` avisa cuando la CPU toca W/qnh (dormir, `setFlow`);
            `uploadRanges` compara con el espejo. Tras el arranque: ~40 → 4 lanzamientos lentos por 80 s (los 4 =
            uniones reales). `ColumnsGpuStep` igual (4e-8 GL / 8e-10 VK; 106 KB/paso; pasa por el camino incremental).
          · "activas" 10-22 ms: `sampleWind` de las teselas que toman hueco (`WeatherSystem::windAt` por celda: 14
            frentes con rotación + acos = 0,45 ms/tesela) y `refreshWind` pagaba 0,77 ms/frame FUERA del lazo de ms.
            `WeatherSystem::windAtMany` (centros y racha una vez; sin acos donde el frente no llega, margen 1e-9) +
            `WaterColumns::setWindField` por lotes + un muestreo para `noteWind`/`sampleWind`: 0,45 → 0,077 ms/tesela,
            refreshWind 0,77 → 0,088 ms/frame. Bit a bit igual (4 M puntos en el juego).
          Juego: peor paso por ventana 6-12 ms → 3,4-4,3 ms (picos sueltos ~10 ms = uniones reales y el arranque).
          QUEDA: GPU de las columnas ~2 ms/frame (lo que manda ahora en la media de ~2,85 ms/frame), lanzar ~1 ms en
          régimen, y el arranque (el lazo baja el detalle 1 → 0,02 y une ~126 grupos de golpe).
          ✅ (30-10) LA GPU DE LAS COLUMNAS 2,1 → 1,17 ms/frame (juego, mismo sitio; marcas de GPU por fase: el NH era
          1,65 de los 2,1). Tres cambios, el solve sigue dando lo mismo (mismas vueltas que la CPU, mismas diferencias):
          · `lib/bicgstab.glsl`: los pases escalares sumaban los ~570 grupos con UN hilo en serie → un grupo de 256
            con árbol fijo; y tras converger las reducciones salen al principio. NH 1,65 → 1,05.
          · El solve solo en las celdas de las teselas NH (65 de 143 huecos): índice compacto (`sFlags.z` = hueco de
            la NH j, `.w` = índice NH + 1; advección/viento pasan a bits de `.y`; `uNhCount` en el hueco std140 del
            UBO). NH 1,05 → 0,88 (menos de lo esperado: lo marcaba el número de despachos).
          · PASES FUSIONADOS: 11 por vuelta → 5 (A: ¿convergió? + β + p · B: A·p̂ + r0·v · C: α + s · D: A·ŝ + y·y, y·s ·
            E: ω + x, r + sumas) + FINAL; cada grupo suma los parciales de todos; cada escalar se escribe en un pase
            donde nadie lo lee; 3 huecos de parciales. NH 0,88 → 0,75. También `GpuSparseSolver` (2,77 → 2,68 ms/solve GL).
          Vuelta vacía (tras converger) ≈ 0,005 ms/frame: el presupuesto 2·n+2 (28 para ~13) ya casi no cuesta (~0,08).
          QUEDA en el NH ~0,67 ms de vueltas reales: menos vueltas = otro precondicionador (decisión de algoritmo; la
          CPU usa el mismo Jacobi, la paridad CPU↔GPU es por vuelta).
          ✅ (30-10, Andoni: precondicionador "solo en la GPU") 1,17 → ~0,77 ms/frame:
          · Los acoplamientos de la tesela de cada fila los deja `P_ROW` (vectores V_OFF 9..12) y el producto solo
            los lee (antes los rehacía desde las tuberías en cada vuelta): ~1,19 → ~1,03, mismo resultado exacto.
          · M⁻¹ = GAUSS-SEIDEL ROJO-NEGRO POR TESELA (2 barridos, en memoria compartida, `BICG_TILE_T` en
            `lib/bicgstab.glsl`): los pases A y C van un grupo por tesela, sin despachos de más. Prototipo en la CPU
            (`columns_nh_parallel`): 445 → 338 (1 barrido) → 240 (2) → 240 (3) vueltas; en la CPU cada vuelta cuesta
            más (48 → 67 ms/paso), por eso la CPU sigue con Jacobi. Juego: presupuesto 28 → 12-14 vueltas, ~1,03 → ~0,77.
          · CPU y GPU ya NO hacen las mismas vueltas: coinciden hasta la tolerancia del solve. `setNhTolerance` (CPU +
            GPU, `uNh2.x`); `ColumnsGpuStep` compara con 1e-4 (6,9e-4 m sobre 0,19 m = 0,36 %, pide < 1 %, y menos
            vueltas: 1215 → 794) y con 1e-10 (1,3e-9 m VK / 4,4e-8 GL: el mismo sistema).
          ⚠️ Si el servidor (CPU) y el cliente (GPU) tienen que dar la misma columna, ahora difieren ~0,4 % del relieve
          en 300 pasos (antes 1e-8): dentro de la "envolvente" del diseño de red, pero apuntado.
          ⏳ (01-11) LA CELDA MÍNIMA (`kMinCellM` 4 m; `HARUKA_WATER_MIN_CELL` para medir). Con la caché de descriptor sets ya
             no revienta (nada de frames de 2 s). Medido (juego, 31.08,126.06, 12 m/s, columnas en GPU + mar abierto):
             4 m: media 1,9 ms/frame, GPU 1,0-1,3 (NH 0,41-0,55), lazo de ms en 0,7-0,9 · 2 m: 2,95 ms, lazo clavado en
             0,02 · 1 m: 4,9-5,2 ms, GPU 3,6-4,2 (NH 2,9-3,3 = 80 %), lazo en 0,02. Nueva marca `agua.columnas.nh`.
             EL SOLVE NH, sobre 12 sistemas DE VERDAD a 1 m (`HARUKA_NH_DUMP` + test `columns_nh_precond`, 58 k incógnitas,
             63 teselas): Jacobi 28-55 vueltas · GS por tesela ×2 (la GPU) 12-20 · + CORRECCIÓN GRUESA (una incógnita por
             tesela, A_c exacta; Andoni la eligió) IGUAL, 11-20: ❌ no es el acoplamiento entre teselas (mi diagnóstico
             era falso) · GS ×4 10-16 · ×8 7-11 · ×30 (≈ tesela exacta) 6-10, y con corrección gruesa igual. En la GPU más
             barridos bajan vueltas pero NO ms (NH ×2 2,9-3,3 · ×4 2,7-3,6 · ×8 3,1-4,8): cada vuelta es más cara. Lo que
             cuesta es el número de incógnitas por vuelta, no el precondicionador. Andoni: "NH solo donde importa".
             MEDIDO cuánto mueve la corrección los caudales por tesela (`HARUKA_NH_DIAG=1`, Σ|ΔQ|/Σ|Q|, juego 1 m 12 m/s,
             ~4800 solves): en régimen 33 % de las incógnitas en teselas < 0,1 %, 7 % en 0,1-1 %, 13 % en 1-5 %, 46 % ≥ 5 %
             (al empezar, 80 % ≥ 5 %). El criterio de fondo/celda (kh) no ahorra a 1 m (h > 0,1·dx casi en todo el mar).
             Saltar las < 1 % (re-mirándolas): ~40 % menos incógnitas → NH ~2,9 → ~1,8 ms, agua ~5 → ~3,8-4 ms/frame a 1 m:
             aún ~4× el presupuesto. Andoni: "hacerlo y bajar a 2 m".
             ✅ HECHO el salto (`WaterColumns::kNhSkipRatio`, CPU y GPU con las MISMAS sumas: la GPU las deja detrás de los
                escalares del solve —GL admite 16 buffers por compute— con el pase `P_RATIO`): fuera si su corrección movió
                < 0,1 % de sus caudales y NINGUNA VECINA la mueve más (sin eso, una ola llegaba a una tesela en calma sin
                dispersión: `columns_relax_coast` 0,229 < 0,25); dentro a medirse cada 8 pasos. 0,1 % y no 1 %: con 1 % la
                ola solitaria de `columns_runup` (sin frente) llegaba con 0,74 H en vez de 1,34 H (la corrección pequeña de
                una ola larga se acumula); con 0,1 %, 1,34 H. `HARUKA_NH_SKIP` para medir (0 = como antes). Suite Fluid
                OK salvo `columns_cost_awake` con la máquina cargada; `ColumnsGpuStep` VK/GL OK (con 1e-10, VK 5,5e-10 m).
             MEDIDO (juego, 12 m/s, máquina con algo de fondo): 2 m 2,95 → 3,10 ms/frame (≈ ruido; ~15 de ~95 teselas
                fuera) · 1 m 4,9-5,15 → 4,66-4,76 (NH 2,9-3,3 → 2,5-2,8). Mucho menos de lo estimado (la estimación era con
                1 %, que rompía el remonte). Andoni: VUELTA A 4 m (el salto se queda). `columns_cost_awake`
                A/B intercalado con el binario congelado del 31-10 (`bakes/ladder_bin`), misma máquina: viejo 19,1-19,3 /
                23,3-25,0 ns, nuevo 17,8-19,1 / 24,5-25,2: igual (los fallos de umbral eran la máquina, no el cambio).
   - ⚠️ RELOJ (2026-10-25): el reloj del sistema retrocedió ~35 min y `make` dejó de reenlazar (binarios
     con fecha futura): `find build -newermt "<fecha>"` + `touch -d "-3 hours"` lo arregla. Si un cambio
     "no hace nada", mirar `Clock skew` en la salida de make.
7. **Quitar lo escrito**: Gerstner del render (`terrain_node_water.vert`/`harukaGerstner`,
   `ocean_wave.glsl`, rizo de viento por píxel si es fórmula) y su gemelo de la colisión
   (`OceanWave.h` en `sampleWaterLevel`). Colisión = `surfaceAt` de columnas + exponer `velocityAt`
   para flotación y arrastre.
   - ✅ (2026-10-24) `WaterColumns::velocityAt` / `PlanetWater::velocityAt`: la corriente de la celda
     desde sus caras (mínimos cuadrados: exacto con corriente uniforme también junto a un cambio de
     nivel, donde Perot daba 31 % de corriente lateral falsa), + W en la radial. Test `columns_velocity`
     (0,15 % en interior, borde y frontera grueso-fino; reposo, seco y al revés como contrapruebas).
     `sampleWaterVelocity` ya la suma con `HARUKA_WATER_COLUMNS=1` (la ola sigue siendo Gerstner).
   - ✅ Arreglado de paso: el brazo de Perot de las tuberías de borde en `advect`/`sampleCurrents` era
     d/2 a cada lado; entre fina y gruesa es s/2 y s (`perotArm`). ⚠️ `advect` sigue con Perot (sin la
     corrección de dirección de mínimos cuadrados) en las fronteras de nivel.
8. **Render de la superficie desde el estado**: normales de la propia superficie; espuma donde la
   física la pone (resalto, convergencia), no por índice de rotura.
   - ✅ (2026-10-25, Andoni) DOS FALLOS DEL AGUA, en los dos modos: (1) "se ven las nubes a través del agua a
     lo lejos": el agua no escribía profundidad y lo que se compone después (nubes volumétricas) se pintaba
     encima; ahora `depth.write = true` (y la opacidad por camino óptico llega a 1, no 0,95). (2) "bajo el
     agua no se ve el terreno de encima": la superficie vista desde DENTRO se sombreaba como desde arriba
     (Fresnel 1 = cielo, opaca); ahora `harukaOceanShade` hace agua→aire: ventana de Snell (transmite con
     Fresnel), reflexión total fuera, absorción del ojo a la superficie. Capturas: horizonte limpio; bajo el
     agua el techo opaco fuera de la ventana y sin nubes encima. (Survival: `pulsar Left_Ctrl` — `_` = espacio.)
     ⏳ Opcional: manchas oscuras tenues en el techo visto desde dentro (fuera de la ventana de Snell).
   - ✅ (2026-10-25, Andoni: "me parece lo más lógico") CON COLUMNAS (`HARUKA_WATER_COLUMNS=1`) el agua se
     dibuja y se nada SOLO desde su estado: `terrain_node_water.vert` sin trepada ni Gerstner, normal de
     la propia superficie (diferencias a una celda de columna en la vista del nodo); `.frag` sin
     `harukaWaveSlopePixel` ni `harukaWindRipple` (flag `vFromState`); `sampleWaterLevel` /
     `sampleWaterVelocity` / `sampleWaterFoam` = columnas a secas. Sin columnas, nada cambia (320 tests de
     océano OK). Capturas en el juego (31.08,126.06, de día, `HARUKA_DAY_ANGLE=3.14`): antes mar de fondo
     de Gerstner + franjas del rizo por píxel; ahora un mar LISO — lo que la física hace hoy ahí (sin viento
     ni HOS conectados). FALTA: espuma de la física (resaltos/roturas de columnas y HOS, hoy 0), y que el
     mar de viento lo pongan HOS (punto 2) y el viento del clima (6).
   - ⏳ (2026-10-25, Andoni: "columnas") EL COSTE EN EL JUEGO. Diagnóstico nuevo (`HARUKA_WATER_DIAG=1`:
     despiertas por nivel y causa + correcciones del mar). Encontrado y arreglado:
     · Unir hijas DESPIERTAS creaba desniveles (lago de montaña extendido sobre una celda de 78 km: 2,4 km
       de agua sobre tierra): `merge` niega si el grueso tendría más desnivel que 2× el que ya hay en fino;
       `PlanetWater` recuerda el rechazo 5 s (`kMergeRetryS`).
     · Teselas nuevas sin sumas del océano, media del océano con celdas SECAS (su lecho entraba en la
       media), y el remuestreo moviendo la media: `oceanSums` al crear, solo lo mojado, `matchOceanMean`.
     · Cada corrección de marea (aunque fuera de 1 cm) despertaba TODAS las costas: ahora la costa DORMIDA
       sigue a la marea cuasiestática (`kTideQuasiM` 5 cm; se despierta solo si queda desnivel, p. ej. un
       canal a una hondonada — `columns_tide`/`sea_enters_canal` pasan).
     Medido (31.08,126.06, con el N256 cargando la CPU): despiertas por marea 135 → 11-34, total 165 → 83-106,
     media 6,3-11 → 4-7 ms/frame. QUEDA: (1) 16 teselas base (niveles 2-3) con km de agua sobre tierra
     desde el ARRANQUE (lagos de montaña en celdas gruesas: `settle` no los deja en su desagüe ahí), y (2)
     50-70 "corriente/olas" en niveles 12-15 junto a la cámara, creciendo con el tiempo.
9. **Lo fino cerca**: la celda mínima es 4,8 m (olas de ≥ ~20 m). Rizos y tubos: `ApicFluid` 3D
   acoplado a las columnas en su borde (sus abiertos de abajo, C). Más fino en columnas si los píxeles
   lo piden y el ms lo permite.

**B. Columnas (infraestructura)**
10. ✅ (2026-10-25, Andoni: "unir solo si no se pierde nada") Unir/partir MEZCLABA masas de agua y
    VACIABA lagos: medido (`columns_merge_bodies`), un lago a +8 tras una cresta de 40 m (el lecho grueso,
    suavizado, la deja en 6,6) bajaba a 6,97 unido y a 6,80 al volver a partir, todo despierto. Ahora
    `merge` con las cuatro hijas DORMIDAS solo une si el estado grueso seguiría en reposo
    (`mergeAtRest`: una cota por celda gruesa, tuberías interiores y bordes con la vecina real, margen
    `kMergeDH` 1e-4); si no, devuelve false y `PlanetWater` lo recuerda por `groupVersion` (no lo repite
    mientras las hijas no cambien). El agua que se mueve se une como siempre. Test: 4/4 negadas, lago
    8,0000 intacto, 0 despiertas, volumen exacto; contraprueba (una sola masa) 4/4 unidas y dormidas.
    QUEDA: las teselas que NACEN gruesas al empezar el mundo (antes de partir) siguen con el lecho
    suavizado (`settle` las deja al borde grueso); y si la cresta solo cabe en fino, ese sitio no se une
    nunca (más teselas finas dormidas, baratas). Probar en el juego si quedan teselas que no duermen.
11. ⏳ Memoria por tesela. ✅ MEDIDA (2026-10-25, `WaterColumns::memoryBytes`, la imprime
    `columns_nh_parallel`): con todas las teselas en no hidrostático 829 KB/tesela, de ellos 522 del solve
    (lo había inflado B14: tuberías por duplicado, CSR de 32 B, vectores de más). ✅ Compactado sin cambiar
    un bit: tuberías escritas en su tramo (contar + rellenar), diagonal y lado derecho al rellenar (CSR de
    12 B: columna + coeficiente), r0 en el sitio del lado derecho y s en el de r, reserva única → solve
    231 KB, total 539 KB (y montar más rápido: 14,7 → 13 ms serie, 17,4 → 9 repartido). 117 tests OK.
    ✅ (2026-10-25) scratch + viento solo para las teselas que SE CALCULAN (despiertas + dormidas que tocan
    su borde): huecos de scratch propios (`m_scr`, `sc(c)`, `scOff(t)`, `assignScratch` en `collectActive`),
    viento muestreado al tomar hueco, `m_windRef` sigue saliendo de TODAS (`noteWind`); compacta cuando
    sobra más de la mitad (crece +25 %, no ×2). Huella bit a bit igual (`columns_scratch_sleeping`
    febcf3a58ef462fe), cara en calma 476 → 372 KB/tesela. A/B intercalado (binarios viejo/nuevo, 5
    rondas, `columns_cost_awake`): núcleo 17,3 / 17,5 ns, con advección 22,7 / 22,9 — igual dentro del
    ruido; con dormidas (`columns_sleep`, perf stat ×5) 6,08 → 6,15 s (+1,2 % ± 0,7: el bucle de
    `cellPrep` ya no se mete en `substep` + `assignScratch` 0,1 %). 150 tests de columnas OK.
    ✅ (2026-10-25) el solve NH suelta la capacidad del PICO (`trimSolve` tras cada `nhProject` y al
    dormirse todo: recorta si capacidad > 2·uso + 4096, vacía sin incógnitas, suelta las celdas por tesela
    de las que no van en NH). Misma huella; cara en calma 372 → 204 KB/tesela, 13/64 despiertas 415 → 292.
    A/B: `columns_sleep` 6,15/6,15 → 6,21/6,04 s, `columns_nh_parallel` serie 45-46 → 45-47 ms: ruido.
    ✅ (2026-10-25) recuperado el +1,2 %: las tuberías de borde guardan sus huecos de scratch (`Link::sa/sb`,
    los pone `assignScratch`: sin `sc()` en el paso) y `NhLink` no se pone a cero en cada `resize` (era el
    3 % del paso: `_M_default_append`). A/B ×3 `columns_sleep`: viejo 6338/6255/6270 ms, nuevo
    6258/6226/6239 (−0,4..−1,3 %); `columns_cost_awake` igual; NH montar 9 → 7,6 ms.
    ⚠️ `columns_nh_parallel` REPARTIDO salía 41-44 → 45-46 ms: es ALINEACIÓN de malloc, no el código.
    Con `GLIBC_TUNABLES=glibc.malloc.mmap_threshold=…` fijo los dos igual (128 KB: 46/45; 32 MB: 43/43);
    el viejo tenía la suerte de quedar en el heap. Arrays grandes en mmap empiezan todos en página+16 →
    se pisan en la caché (~3 ms). ✅ (2026-10-25) `Core/StaggeredAllocator.h` (genérico): cada reserva
    empieza en otra línea de caché de su página (rota 63 posiciones, +1 página por reserva); `WaterColumns`
    lo usa en sus arrays grandes (`HotVec`: celdas, tuberías, scratch, solve). Misma huella. A/B ×3 (con la
    máquina más tranquila el hueco de 3 ms ya no salía ni en el viejo): repartido escalonado 37-40 ms en
    los TRES ajustes de malloc (viejo 37-41, 40-41 todo en mmap) → ya no depende de dónde caiga; dormidas
    y despierto igual dentro del ruido.
    QUEDA (dormida 204 KB): geometría 123 —63 de tuberías precalculadas para no dividir—, estado 72.
12. ✅ (2026-10-24) LOD también por ms: `PlanetWater` divide `kSplitPx`/`kMergePx` por el detalle de un
    `LoadController` contra `kBudgetMs` (1 ms de CPU por frame, de media) en [0,25, 2]; tope duro al
    llegar a `kMaxTiles`. Mide la media POR FRAME de ventanas de 0,5 s: frame a frame, la media
    exponencial de un coste a picos (un paso cada kStepS) leía siempre en la misma fase y se asentaba un
    27 % corta. Test `columns_lod_loop` (modelo de coste C·detalle² con 3 s de retraso): con olas
    detalle 0,75 a 1,12 ms/frame sin vaivén; en calma afina al tope. El registro de 5 s dice el detalle.
    ⚠️ Sin probar en el juego; ⚠️ el presupuesto (1 ms) es una propuesta.
13. Probar CAVAR en el juego (`groundEditsSince` → `editBed`).
14. ✅ (2026-10-24) Solve no hidrostático: matriz montada en CSR (12 B por entrada, antes se leían las
    tuberías de 48 B dos veces por iteración) → el solve en serie ~2× más rápido; montarlo (incógnitas,
    tuberías, filas) por tesela y repartido; productos escalares por trozos FIJOS (`kNhChunk`) →
    repartido == serie bit a bit (test `columns_nh_parallel`, también con `COLUMNS_NH_BIG=1`).
    Medido con la máquina cargada (HOS corriendo): 65 536 celdas 94 → 74 ms por paso (48 con la máquina
    libre); 262 144 celdas 835 ms en serie → 571 ms repartido (×1,5). El solve solo se reparte desde
    `kNhParallelMinDefault` (262 144 incógnitas): por debajo los vectores caben en la caché de un núcleo
    y repartir sale más caro (axpy de 64 k: 28 µs serie, 35-45 µs repartido). Física igual (dispersión,
    Stoker, remonte, los mismos dígitos). ⚠️ Medir el reparto con la máquina libre y en el juego.
15. Medir el paso con olas en el juego; si hace falta, fuera del hilo principal.
16. Con 7 hecho: `HARUKA_WATER_COLUMNS` fuera (la única agua) y borrar la vieja: `ShallowWater`,
    `PBFSolver`, `HybridWater`, `FluidRenderer` + `fluid_*`, `inland_water.glsl`, ventana de lagos.
    `WaterFill` se queda solo como estado inicial.

**C. `ApicFluid` (lo de cerca)**: sus abiertos de abajo (amortiguación 3,3 %/periodo, periodo +5,4 %,
`ApicFluidChannel`) siguen valiendo para el punto 9.

**D. DGS**: el "MARCADO" de abajo habla del nivel de energía, que ya no existe. Con la opción 2 las
columnas son deterministas en CPU (en serie y en paralelo, bit a bit): repensar qué valida el servidor
(¿corre él el nivel grueso?).

**E. Un solo recorte**: ✅ migrado (2026-10-25, ver la sección de abajo); falta MEDIR y la oclusión Hi-Z.

### ⏳ Nivel de COLUMNAS (`WaterColumns` + `PlanetWater`, 2026-10-23) — detrás de `HARUKA_WATER_COLUMNS=1`
El agua del planeta entero en columnas (aguas someras sobre la esfera de cubo) ya es la fuente de
"¿aquí hay agua y a qué cota?" para el pase de agua (vista por nodo, atlas binding 21) y para la
física (`sampleSurface`/`sampleWaterLevel`). Capturas en 31.08,126.10 con y sin: iguales.
- ✅ **Coste** (medido en el juego, peor paso en 5 s): tuberías del planeta 71-78 → 1,6 ms
  (incrementales: solo alrededor de lo que se parte/une); partición 11-32 → 0,3 ms (huecos fijos, sin
  compactar; `reserveTiles`); kernel 35-90 → ~12 ns por tubería en un hilo (fricción por celda,
  `invCbrt`, sin divisiones) y repartido por el pool (`setParallel`, bit a bit igual que en serie);
  peor paso 110-145 → 14-18 ms en un hilo (el arranque, con 528 teselas despiertas). Falta medir en el
  juego el paso en paralelo (sin pantalla al acabar la sesión).
- ✅ **Recorte**: la resolución solo parte lo que SE VE, con el recorte del frame (`World/ViewCull.h`,
  el mismo que el terreno). Sin sitio, une primero lo oculto más fino.
- ✅ **Cavar**: cada trazo del vox (jugador, red, cráter, deshacer) queda en
  `VoxWorld::groundEditsSince` y el agua rehace su lecho ahí. Sin probar aún en el juego.
- ✅ **Reposo inicial** (`settle` + `sleepQuietTiles`, test `columns_settle`): el mar libre nacía a 0
  con la marea a −0,54 y los lagos del mapa fino quedaban torcidos o por encima de su borde sobre el
  lecho grueso → 75 teselas de 78 km despiertas para siempre. Ahora: relleno por prioridad desde el
  mar + cada masa de agua plana a su cota más baja, y todo nace dormido. Partir/unir en reposo da
  hijas/madre dormidas. Medido en el juego: 75 → 17 despiertas, paso en calma 3,4 → 1,05 ms.
- 🔴 Las 17 que quedan: REMUESTREAR mezcla masas de agua. Al unir, la madre toma la cota media de sus
  hijas mojadas (un lago a 1 468 m y un valle a 1 147 m en la misma celda gruesa dan una cota
  intermedia que corre); al volver a partir, esa cota inunda el valle o borra el lago. Es una decisión
  de diseño (¿guardar el estado fino de lo oculto?, ¿una cota por masa de agua?), no un parche.
  `HARUKA_WATER_DIAG=1` dice qué tubería mantiene despierta cada tesela.
- 🔴 Memoria: ~150 KB por tesela (600 → ~90 MB).
- Pendiente después: driver de LOD también por ms (hoy solo píxeles + tope de teselas), las olas
  encima, y entonces borrar el agua vieja.
- 🎯 **LAS OLAS NO SE ESCRIBEN** (Andoni, 2026-10-23): *"la física, colisión y render tienen que poder
  hacer que olas, no oleaje, se puedan formar sin problemas sin que esté hardcodeado qué es una ola"*.
  Hoy siguen escritas en tres sitios: Gerstner en `terrain_node_water.vert` sobre la cota de columnas,
  su gemelo CPU (`OceanWave.h`) en `sampleWaterLevel`, y el plan del "nivel de energía espectral" (es
  una descripción estadística de la ola, no física). Y las columnas son aguas someras: propagan bien
  lo largo (marea, tsunami, seiches, estelas) pero NO tienen dispersión (en agua honda la ola de viento
  va a √(gλ/2π), no a √(gh)).
  - ✅ **Columnas NO HIDROSTÁTICAS** (Andoni: "sí"): presión en el fondo + velocidad vertical por
    columna, cada subpaso exige la columna incompresible (Yamazaki, Kowalik y Cheung 2009, una capa;
    BiCGSTAB+Jacobi en serie, determinista). Solo en teselas con agua honda frente a su celda
    (`kNhDepthPerCell`). Test `columns_dispersion` (ondas estacionarias contra Airy): kh 0,5 / 1,5 / 3
    → −0,9 / −2,9 / +3,8 % (lo que predice el modelo de una capa: el error que queda es del MODELO, no
    de la discretización), amplitud 100 % tras 4 periodos; aguas someras daban −3,8 / −22 / −42 %. En
    el juego: 2-3 iteraciones, paso ≤ 2 ms (mar en calma).
  - ✅ **Advección** (2026-10-23, Andoni: "sí"): flujo de momento conservativo por tuberías (velocidad
    de celda por Perot, upwind; forma de CAUDAL). Test `columns_dam_break` contra Stoker: tramo central
    −2,5 %, resalto +2,3 % (sin advección +37 % / −15 %). Solo en teselas con Froude > 1e-3
    (`kAdvFroude`). Coste con todo encendido y todas las teselas rápidas: ~20-22 ns por tubería (núcleo
    ~15 con la máquina cargada). En el juego: peor paso ≤ 2,3 ms.
  - ✅ **Acelerar el tiempo** (Andoni: "aumentar el ritmo del dt"): `columns_time_scale` — pedir pasos de
    5 s en vez de 0,05 s da el mismo resalto (1 celda, 0,3 % de altura) y rinde ~1 400 s simulados por
    s de CPU en 4 teselas (frente a ~150): el CFL parte el paso solo.
  - Lo que sigue: ver "TODO LO QUE QUEDA" arriba (A2 en adelante). Decidido (Andoni): opción 2, solo
    física; el problema del tiempo (el mar real tarda horas/días en desarrollarse y crece por olas de
    centímetros que la malla no tiene) se resuelve como en la Tierra: el mundo es viejo (A5).

### 🎯 UN SOLO RECORTE (`World/ViewCull.h`, 2026-10-23)
Andoni: *"el cull no debería de ser un sitio y que los demás utilicen ese culling?"*. La vista del
frame se hace UNA vez (`ApplicationRender`, `Application::frameView()`) y la usan el terreno y el agua.
✅ (2026-10-25, Andoni: "escribir ya, medir luego") **MIGRADO TODO** a `ViewCull` (ampliado: base de la
cámara, pirámide de 4 planos normalizados `sidePlanes`/`Pyramid`/`sphereOutsideFrustum`, `focalPx`,
`sphereBelowHorizon` para cualquier esfera) + gemelo GLSL `lib/view_cull.glsl` (`vcOutsidePlanes`):
props y brotes (`makeCull` → `Pyramid`), `GroundScatter`/`ShellScatter` (sus `Frame` llevan `view` en vez
de 6 campos sueltos; `GrassSystem`/`CloudPass` ya no recalculan tanHalfV/aspect desde la cámara), vox
(`Pyramid` guardada en `TerrestrialPlanet::prepare`, sin recorte si la vista no es de esta cámara),
`ScenePass` (pirámide + horizonte del planeta −11 km + subpíxel con la esfera de la CAJA del modelo; antes
anillos de 500 m + 300·escala). `FrameLights` no recortaba nada (solo diagnóstico).
Test `view_cull_pyramid`: 200 000 esferas, la nueva no quita NINGUNA visible; la cuenta vieja de los
props (|x| > f·tanH + r, sin √(1+tan²)) quitaba 1 146 que asomaban (parpadeo en los bordes).
`view_cull_horizon`: tapa 11 001/20 000, ninguna visible. GPU (`ShellScatter`, `GroundScatter`, `Vox`) OK.
⚠️ SIN MEDIR (la máquina la ocupa el arranque N256): rendimiento antes/después de cada uno.
⚠️ CAMBIOS QUE MUEVEN EL COSTE: los props tomaban la altura de la VENTANA y ahora la del FRAMEBUFFER (la
de todos; en esta máquina no coinciden) → sus distancias de LOD cambian en esa proporción; la escena
dibuja ahora hasta 1 px (antes cortaba a 500 m + 300·escala) pero quita lo de fuera de la vista y tras
el planeta. **OCLUSIÓN de verdad (detrás de una montaña) NO existe**: siguiente pieza, Hi-Z del frame
anterior consultado desde `ViewCull`.

### 🔴 Abierto en el solver (2026-10-20, banco `ApicFluidVerify`)
- **Amortiguación**: una ola lineal pierde un 3,3 % de altura por periodo (objetivo < 1 %). APIC difumina;
  FLIP 0,9 lo reduce (7,8 → 3,3 %) y más FLIP mete ruido en rejillas finas.
- **Periodo** de la ola lineal un 5,4 % largo frente a Airy (ola de 2,6 cm en celdas de 20 cm).
- **`ApicFluidChannel`** en rojo: bancos y canal ya no rompen en sitios distintos (7,46 / 7,39 m).
- ✅ Froude: EXACTO (mismas posiciones en celdas a los 100 pasos, `ApicFluidFroudeDebug`); el mar que
  rompe es caótico después. ✅ Presión: converge (divergencia ~0). ✅ Volumen en calma: −0,01 % en 40 s.
  ✅ La superficie sale del campo suave de densidad (la de Zhu y Bridson tenía bultos: 0,19 m en calma).
- ✅ Retractado: el oleaje "del viento" en el azulejo era un artefacto de la superficie de primer orden.
  El viento a escala resuelta no levanta mar a tiempo (es lo físico): lo hará el nivel de energía.

### 📌 MARCADO — el agua y el sistema distribuido (DGS)

El servidor valida repitiendo cuentas puras del reloj, sin GPU (`haruka_simbase`). Con el líquido único:
- **Marea** (Sol y Luna) y **nivel de energía**: deterministas, función pura del reloj y del clima,
  en CPU → iguales en todos los clientes y el servidor los valida, como hoy.
- **Detalle fino** (forma de cada ola del azulejo, rompientes, salpicaduras, estelas): lo simula
  CADA CLIENTE en su GPU y NO sale idéntico entre clientes (coma flotante + mar caótico). El servidor
  acepta lo que dice el cliente DENTRO DEL MARGEN que da el nivel de energía (una ola de 2 m en un mar
  de 30 cm se rechaza).
- **Pendiente, solo cuando haga falta jugar sobre la MISMA ola** (surfear juntos): el cliente más
  cercano a la zona simula y manda la superficie reducida (unos KB a 10 Hz); los demás la usan como
  borde de su parche.

---

## ⏳ Pendiente — nubes y luz (2026-10-18)

Estado al cerrar la sesión: nubes **volumétricas** con sombra entre cúmulos, sombreado en manchas
suaves (anime), borde en festón, el clima decide dónde y a qué altura, horizonte sin rayas
(marcha a 1/8 × 1/4). Todo visto solo en capturas estáticas.

**Nubes**
1. **Probarlo jugando.** Todo se ha visto en capturas estáticas: falta ver en movimiento si el festón
   o las manchas parpadean, si las nubes "nadan" al girar la cámara y cómo se ven al volar entre ellas.
2. **Por dentro de la nube.** Volando dentro no hay niebla propia, solo lo que dé la marcha.
3. **Desde muy alto / órbita**: no revisado con los cambios de hoy.
4. **Las mallas** (`ShellScatter`, `BlobSurface`, `prop_vol`): apagadas por defecto (`HARUKA_CLUMPS=1`
   las enciende). Decidir si se borran o se guardan; si se guardan, su test GPU tiene 4 fallos abiertos.

**Coste**

5. **Nubes en GPU: de ~2,9 a ~5,3 ms** (resolución vertical + sombra entre nubes). Margen para bajarlo:
   reproyección temporal (marchar una parte de los píxeles cada frame).
6. **`sky.draw` ~6 ms** (el cielo físico por píxel), sin tocar.

**Luz y cielo**

7. **Oscuridad de noche** y rendimiento de la luz física, abiertos.
8. **Brillo blanco grande bajo el Sol en el horizonte** (probablemente reflejo del mar lejano).

**Arte**

9. **El hacha (y modelos claros)**: a pleno Sol se ven color crema; para que se lean como madera y metal
   hay que oscurecer su material.

**Clima movido por el Sol** (idea, varias sesiones)

12. Hoy el clima son 14 frentes que giran con una regla fija (`WeatherSystem`), no salen del calor
    del Sol. Hacer que la insolación (hora, estación, latitud, mar/tierra) genere presión, viento y
    borrascas. Así el oleaje y el rollo en la playa saldrían del sistema planetario entero (las mareas
    ya salen de Sol y Luna). Cambia el clima del que dependen las nubes, la lluvia y el oleaje.
    - ✅ (2026-11-04, Andoni: "clima a ritmo físico", para que el mar pueda tener oleaje de fondo) EL RITMO:
      medido antes (seed 0, 4 h, 2 000 puntos): el viento de > 10 m/s duraba en un punto 4 min como mucho (un
      frente daba la vuelta al planeta en 1 800 s = 22 km/s); el mar necesita horas. Ahora:
      · `kFrontAdvanceMS` 12 m/s (cada frente 6,6-17,4) → `kFrontRevolutionS` = 2πR/12 ≈ 38,6 días.
      · VIDA de las borrascas (`kFrontLifeMinS` 3 d + `kFrontLifeSpanS` 4 d, rampa 1/6 de la vida): al morir nace
        otra en otro sitio (hash de seed + generación), siguen 14 vivas a la vez. Sin esto, a ritmo físico y con
        los frentes eternos sobre su círculo, el 14 % del planeta no veía NUNCA viento de > 10 m/s en 120 días;
        con la vida, 0,5 %.
      · Cirro/nivel medio como FRACCIÓN de vuelta (1/12, 1/20) y de la MISMA borrasca (adelantada sobre su
        trayectoria, `liveFront(i, t, lead)`), no del reloj desplazado (cruzaría de generación).
      · Frentes vivos calculados una vez al mover el reloj (`refreshLive`), no por muestra.
      · Tests: `weather_fronts` (punto fijo en 20 días, antes 1 h: 0,22 → 1,00), `weather_severe` (frecuencias en
        ~60 días de clima a saltos de 2 591 s, antes 20 h seguidas). Todo el clima y las nubes de CPU OK.
      MEDIDO DESPUÉS: viento medio 3,5 m/s (la Tierra sobre el mar ~7), > 10 m/s el 4,8 % del tiempo y el 2,5 %
      del planeta a la vez; un temporal dura de 2 h (mediana) a 40 h (p90). POR VER: (a) la racha (±25 % que
      salta cada ~3 s en TODO el planeta a la vez) no es física: la turbulencia es local; (b) el viento es flojo
      frente a la Tierra (`kFrontWindMS`, zonal 5,5) — decisión de Andoni; (c) en el juego: las nubes ya no
      cruzan el cielo en minutos (`clima <x>` en la consola lo acelera para depurar).

**Tests**

10. **`[defectos de driver]`** en `haruka_tests_rhi`: falla desde antes de esta sesión.
11. **El resto de bancos GPU de nubes**: solo se pasaron `CloudPassDraws`, `CloudPassCost` y el de
    ShellScatter.

---

## 📋 Shaders en lista — desactualizados o huérfanos, sin sustituto (2026-10-18)

El terreno de respaldo de `planet/` se borró (teselado, biomas, anillo cercano, `textured.frag`,
`wire.*`, `terrain_cull.comp` y el ajuste `GpuPatchCull`); queda `planet/simple.vert/.frag` como respaldo
básico con `HARUKA_TERRAIN_V5=0`. Lo de abajo NO se borra: es estándar o útil y nada lo sustituye hoy.

| Qué | Estado | Decidir |
|---|---|---|
| **IBL** (`cube_capture.vert`, `equirect_to_cubemap`, `irradiance_convolution`, `prefilter_env`, `brdf_lut`) | La clase existe pero `_ibl` nunca se crea; solo lo compilan los tests. El ambiente difuso ya sale de `sky_light`; el **reflejo especular del entorno** no lo da nadie | Conectarlo al cielo físico o borrarlo |
| `lib/sky_sh.glsl` | Ambiente en armónicos esféricos (gemelo de `SkyAmbient`). Solo lo usaba `biome.frag`; ahora solo un test | Usarlo en el v5/props o borrarlo |
| `lib/prop_layer_debug.glsl` | Vista de SPAWN del editor (dónde nace cada capa de props). Solo la tenía `biome.frag`; el v5 no la tiene | Portarla a `terrain_node.frag` |
| `lib/terrain_deform.glsl` | Gemelo GLSL de `TerrainDeform.h`; no lo incluye ningún shader | Usarlo o borrarlo |
| Tests `TerrainLighting` / `TerrainShadow` | Medían que el terreno responde al Sol y recibe sombra, sobre `biome.frag`. Borrados con él; **el v5 no tiene equivalente** | Portarlos al pase de nodos |
| Bloque `ClipParams` (binding 13) y anclas del anillo en `Planet::render` | Restos del clipmap: ya no los lee ningún shader | Limpiar el C++ |
| `TestWaterGPU.cpp`: la función del mar con `planet/ocean_far.vert` | Sin uso desde 5025b4f y sus shaders no existen | Borrar |

---

## 🐛 Bugs abiertos


### Motor

| # | Bug | Dónde |
|---|---|---|
| 1 | **SSAO es un HUECO**: el ajuste viaja al shader pero no hay pase que genere la oclusión. Implementar o quitar el ajuste — hoy promete algo que no ocurre. | `settings` → `final.frag` |
| 2 | **Render targets estáticos**: `bloom` / `ssao` / `hdr` se crean con tamaño FIJO y no siguen el resize de ventana. | `ApplicationRender.cpp` |
| 3 | **Objetos de escena sin LOD ni cull**: full detalle a cualquier distancia (solo hay un corte por distancia). Con el instancing ya migrado, toca darles cull + LOD. | `ApplicationRender.cpp` |
| 4 | **Memory leaks / dangling refs en RHI**: sin auditar. Handles que se crean y nunca se destruyen, y punteros a recursos que sobreviven al `Device`. | `src/Haruka/RHI/` |
| ~~5~~ | ✅ **ARREGLADO (2026-08-24)**: `preview.vert` borrado. Nadie lo referenciaba — `preview.frag` sí se usa, pero pareado con `simple.vert`. | — |
| 5-viejo | **`preview.vert` es código muerto** y además declara un `PerObjectData` DESACTUALIZADO (sin los campos de material). Nadie lo compila hoy; el día que alguien lo use, falla al LINKAR sin decir por qué. Borrarlo o actualizarlo. | `assets/shaders/preview.vert` |
| 7 | **Nadie fija la raíz de assets salvo el editor**: `Shader::setBaseDir` no lo llama ni el motor ni Survival, así que ambos dependen de que el cwd sea el del ejecutable. El editor ya la deriva de `SDL_GetBasePath`; el resto sigue a merced de desde dónde se lance. | `Renderer/Shader.h` |
| ~~9~~ | ✅ **NO EXISTIA (2026-08-24).** "En OpenGL un compute no puede muestrear texturas" fue un hecho durante una sesión entera: el generador devolvía 0,00 en los 16 641 téxeles y el terreno salía sin continentes. **Falso.** Todos los síntomas venían de una **fence que faltaba DESPUÉS de `copyBuffer`**: se leía el destino a medio llenar y se interpretaba como que el shader había calculado mal. En Vulkan no se notaba, así que parecía un fallo del backend de GL. Era del banco. Arreglado con `copyThenWait` en los tres tests que lo tenían. | `tests/RHITestMain.cpp` |
| ~~9b~~ | ✅ **TAMPOCO EXISTIA**: los 399,59 m de divergencia GL↔Vulkan en `testTerrainNodeRender` eran la MISMA fence. Con ella, GL da 0,0204 m. | — |
| 14 | ⚠️ **El contrato de `copyBuffer` + `mappedData` no está documentado en el RHI**, y no esperar no da error: da datos a medio llenar. Debería exigir la fence en la firma, o hacerla dentro. Tres tests cayeron en lo mismo. | `src/Haruka/RHI/RHIDevice.h` |
| 10 | **Un render target offscreen deja el backend movido.** `testTerrainNodeShadeCost` es el único test que dibuja a un target propio, y tras él falla el siguiente que lee píxeles del framebuffer por defecto. NO lo explican ni el viewport (`beginRenderPass` lo restaura), ni destruir el target, ni un frame de restauración explícito. Mitigado poniéndolo EL ÚLTIMO del banco — mientras siga así, nadie puede añadir un test detrás sin comprobar que no hereda basura. | `src/Haruka/RHI/` |
| 11 | **`readPixels` solo sabe leer del framebuffer por defecto.** No hay forma de leer un render target offscreen, así que cualquier test que dibuje a 1080p tiene que hacer su contraprueba en la ventana. | `RHIDevice.h` |
| ~~12~~ | ✅ **ARREGLADO (2026-08-24)**: el comentario cita ahora los nueve shaders que de verdad leen el binding 16. | `src/Haruka/Game/planet.cpp` |
| 13 | ✅ **ARREGLADO, y encontrado de camino**: `HARUKA_GL_SPIRV` **solo sabía encender**. Con `=0` caía al camino automático, que enciende SPIR-V en cualquier GL 4.6 — así que un experimento que creía comparar "con SPIR-V / sin SPIR-V" comparaba SPIR-V consigo mismo, y me dio por descartada una hipótesis correcta. | `src/Haruka/RHI/OpenGL/GLDevice.cpp` |
| ~~8~~ | ✅ **ARREGLADO (2026-08-24)**: el clear usa un gris azulado DECLARADO cuando no hay planeta activo, en vez del ~0,005 que devuelve `getSkyColor` para el espacio. Con planeta no cambia nada. | `ApplicationRender.cpp` |
| 8-viejo | **El clear del frame usa el color de cielo aunque no haya cielo**: sin planeta activo `getSkyColor` devuelve 0.005 → un viewport casi negro que parece roto. Para el editor conviene un fondo neutro declarado, no el del espacio. | `ApplicationRender.cpp` |

⚠️ **Sobre el bug 5 y cualquier cambio al UBO per-object**: un bloque `uniform` debe declararse
**IDÉNTICO en todas las etapas del mismo programa**. Declararlo con menos campos en una de ellas da
`definitions of uniform block do not match` **al LINKAR**, no al compilar, y el pase se queda mudo
sin error visible. `simple.vert` linka con `final.frag` **y** con `preview.frag`: los tres van a la vez.

### 🔴 ABIERTO — la colisión no coincide con el render (2026-08-25)

Andoni lo confirmó mirando el alambre (`HARUKA_COLLISION_WIRE=1`): *"no son iguales"*. El autotest del
propio motor lo mide y dice explícitamente que debería ser ~0:

    AUTOTEST del alambre: peor 0,0418 m · media 0,0014 m · radio tangente 6..274 m
    distribucion: 4 de 141 por encima de 2 cm · 0 por encima de 5 cm  ->  OUTLIERS
    el PEOR: radio tangente 76,7 m · malla 991,652 m vs funcion 991,694 m (delta -0,0418 m)

**Es la forma de "me engancho en sitios concretos"**, no de "el suelo entero está mal": 4 vértices de
141 pasan de 2 cm, la media es 1,4 mm. Rango observado del pico entre ejecuciones: 0,04-0,10 m.

**Ya descartado, con medida:**
- **No es el corte de octavas.** El render corta en el téxel (0,5965 m) y la referencia en
  `TERRAIN_TRIM_FLOOR` (0,5 m), y la diferencia de altura es **0,0000 m**: las dos cotas caen bajo la
  guarda de la octava fina, que entra con peso 1 en ambas (`terrain_render_vs_reference_cut`).
- **No es el LOD.** Las columnas `triM0` y `triMr` del autotest dan lo mismo.
- **No es la forma del terreno.** 13,8° de pendiente máxima entre celdas de colisión y 0,123 m de
  desnivel, contra un límite de 50° y un escalón de 0,40 m (`terrain_collision_walkability`).
- **No es el ancla** (arreglado hoy: 0,000 de celda de desfase).
- **No es la dirección de muestreo en float** (arreglada hoy en `ringSample`; el twist del propio
  motor bajó 0,035 → 0,029 m).

**Encontrado un contribuyente real, medido, que explica la MEDIA pero no el pico**
(`terrain_ring_sample_lateral_shift`): `ringSample` muestrea la altura en `pc + dir·R` —a **nivel del
mar**— pero el vértice representa el punto a `R+h`, que cae en la tangente `x·(R+h)/R`, no en `x`.
Jolt lo coloca en `x`. Con el jugador a 991 m:

| radio | desplazamiento lateral | error de altura |
|---|---|---|
| 77 m | 0,0121 m | 0,0025 m |
| 256 m | **0,0408 m** | 0,0074 m |

✅ **ARREGLADO (2026-08-25)**: `ringSample` corrige la dirección con la altura y vuelve a muestrear
donde el vértice va a estar de verdad (una sola iteración; la corrección es de 1e-4 relativo).

| autotest del alambre | antes | ahora |
|---|---|---|
| media | 0,0014 m | **0,0004 m** |
| vértices por encima de 2 cm | 4 de 146 | **1 de 146** |
| pico | 0,0418 m | 0,0418 m (el mismo vértice) |

⚠️ **El factor va al revés de lo que parece, y se probó mal primero** (media 0,0014 → 0,0034 y de 4 a
10 outliers): el vértice que Jolt coloca en `(x, altura, z)` está a `R + altura` del centro, así que
la razón tangencial de SU dirección es `r/(R+h)` — **menor** que la de `dir`. Hay que CERRAR el rayo
(`k = R/(R+h)`), no abrirlo.

**Queda UN outlier**, siempre el mismo: radio 78,4 m, delta −0,0418 m, anillo 2 (celda 2 m). No lo
mueve la corrección, así que es de otra causa y está sin identificar.

⚠️ Medir esto con solo el detalle (sin la altitud base) da 0,0001 m y parece despreciable: el efecto
es proporcional a `h/R` y **la base es 991 m de los 991**. Un test sin bake mide otro problema.

⚠️ Y un efecto colateral medido que nadie evaluó: la celda del anillo fino bajó de **4 m a 0,5 m** por
paridad, y la cápsula pasó de tocar 1-2 triángulos a **7 estando quieta** (`CharContacts`, con
`HARUKA_DIAG=1`). Con `mWalkStairsStepUp = 0,40 m` sobre baches de 0,12 m, el camino de «subir
escalera» de Jolt se dispara en terreno normal. `HARUKA_CHAR_STEPUP` / `HARUKA_CHAR_STEPDOWN` lo dejan
probar sin recompilar.

### ✅ CERRADO — "me atasco, me deslizo, va pesado y me muevo estando quieto" (2026-08-26)

**No era la forma del suelo.** El personaje PARADO acumulaba la caída sin tope. La sonda `CharContacts`,
quieto sobre terreno llano (`HARUKA_DIAG=1`):

    onGround=1 · v radial -11.4 m/s · v TANGENCIAL 0.005 m/s
    onGround=1 · v radial -21.4 m/s · v TANGENCIAL 0.005 m/s
    ...
    onGround=1 · v radial -83.4 m/s · v TANGENCIAL 0.005 m/s      ← ≈ -10 m/s por segundo

`CharacterVirtual` **no devuelve la velocidad cancelada por el contacto** (no es un rígido), y
`PhysicsEngine.cpp` integraba `gvec * dt` en TODOS los pasos. A 83 m/s el personaje pide meterse
**1,3 m dentro del terreno cada frame** y la colisión lo expulsa: caro (pesado), inestable (el sentido
de la expulsión depende de qué triángulos toque → "me redirige", "pisa un montículo") y errático con el
paso de escalera. Los cuatro síntomas, una causa. La tangencial era 0,005 m/s: **no resbalaba**.

**Arreglo** (patrón de los ejemplos de Jolt): la gravedad se integra **sólo en el aire**; apoyado se
anula la componente que empuja contra el suelo. A `ExtendedUpdate` se le sigue pasando `inGravity`,
que la usa para el escalón y el pegado al suelo.

| quieto sobre el suelo | antes | ahora |
|---|---|---|
| v radial tras 8 s | −83,4 m/s | **±0,000 m/s** |
| v tangencial | 0,005 m/s | 0,000 m/s |

Test de regresión `physics_character_resting_velocity`, con **contraprueba del propio test**: con el
`if` desactivado a mano da 78,5 m/s y FALLA; con el arreglo, 0,163 m/s. Y dos contrapruebas dentro
(sin ellas lo aprobaría un motor sin gravedad, que es peor que el bug): **(B)** en el aire la gravedad
sigue viva (−9,802 m/s tras 1 s) y **(C)** apoyado, la velocidad tangencial que se le impone sobrevive
(anda a 4,00 m/s). ⚠️ `Y=0,500` en los dos casos: **no se hundía**, sólo se clavaba — por eso el bug
era invisible mirando la posición.

### ✅ CERRADO — "al girar la cámara aparece un segundo terreno encima" (2026-08-26)

**El fallback por ancestro dibuja el nodo ancestro ENTERO**, y un ancestro cubre a sus cuatro hijos, no
solo al que falta. Si una hoja no está residente pero sus hermanas sí, se emiten las dos cosas: el
padre (que tapa las cuatro cuartas partes) y las hermanas finas. Dos superficies en el mismo sitio. Y
como el ancestro puede estar muchos niveles por encima, **una sola hoja que falta en el borde del
frustum pinta una sábana sobre toda la vista**.

Medido con la cámara girando y el pool **caliente** (`terrain_node_overlap_on_turn`, 60 frames de
calentamiento antes de medir — hacerlo en frío mide la carga inicial, que es otra cosa):

| girando | emitidos | tapados por un ancestro |
|---|---|---|
| como estaba | 499 | **457 (91,6 %)** |
| re-resolviendo | 252 | **0** |
| quieto (contraprueba) | 252 | 0 |

Las dos superficies se separan hasta **20,6 m** (el peor tapado, 7 niveles bajo su ancestro).

**No era falta de recursos**, y esto descartó la explicación fácil: 0 desalojos, 364 residentes de
2048, y 8-20 fallos por frame contra un presupuesto de 170. Lo que faltaba era **usar lo que ya se
había generado antes de dibujar**: la resolución se hacía ANTES de generar, así que la hoja nueva se
resolvía contra un pool que todavía no la tenía. Traza por frame del giro:

    f1 tapados  59 (caida 4 niv)    f4 tapados 274 (caida 7 niv)
    f2 tapados  18 (caida 2 niv)    f5 tapados  35 (caida 2 niv)

Un destello de un frame, cada dos frames, mientras giras.

**Dos arreglos, los dos medidos:**
1. **Re-resolver tras generar**, en el mismo frame (`TerrainNodeRenderer.h`). 457 tapados → 0, y de
   regalo el conjunto dibujado baja de 499 a 252 instancias: los ancestros gordos ya no se emiten.
2. **`nodeCoveredMask`** deja el conjunto como una PARTICIÓN (solo los maximales) para cuando el
   presupuesto no dé de sí. No abre agujeros —lo que se quita estaba tapado por algo que sigue— y **no
   empeora el LOD: el peor error en pantalla es el mismo, 31,9 px**, porque el ancestro ya se dibujaba.
   Solo corre si hubo alguna caída por ancestro; en régimen no corre.

⚠️ **El log casi lo esconde.** `TerrenoV5` imprime 1 de cada 120 frames y el valor instantáneo daba
`TAPADOS 0` siempre. Con el **pico de la ventana**, el mismo log en el juego da `TAPADOS 1238 a 14
niveles` — peor que en el banco headless. Para un artefacto de un frame hay que loguear el máximo del
intervalo. (Y el vsync no revela un destello, lo **alarga**: con los fps capados dura más en pantalla.)

### 🟡 ABIERTO — la caída por ancestro llega a 14 niveles, y SOLO mientras entra terreno (2026-08-26)

Con la doble superficie ya quitada, queda el otro artefacto: la caída por ancestro se va a **14
niveles** (una hoja de nivel 17 resolviendo a un nivel 3) y con la partición eso dibuja **el nodo
grueso en vez de** los finos que tapa. Un frame, pero se ve.

**Lo que la medida SÍ dice** (sonda `TerrenoV5`, picos por ventana de 120 frames):

    res 1624/2048  desal    0 (rompen    0)  VIVOS 2451/2048  TAPADOS 1246 a 14 niv · SIN GENERAR 0
    res 1624/2048  desal    0 (rompen    0)  VIVOS  188/2048  TAPADOS    0 a  0 niv · SIN GENERAR 0
    res 2048/2048  desal  373 (rompen    0)  VIVOS 1555/2048  TAPADOS  204 a  5 niv · SIN GENERAR 0
    res 2048/2048  desal 5894 (rompen  872)  VIVOS 1685/2048  TAPADOS 1124 a 14 niv · SIN GENERAR 0
    res 2048/2048  desal 8227 (rompen 1335)  VIVOS 1709/2048  TAPADOS 1209 a 14 niv · SIN GENERAR 0

- **`SIN GENERAR 0` en TODAS las ventanas.** No hay ni un solo evento en un frame que no estuviera
  generando nodos: **no es un fallo de estado, es el transitorio del streaming**. Esa columna es la que
  decide y por eso está separada — un único número no distingue las dos cosas.
- **`rompen cadena` sigue a los desalojos**: 0, 0, 0, 872, 1335. El LRU sí rompe eslabones, pero solo
  cuando ya está desalojando.
- **La capacidad ayuda y no cura**: a 4096 quedan 197 roturas y 12 niveles (contra 872-1335 y 14). Y
  `residentes == capacidad` NO es señal de nada: cualquier LRU acaba lleno, también a 4096.

**Lo que se probó y NO sirve, con la medida, para que nadie lo repita:**
- **Proteger en el LRU a los nodos con hijos residentes.** Llegaba a saltar 146-205 huecos en el
  barrido, pero ninguno era el que el LRU iba a elegir: resultado idéntico al último dígito en los tres
  regímenes. Revertido. `terrain_node_pool_chain_eviction` guarda la medida.
- ⚠️ **Y ese test headless daba `rompen cadena = 0` mientras el juego daba 358-1335.** El banco no
  reproducía la condición (regenera todo cada frame y el orden nunca la destapa). **La conclusión buena
  salió del juego, no del test** — anotado porque el error fue creer al banco.

**Lo que sí se arregló de camino:** `publish` ponía `lastUsed = m_frame` en el nodo nuevo **sin tocar a
sus ancestros**, y `touchAncestors` corta en cuanto ve un eslabón ya marcado con este frame. La
siguiente hoja que sube se paraba ahí y el padre se quedaba con la marca vieja. Es una violación real
de la suposición del corte. ⚠️ **Arreglado, pero NO se le puede atribuir mejora**: la varianza entre
ejecuciones (358, 565, 872, 1303, 1335) se come el efecto.

**A ojo, para distinguir los dos artefactos** (son distintos y solo mirándolos se separan):
`HARUKA_TERRAIN_V5_NOPART=1` apaga la partición — con ella se ve un parche GRUESO, sin ella se ven las
DOS superficies peleando por el z-buffer.

### ✅ CERRADO — la huella del fallback y los 390 MB del pool eran el mismo problema (2026-08-26)

Andoni: *"creo que es de arquitectura y cómo está creado más que de presupuesto"*. Lo era.

**El fallo.** La identidad GEOMÉTRICA de un nodo estaba atada a su slot de datos. Si la hoja pedida no
estaba residente, el pool devolvía un ancestro y se dibujaba **la huella del ancestro**, que cubre 4^k
hojas. Medido con la cámara girando y el pool caliente (`terrain_node_fallback_footprint`):

    2 hojas sin residencia, caida de 5 niveles
      area rota con la huella del ANCESTRO : 101,66 % de lo visible
      area rota con la huella de la HOJA   :   0,12 %
      -> el fallback estropea 820x su propia area

**DOS hojas de ~250 rompían la pantalla entera.** Por eso ningún ajuste del pool movía el número, y
por eso las tres cosas que probé antes (proteger la cadena en el LRU, presupuesto por segundo, más
capacidad) no sirvieron: atacaban la frecuencia del fallo, no su amplificación.

**Y no había regla de "dibujar o no" que saliera del dilema** — las dos se probaron EN EL JUEGO:

| regla | veredicto | qué pasa |
|---|---|---|
| basta un descendiente dibujado | *"ha mejorado, por lo menos el cercano, el lejano sigue mal"* | quita la sábana pero deja sin dibujar la huella de la hoja |
| tapado ENTERO | *"con este cambio es peor en general"* | no abre agujero, pero lejos no se cumple y la sábana se queda |

**EL ARREGLO — la hoja se dibuja SIEMPRE en su propia huella.** Si los datos vienen de `k` niveles más
arriba, lee el sub-rectángulo que le corresponde en la rejilla del ancestro: el téxel `t` cae en
`(cells·sub + t) / 2^k` con `sub = índice mod 2^k`, con bilineal entre téxeles
(`harukaNodeSample` en `terrain_node.vert`). Ni sábana ni agujero: un trozo menos detallado, del
tamaño que le toca, que se afina al frame siguiente.

`terrain_node_subrect_mapping` prueba que la coordenada apunta **al mismo punto de la cara del cubo**
que el téxel de la hoja: **0,000000 m** en 374 casos (niveles 6/11/17 × k=1..8, con índices NO
alineados a propósito). Contrapruebas: un téxel de más desplaza **1 221 m**; olvidar el sub-índice,
**3 283 km**.

**Y de ahí sale el otro problema, el de la memoria.** Cada nodo guardaba TRES mapas —el suyo, el del
padre y el del abuelo— sólo para poder fundirse hacia arriba, porque el shader únicamente sabía leer
su propio hueco. Sabiendo leer el sub-rectángulo del hueco del padre, las copias sobran:

| | antes | ahora |
|---|---|---|
| por nodo | 195 KB (3 mapas) | **65 KB (1 mapa)** |
| huecos | 2 048 | **4 096** |
| VRAM del pool | 390 MB | **260 MB** |
| pico de nodos VIVOS a la vez | 2 445 — **no cabían** | 1 747-2 385, caben |

⚠️ **Es además MÁS fiel**: el vecino grueso dibuja TRIÁNGULOS entre sus muestras, no la función
evaluada en mi punto. Leer su rejilla interpolada es exactamente la superficie contra la que hay que
cerrar la costura; la copia apuntaba a otra cosa parecida.

⚠️ **Contrapartida declarada**: el morph ahora depende de que el PADRE esté residente (antes la copia
estaba siempre). Si no está, `parSlot = -1` y no se morfea, en vez de leer el hueco 0 —que sería un
trozo de planeta cualquiera—. Lo mismo para el abuelo y para el salto de mapa por stride.

En el juego: `sel N -> dibujados N` con **SIN HUECO 0** siempre, y el pico de `por ancestro` baja de
520-1 200 a **0-216** pasada la carga.

⚠️ **LO QUE NO SE PUEDE AFIRMAR, Y YO LO AFIRMÉ**: que el RSS total del proceso bajara. Seis tomas del
mismo binario dan **823, 1 063, 1 322 MB con 2 048 huecos y 1 334, 1 038, 1 244 MB con 4 096**: los
rangos se solapan enteros. La dispersión entre ejecuciones (±500 MB) se come el efecto. Por el mismo
motivo, el *"la máscara costaba 530 MB"* que escribí antes (1 358 contra 827) **no está sostenido** —
cae dentro de esta misma dispersión. Lo único determinista es lo que el motor reserva y loguea.
**Para hablar de RSS hace falta un método que controle esa varianza.**

### 🔴 ABIERTO — el coste real del frame: NO es generar, es DIBUJAR (2026-08-26)

Andoni: *"se ve como el terreno se reconstruye"* y *"hay como 30 ms en juego sin mostrar en panel"*.
Las dos cosas tienen la misma respuesta y sale del profiler.

**Los 30 ms que faltaban en el panel.** El panel mide scopes de **CPU**, y la CPU no hace nada:

    game.onUpdate                      0.15 ms
    renderFrameContent                 2.33 ms   <- TODO el trabajo de CPU
      frame.compute.prepare              1.03 ms
      scene.prop.instanced               0.61 ms
      planet.v5.nodes                    0.12 ms
    present.swap(espera GPU/vsync)    31.24 ms   <- AQUI, y con HARUKA_NO_VSYNC=1

O sea: el frame es **espera de GPU**, y el profiler no tiene timers de GPU, asi que todo el coste
aparece agregado en `present.swap`. **Falta instrumentar la GPU por pase.**

**Coste de GENERAR un nodo**, medido con fence (`v5 F1: coste de generar nodos en GPU`), nivel 18,
16 641 texeles por nodo, tanda amortizada de 256:

| nodos por tanda | ms/nodo total | sin evaluar relieve | relieve |
|---|---|---|---|
| 1 | 0,1175 | — | (una sola tanda: ruido) |
| 16 | 0,0592 | 0,0183 | 69 % |
| 256 | **0,0555** | 0,0151 | **73 %** |

Reparto: **relieve 0,0404 ms/nodo · proyeccion+escritura 0,0151**. Y el A/B del cambio de esta sesion
(tres mapas por nodo -> uno): **0,1393 -> 0,0555 ms/nodo, 2,5x mas barato** (backend lento: 0,2016 ->
0,1228, 1,64x).

⚠️ **No hay mas que rascar por nodo**: el 73 % es evaluar el relieve — **56 hashes por texel** (8
esquinas x 7 octavas) — y eso no se abarata sin cambiar los valores, lo que romperia la paridad con la
fisica. El ruido ya hace el `floor` en double y el hash y la interpolacion en float.

**PERO GENERAR NO ES EL PROBLEMA.** A/B sobre el mismo binario (Vulkan, sin vsync):

| config | `present.swap` (GPU) | frame | triangulos |
|---|---|---|---|
| base (VERTPX=4) | **29,8-32,8 ms** | 35,1 ms | 6,9 M |
| VERTPX=8 | **12,2-12,6 ms** | 16,9 ms | 2,0 M |
| sin pase v5 (`HARUKA_TERRAIN_V5=0`) | **7,9-8,1 ms** | 17,0 ms | — |

**El pase de terreno cuesta ~22 ms de GPU**, y baja a 4,3 ms con 3,5x menos triangulos. Generar 85
nodos son 4,7 ms; **dibujarlos, 22**. Confirmado ademas por el A/B del presupuesto: bajarlo de 170 a
85 nodos/frame **no movio el frame** (OpenGL 70-73 ms, Vulkan 33,4-33,9).

✅ **DECIDIDO POR ANDONI MIRANDO: `VERTPX = 8` pasa a ser el valor por defecto.** Su veredicto con 8:
*"se sigue viendo bien y sin 20 ms de GPU"*. Son **18 ms de GPU** por una diferencia visual que el
autor da por buena. El coste del terreno nunca fue generarlo, sino dibujarlo.

**Reparto de la GPU con VERTPX = 8** (Vulkan, `HARUKA_NO_VSYNC=1`, por diferencia entre configs):

| A/B | GPU (`present.swap`) | lo que atribuye |
|---|---|---|
| base | 12,65-12,89 ms | — |
| `HARUKA_NOBLOOM=1` | 11,17-11,52 ms | **bloom ≈ 1,4 ms** |
| `HARUKA_TERRAIN_V5=0` | 8,05-8,13 ms | **terreno ≈ 4,6 ms** |
| las dos | 5,28-5,90 ms | **fondo ≈ 5,6 ms** (cielo, mar, props, nubes, composite, UI) |

Descartados con medida: props ≈ 0-0,4 ms · sombra ≈ 0 · agua ≈ 0,4 ms · `RenderScale = 1,00` (no hay
supersampling) · apagar las nubes sale **mas caro** (13,4 contra 12,0: el camino alternativo de
`sky.frag` cuesta mas que el volumetrico).

⚠️ **UNA MEDIDA MIA QUE NO VALIA, Y POR QUE.** El primer interruptor de post saltaba el pase ENTERO con
un `return` y daba "1,0 ms", que leido a la ligera dice "el post cuesta 11,5 ms". Es falso: **ese pase
es quien vuelca la escena al swapchain**, asi que sin el no hay nada que presentar y `present.swap` no
espera a nada. El interruptor bueno apaga SOLO el bloom (`HARUKA_NOBLOOM`) y deja el composite. Regla:
un interruptor de A/B que ademas quita el trabajo de presentar no mide un pase, mide otra cosa.

⚠️ **Y FALTA LO DE FONDO: EL PROFILER NO MIDE GPU.** Todo esto se ha sacado apagando pases y restando,
porque el RHI no tiene *timestamp queries* y las fences señalan al ENVIAR el frame, asi que no sirven
para cronometrar dentro. Mientras no las haya, el panel seguira enseñando 2,5 ms de CPU y escondiendo
el resto en `present.swap`. **Instrumentar la GPU por pase es la tarea que desbloquea las demas.**

⚠️ Y de camino se separo el presupuesto de generacion de la capacidad del pool: era `capacity/24`, asi
que subir el pool a 4 096 por COBERTURA doblo tambien el ritmo de generacion a 170 nodos/frame sin que
nadie lo pidiera. Ahora es 85 fijo, documentado con la medida.

### ⏸️ PAUSA en terreno/rendimiento — siguiente frente: VULKAN POR DEFECTO (2026-08-26)

Decision de Andoni: *"apuntar todo, hacer una pausa con esto y arreglar por completo el vulkan para
que se vea bien y sea el default definitivo"*.

**Estado en el que se deja el terreno** (todo medido, nada pendiente de verificar salvo lo que se dice):

| pieza | estado |
|---|---|
| gravedad del personaje acumulandose apoyado | ✅ cerrado, con test y contraprueba |
| "segundo terreno al girar" (resolver antes de generar) | ✅ cerrado, 457 tapados -> 0 |
| huella del fallback (sub-rectangulo) | ✅ cerrado, 820x -> 1x, mapeo exacto a 0,000000 m |
| 3 mapas por nodo -> 1 | ✅ 195 -> 65 KB/nodo · pool 2 048 -> 4 096 huecos · 390 -> 260 MB |
| presupuesto atado a la capacidad | ✅ separado, 85 nodos/frame fijos |
| `VERTPX` 4 -> 8 | ✅ por defecto, validado a ojo por Andoni: −18 ms de GPU |
| reparto de la GPU | ✅ terreno 4,6 ms · bloom 1,4 ms · fondo 5,6 ms |

**Lo que queda apuntado y SIN hacer**, por orden de lo que desbloquea:
1. **Timestamps de GPU por pase en el RHI.** Es la tarea que desbloquea las demas: hoy el panel enseña
   2,5 ms de CPU y esconde el resto en `present.swap`, y todo el reparto de arriba ha salido apagando
   pases y restando. Las fences no sirven (señalan al ENVIAR el frame).
2. **Tope de stride para los nodos lejanos.** Llegaba a 4 porque solo habia tres mapas; con el
   sub-rectangulo ese limite ya no existe. Quita triangulos **donde no se notan**, al reves que
   `VERTPX`, que los quita en todas partes.
3. El outlier del alambre de colision (radio 78,4 m, −0,0418 m, anillo 2).
4. El escalon de 0,785 m entre niveles (techo estructural del morph: un nodo dibujado siempre tiene
   `morph < 1`).
5. Esquinas en orbita · props sin geomorph.

### 🔴 EN CURSO — Vulkan bien visto y por defecto (2026-08-26)

**Primera pista, y encaja con `vulkan-is-opengl-assumed`**: `Camera.cpp` compensa el eje Y de Vulkan
con `p[1][1] = -f` (invertir el VIEWPORT se probo y rompe el post: espeja los quads a pantalla
completa y con el bloom iterando cambia la PARIDAD de espejados). Pero invertir la PROYECCION **espeja
la geometria 3D**, y con ella el bobinado efectivo que ve el rasterizador — mientras
`VKPipeline.cpp` declara `VK_FRONT_FACE_COUNTER_CLOCKWISE` **siempre**.

Hipotesis: para geometria 3D, Vulkan deberia tratar como frontal el bobinado CONTRARIO al de GL. Eso
explicaria exactamente lo unico que esta medido de este fallo:

    con CullMode::Back    OpenGL cobertura 97,4 %   ·   Vulkan 3,4 %  (descarta la cara BUENA)

⚠️ Y lo que hay que explicar ANTES de tocarlo: otros pipelines con `cull = Back` (props, malla base,
`nearground.vert`) *parecen* verse bien en Vulkan. O su malla esta bobinada al reves y los dos
espejados se cancelan, o estan igual de mal y nadie lo ha mirado. **Hasta saber cual de las dos, no se
toca `frontFace`**: es un cambio global.

❌ **HIPOTESIS DEL BOBINADO: REFUTADA.** `testCullWindingWithProjection` ya lo prueba y pasa en los
dos backends: un triangulo antihorario con la proyeccion REAL del motor y `cull = Back` **se ve** en
GL y en Vulkan. El convenio de cara frontal no esta invertido.

### ✅ CERRADO — Vulkan renderizaba TODO a 720p y lo estiraba a 1080p (2026-08-26)

Andoni: *"imgui no es nitido pero creo que es por el escalado en pantalla completa"*. La intuicion era
correcta y el alcance mucho mayor: **no era la UI, era el juego entero**.

Sonda `HARUKA_UI_SCALE_LOG=1`, que imprime los TRES tamanos que tienen que casar:

    OpenGL   SDL en pixeles 1920x1080 · DisplaySize 1920x1080 · escala 1.000 -> la UI pinta 1920x1080
    Vulkan   SDL en pixeles 1920x1080 · framebuffer 1280x720  · escala 0.667 -> la UI pinta 1280x720
                                                                 FontGlobalScale 1.500

**Causa raiz** (sonda en `VKSwapchain::chooseExtent`):

    swapchain extent: surface dice 0xFFFFFFFF (indefinido: mando yo) · SDL en pixeles 1280x720

La ventana **arranca a 1280×720** y crece despues. En Wayland el surface responde "decide tu"
(`currentExtent = 0xFFFFFFFF`) y **no marca el swapchain como obsoleto al redimensionar**: esperar a
`OUT_OF_DATE` es asumir una semantica que Wayland no da. OpenGL no lo sufre porque su framebuffer por
defecto sigue a la ventana solo. Es otra vez el patron de `vulkan-is-opengl-assumed`.

**Arreglo**: `VKDevice::beginFrame` compara el tamano REAL en pixeles con el del swapchain y lo recrea
si no casan. Dos enteros por frame, sin depender de que el driver avise.

    la ventana es 1920x1080 y el swapchain 1280x720: recreando
    ventana 1920x1080 · framebuffer 1920x1080 · escala 1.000 · FontGlobalScale 1.000

La UI sale nitida porque su atlas deja de rasterizarse a 8,7 px para agrandarse x1,5.

⚠️ **Y ESTO INVALIDA TODAS LAS COMPARATIVAS GL↔VULKAN DE RENDIMIENTO DE ESTA SESION.** "Vulkan 35 ms
contra OpenGL 70 ms" comparaba **el 44 % de los pixeles** contra el 100 %. Los repartos de GPU por pase
(terreno 4,6 ms, bloom 1,4 ms, fondo 5,6 ms) se midieron TODOS en Vulkan a 720p: **las proporciones
entre pases siguen valiendo, las cifras absolutas no**. Hay que rehacerlas.

### ✅ CERRADO — "props y terreno se ven quemados" en Vulkan: era el BLOOM (2026-08-26)

**El bug**: el pase de bloom hace 1 + 2xN draws con parametros distintos y los escribia todos en el
MISMO UBO. En OpenGL cada draw se ejecuta al vuelo y eso funciona; **en Vulkan los comandos se GRABAN
y todos leen el ULTIMO valor**. Resultado: el bright-pass se quedaba con `threshold = 0` —la escena
ENTERA entraba al bloom— y el desenfoque horizontal se volvia vertical.

⚠️ **El propio codigo lo avisaba y nadie lo cerro**: *"OJO (Vulkan): ... habra que usar offsets
dinamicos o un UBO por draw. Anotado para cuando entre el VKContext."* Es el MISMO fallo que ya se
arreglo en el pase de terreno (un SSBO por grupo). **Van dos; hace falta un test del banco que lo cace
a la tercera**: dos draws con valores distintos en el mismo UBO y blend aditivo, que con el bug daria
`B+B` en vez de `A+B`. Sin hacer.

**Arreglo**: `m_bloomUBOs`, uno por draw, creados bajo demanda y reutilizados entre frames (tope real
1 + 2x8 = 17).

| hora congelada | OpenGL | Vulkan | ratio |
|---|---|---|---|
| antes, a=1.1 | 7,6 15,1 13,3 | 11,3 23,3 19,4 | 1,50 |
| antes, a=4.2 | 113,6 181,5 96,7 | 187,7 235,0 158,6 | 1,48 (el verde ya saturando a 235) |
| **ahora, a=1.1** | 7,6 15,1 13,3 | **7,6 15,1 13,3** | **1,00** |
| **ahora, a=4.2** | 113,6 181,5 96,7 | **113,6 181,5 96,6** | **1,00** |

**Y NADA DE ESTO SE PODIA MEDIR AL PRINCIPIO.** Hicieron falta tres herramientas, cada una porque la
medida anterior mentia:

1. **`HARUKA_DAY_ANGLE=<radianes>` congela la hora del dia.** El angulo del Sol se acumula con el `dt`,
   asi que dependia del tiempo de carga: el MISMO OpenGL dio `29,5 32,8 38,3` y `50,1 96,3 60,2` en dos
   tomas. Con esa varianza llegue a atribuir a Vulkan un frame "1,64x mas claro" — **retirado**.
2. **La captura del juego va DESPUES del present.** `readPixels` copia la ultima imagen PRESENTADA;
   llamarlo a mitad de frame devolvia en Vulkan algo que no era la escena: daba los MISMOS valores con
   el Sol en cualquier sitio y hasta con el terreno apagado (`cambia 0,0` contra `355,8` en GL). Es la
   regla que el banco de RHI ya documentaba y que `Application.cpp` no seguia.
3. **El volcado invertia las filas siempre** (convenio de GL), asi que la captura de Vulkan salia boca
   abajo. Ahora el orden depende del backend.

**Bisecar fue lo que lo cerro**, no mirar: con `HARUKA_NOBLOOM=1` los dos backends daban la MISMA
imagen (`112,8 182,2 96,2` contra `112,8 182,3 96,2`), y con el bloom encendido 1,48x. Eso señalaba el
pase sin ambiguedad.

### ✅ CERRADO — "las lineas de triangulos son blanco-azuladas": el ANILLO CERCANO sobraba (2026-08-26)

**No era el cielo colandose por las costuras**, y no era Vulkan. Test nuevo del banco (`escena: el
fondo NO se cuela por las costuras`): fondo MAGENTA, terreno encima con la vista 2, y se cuenta el
magenta superviviente. Al nadir, donde el terreno cubre el cuadro entero:

    sin dibujar :  65 536 de 65 536 magenta (100,0 %)   <- CONTRAPRUEBA del detector
    dibujando   :       0 de 65 536 magenta ( 0,0000 %)

Cero agujeros, en los dos backends.

**Era el anillo cercano peleando por el z-buffer.** Energia de borde en la captura del juego (|dif| con
el pixel de al lado; las lineas finas la disparan), hora congelada, con el post ENCENDIDO:

| | anillo ON | anillo OFF |
|---|---|---|
| OpenGL | 5,33 | **1,42** |
| Vulkan | 5,34 | **1,43** |

**Identico en los dos backends: no era un problema de backend.** El anillo dibuja dentro de ±192 m los
MISMOS triangulos que se pisan, y se diseño contra el CLIPMAP, **que le abria un hueco de 192 m**. El
pase v5 nunca abrio ese hueco: dos superficies coplanares sobre el mismo relieve. Literalmente lo que
la cabecera del v5 dice que viene a quitar.

**Arreglo**: no se dibuja cuando el pase v5 esta activo. `HARUKA_NEAR_RING=1` lo fuerza para comparar.
Lo que se pierde es la paridad EXACTA triangulo-a-triangulo cerca del jugador, y ya no hace falta: el
autotest del alambre mide **0,0004 m de media** con un unico outlier de 0,0418 m — 4 cm en el peor
vertice. Verificado por defecto: **borde 1,42 en OpenGL y 1,43 en Vulkan**.

⚠️ **DOS MEDIDAS MIAS QUE NO VALIAN, Y POR QUE:**
- **`HARUKA_NOBLOOM=1` NO apaga solo el bloom.** `m_postActive = (rscale != 1 || wantFXAA ||
  wantBloom)`, asi que con escala 1 y sin FXAA apaga **todo el post** y la escena deja de pasar por el
  target offscreen. La primera bisecion ("el bloom cuesta 1,48x") comparaba dos CAMINOS DE RENDER
  distintos. ⚠️ El arreglo del bloom (un UBO por draw) sigue en pie por otra via: la verificacion final
  fue con bloom ENCENDIDO en los dos backends y dio ratio 1,00.
- **Y el camino directo al backbuffer NO es la causa de nada aqui**: medido, la energia de borde es la
  misma con post (5,41) y sin post (5,43) en los dos backends. La hipotesis de la profundidad en punto
  fijo era plausible —OpenGL no pide `SDL_GL_DEPTH_SIZE` y Vulkan si crea su backbuffer en D32_SFLOAT—
  pero **la medida la descarta**. Queda anotada por si aparece otro sintoma por ahi.

### ✅ AÑADIDO — el banco ya dibuja UNA ESCENA: terreno + prop con luz (2026-08-26)

Pedido por Andoni: *"quiero que un test de motor dibuje una prueba de terreno y objeto como un prop con
iluminacion"*. El banco tenia `testTerrainLighting` y `testPropLighting` por separado, y el sintoma que
se persigue —*"props y terreno se ven quemados o sin luz"*— es justamente el que no se ve asi.

`escena: terreno + prop en el mismo pase, los dos con luz` dibuja los dos en el MISMO render pass con
la MISMA direccion de sol, dos veces (sol de frente y al otro lado), y mide la luminancia de cada uno
por separado dentro de la misma imagen — el prop en el centro, el terreno en una esquina:

    terreno (esquina)  137,8 -> 42,0   (cae 69,5 %)
    prop    (centro)   204,6 -> 58,6   (cae 71,3 %)

**Los dos responden al sol, y casi en la misma proporcion.** Asi que el camino de sombreado del prop NO
esta roto: lo blanco que se ve en el juego viene de otro sitio (material real sin albedo, tinte de
instancia o LOD), no del shader. Es un negativo util: acota donde NO buscar.

Para dibujar los dos en un pase hubo que partir `propLitPixel`: ahora acepta un `Context*` y devuelve
sus recursos en `PropRes`. ⚠️ No se destruyen dentro — en Vulkan los comandos aun no se han ejecutado
al volver y seria un uso-despues-de-liberar; los destruye el llamador tras `endFrame`.

Las dos capturas entran ademas en el careo GL↔Vulkan, y ahi el resultado es el que se queria ver:

    escena.terreno+prop sol A   0,00 % de pixeles distintos · |delta| medio 0,02 · peor canal 1
    color medio  OpenGL 203,5 205,0 206,4  ·  Vulkan 203,5 205,0 206,4

**Identicos.** Con el bloom y el swapchain arreglados, los dos backends dibujan la misma escena.

### 🟡 ABIERTO — "toda la cara con la misma luz, y es de Vulkan": CINCO hipotesis refutadas (2026-08-26)

Reportado por Andoni. **No he podido reproducirlo**: todas las medidas dicen que los dos backends
dibujan lo mismo. Lo que se ha descartado, con su dato, para que nadie lo repita:

| hipotesis | medida | veredicto |
|---|---|---|
| Calificador `flat` desajustado entre vertice y fragmento | 80 emparejamientos plausibles sacados del C++ | **0 desajustes** |
| Color por vertice leido como por INSTANCIA | captura .rdc: Vulkan 24 bindings `RATE_VERTEX` + 4 `INSTANCE`; GL, divisores 0 salvo dos bindings a 1 | correcto en los dos |
| Provoking vertex / polygon mode | 29 pipelines, todos `POLYGON_MODE_FILL`, sin la extension | descartado |
| Los backends dibujan distinto | diff pixel a pixel del juego, hora congelada | **solo difiere el texto del profiler** (esquina sup. izq.); \|delta\| medio 0,05 |
| Mi cambio de `VERTPX` 4 -> 8 (la mitad de vertices, normales mas bastas) | mismo suelo, A/B | **identico**: 17 colores y 99,5 % de vecinos iguales en los dos |

Y en el banco, la escena de terreno+prop carea **0,00 % de pixeles distintos** entre backends.

⚠️ **Una metrica mia que NO sirve para esto**: contar colores distintos / vecinos identicos no
distingue sombreado plano de degradado suave a 8 bits. El CIELO —degradado por construccion— da 40
colores y 99,6 % de vecinos iguales, igual que el suelo. Solo vale para A/B como el de `VERTPX`.

Las dos capturas (`testVColor.rdc` de Vulkan y `testGLColor.rdc` de OpenGL) envian geometria
comparable: 36 draws / 1 335 463 indices / 8 355 instancias contra 28 / 1 331 278 / 8 169. Son de
momentos distintos, asi que no se pueden carear draw a draw.

✅ **Y EL HUECO DEL BANCO QUE SÍ ERA REAL, cerrado.** Andoni: *"es un error que ya existia desde la
creacion del RHI"*. El hueco lo estaba: `testVertexColor` lo dice en su propio comentario —*"los tres
vertices del MISMO color: asi el centro es ese color exacto y no hay que razonar sobre la
interpolacion"*—. Comprueba que el atributo LLEGA, pero **con los tres iguales un fallo de
interpolacion lo pasa sin despeinarse**: un triangulo plano daria exactamente el mismo pixel central.

Nuevo `testVertexInterpolation`: UN triangulo con TRES colores (R/G/B) y cuatro puntos leidos.

    esquina A (231, 12, 12) · esquina B (127,116, 12) · esquina C (127, 12,116)
    centro    (127, 64, 64)
    separacion maxima entre esquinas: 104   (plano daria ~0)

**El RHI SI interpola**, y con cifras identicas en los dos backends. Asi que la hipotesis tampoco es
esa — pero el test que faltaba desde el principio ya esta, y a partir de ahora un fallo de
interpolacion no puede colarse.

**Lo que hace falta para seguir**: el EID del draw concreto que se ve mal en RenderDoc. Con eso se
puede mirar SUS entradas en el XML convertido en vez de razonar sobre el frame entero.

### ✅ CERRADO — el arranque estaba dominado por DESCOMPRIMIR PNG (2026-08-26)

`perf record` de 40 s del juego (Vulkan, RTX 3050). El perfil **no habla del frame, habla de la carga**:

    15,71 %  stbi__create_png_image_raw       5,34 %  stbi__fill_bits
    12,83 %  stbi__parse_zlib                 3,81 %  memmove
     1,71 %  stbi__create_png_alpha_expand8   2,40 %  bakeHeightMap

**~35 % de TODOS los ciclos del proceso descomprimiendo PNG**, y ni un punto caliente de render en
CPU — coherente con que el frame sea GPU-bound (`present.swap` se lleva el 83 %). ⚠️ Por eso un
profiler de CPU en este motor engaña por omision: mide el arranque, no el frame.

Las 8 capas de terreno de 4096x4096 se decodificaban **en serie**, una detras de otra:

    antes    4 240 ms + 5 654 ms = 9,9 s
    ahora    1 211 ms + 1 642 ms = 2,9 s     <- 3,5x, siete segundos menos de arranque

Son independientes (cada una escribe su propio hueco), asi que el bucle es paralelo por construccion;
`minLong` se calcula al unir, que es lo unico compartido.

⚠️ **Y se demuestra que carga LO MISMO, no se supone.** `HARUKA_TEX_SERIAL=1` vuelve a un hilo, y
comparando la captura del juego con la hora congelada: **0,0000 % de pixeles distintos, peor canal 0**.
Byte a byte igual.

**Lo que queda por ahi**: el bake sigue costando (`bakeHeightMap` 2,4 %) y las texturas se guardan en
PNG. Un formato ya descomprimido o comprimido para GPU (BCn/KTX2) quitaria el 35 % entero en vez de
repartirlo entre hilos. Sin hacer.

### ⚠️ MÉTODO — congelar la hora NO basta: hay que congelar la CÁMARA (2026-08-26)

`HARUKA_DAY_ANGLE` hace comparables dos ejecuciones en cuanto al Sol, pero **no en cuanto a adónde
mira la cámara**. Y sin eso, una región fija de la pantalla no significa nada. Me costó **tres
conclusiones falsas el mismo día**, y las tres dieron números creíbles:

1. Una medida de "suelo" cayó sobre la **barra de objetos** (colores planos de UI).
2. Otra sobre el **fondo entre los árboles**, no sobre los árboles.
3. La peor: sobre el **CIELO entero**. Concluí que *"la textura del terreno no llega a la pantalla"*
   con detalle local 0,12 — y era cielo. **Mirando al suelo de verdad da 8,30.** ❌ Retirada.

Añadido `HARUKA_CAM_PITCH=<grados>`, **respecto al horizonte LOCAL** (sobre una esfera un pitch
absoluto no quiere decir nada): conserva el rumbo y fija la inclinación. 0 = horizonte · −60 = el suelo
llena el cuadro · +90 = cenit.

⚠️ **Y una trampa que se llevó por delante otra medida**: `HARUKA_TERRAIN_V5_DEBUG=2` saca BLANCO del
shader del terreno, pero lo que llega al framebuffer ha pasado por atmósfera, nubes y post — así que
llega oscuro. Contar píxeles blancos daba "el pase v5 cubre el 0,3 % del cuadro". Contando los que
**CAMBIAN** al activar la vista, sin umbral de color: **89,3 %**. Para medir la huella de un pase, la
diferencia entre dos vistas es fiable; un umbral absoluto sobre el resultado final, no.

**Lo que sobrevive de las medidas de hoy** (cuadro completo o pares con la misma cámara en los dos
lados, así que no dependen de dónde se mire): el swapchain, el bloom, el anillo cercano, la carga de
texturas y el careo GL↔Vulkan. **Lo que no**: cualquier cifra por región anterior a este cambio.

### 🔴 ABIERTO — la luz de los props es un ESCALON, no una curva (2026-08-26)

**Lo encontro una idea de Andoni**: *"por que no pruebas a hacer un prop con luz en RHI completo?"*.
`testPropLighting` solo miraba DOS puntos —sol de frente y sol detras—, y con los extremos bien pasan
igual una respuesta correcta, una plana y una invertida. `testPropLightSweep` barre 12 angulos:

    204.7 204.6 204.3  82.2  58.7  58.7  58.7  58.7  58.7  82.2 204.3 204.6
      ###   ###   ###     #     #     #     #     #     #     #   ###   ###

**No es una curva, es un escalon.** La luz gira 60 grados y el prop no cambia ni una decima; hay UN
solo valor de transicion; medio circulo pegado a 58,7.

Y el numero lo identifica: **204,7 ≈ 0,80 × 255**, o sea el suelo constante de
`litCol = baseColor * (0.80 + 0.25 * sunLightColor)` en `prop_inst.frag`. Dentro de la banda iluminada
el prop **no responde al angulo de la luz en absoluto**.

Eso es, en un grafico, las dos quejas del autor: *"quemado"* (80 % fijo del albedo) y *"toda la cara
con la misma iluminacion"* (respuesta binaria). Y el terreno al lado usa `max(dot(n,L), 0)`, continuo
— por eso conviven mal: facetas planas y siluetas claras sobre un suelo suave.

⚠️ **Yo habia descartado esta hipotesis con una medida mal planteada.** El barrido de
`testSceneTerrainAndProp` movia la ELEVACION del sol, que apaga `sunLightColor` y hace bajar a los dos
por igual (peor desajuste 1,11x). Moviendo la DIRECCION a intensidad constante, el escalon salta a la
vista. **Barrer el parametro equivocado da un "responden igual" perfectamente creible y falso.**

Los dos backends dan la MISMA curva (204,7/204,6/204,3 contra 204,7/204,6/204,4): no es de Vulkan.

**Lo que queda es una decision de estilo, no un bug que medir**: que `litCol` siga a `N·L` en vez de
saltar a un suelo fijo, o al menos que la banda de transicion sea ancha. El comentario del propio
shader dice que la intencion era que props y terreno *"responden igual a la hora del dia"* — el suelo
de 0,80 lo rompe. Sin tocar: hay que verlo, no medirlo.

### ✅ CERRADO — VULKAN NO GENERABA LOS MIPMAPS: "los arboles lejanos salen blancos" (2026-08-26)

**El bug que Andoni llevaba toda la sesion señalando, y que yo negue tres veces.**

    OpenGL   glGenerateTextureMipmap(t.id)        <- genera los mips
    Vulkan   ii.mipLevels = t.mipLevels           <- los RESERVA
             si.maxLod    = (float)t.mipLevels    <- y permite muestrearlos
             (ni un vkCmdBlitImage ni un baseMipLevel > 0 en TODO el backend)

Los niveles 1..N eran **memoria indefinida**, y el nivel lo elige la DISTANCIA: de cerca se veia bien
(nivel 0, el unico subido) y de lejos salia basura, blanca en este driver. Es la misma familia que el
motor ya tenia escrita: *"en Vulkan un descriptor sin escribir es INDEFINIDO, no ceros"*.

Afecta a todo lo que pide `mipmaps`: props, **las cuatro capas de terreno**, IBL y texturas procedurales.

**Confirmado antes de tocar nada**, capando el muestreo al nivel 0 (`HARUKA_VK_MIP0=1`), color medio
de los arboles lejanos:

    Vulkan normal          123,1 121,8 129,2   <- el verde es el canal MAS BAJO
    Vulkan capado a mip 0  128,4 134,1 122,1
    OpenGL (referencia)    125,8 130,5 118,2

**Arreglo**: cadena de `vkCmdBlitImage` nivel a nivel en `createTexture`, con `TRANSFER_SRC` añadido al
uso de la imagen y `layerCount` cubriendo los arrays de una vez. Si el formato no admite blit lineal se
crea con UN nivel y se avisa — antes que anunciar niveles que nadie rellena.

**Verificado**: cero errores de validacion, y los dos backends coinciden hasta la decima:

    Vulkan   136,1 128,7 136,4
    OpenGL   136,1 128,6 136,4
    GL contra Vulkan (escena): 2,42 %   (ruido del banco ~3 %)

⚠️ **Y POR QUE TARDE TANTO EN VERLO.** Le dije tres veces que los backends dibujaban igual. Salia de un
banco cuyo ruido tapaba justo esto: **20 % en Vulkan** por el balanceo de los props, **93 %** por
capturar antes de que el terreno cargue, y regiones que median cielo creyendo medir suelo. Cada vez que
Andoni insistio tenia razon. **Un careo cuyo ruido no se ha medido no puede sostener un "son
iguales"** — y yo lo sostuve.

### 🔴 ABIERTO — el banco no comparaba los backends, y al hacerlo salen dos cosas (2026-08-26)

**Hueco del banco, y era el de fondo**: cada test dibuja, lee pixeles y comprueba una propiedad
*consigo mismo*. Los dos backends corren en el MISMO proceso, uno detras de otro, y **nadie comparaba
las dos imagenes**. Por eso una diferencia asi podia estar a la vista y pasar por buena:

    OpenGL   99,8 % de los pixeles cambian al encender el sombreado
    Vulkan   48,8 %                     <- misma escena, mismo test, la MITAD

Añadido `compareBackends()` en `tests/RHITestMain.cpp`: guarda la captura de cada backend bajo un
nombre y al terminar los dos las carea — % de pixeles distintos, |delta| medio, peor canal, **mapa
ASCII de lo que dibuja CADA UNO** y del sitio donde difieren. La forma identifica la causa, que es la
regla que ya cerro las "capas que tapan el terreno".

⚠️ **Trae dos auto-comprobaciones, y las dos hicieron falta**:
- **Espejado en Y**: `readPixels` devuelve GL de ABAJO ARRIBA y Vulkan de ARRIBA ABAJO. Comparar a
  ciegas da ~50 % de diferencia en cualquier escena no simetrica, que se leeria como "Vulkan dibuja la
  mitad" siendo solo el origen de lectura. Se mide de las dos formas y se dice cual casa.
- **Imagen plana**: una captura sin rango casa con cualquier otra igual de plana. El primer criterio
  ("pixeles distintos del primero") descartaba por plana justo la captura de cobertura y **TAPO el
  fallo**; ahora se mide por RANGO.

**HALLAZGO 1 — el banco asumia OpenGL, como el motor en su dia.** Cinco tests construyen su proyeccion
con `glm::perspective`, que es de GL: **no invierte la Y de Vulkan y da profundidad en [-1,1]** cuando
Vulkan espera [0,1] y recorta lo que se salga. Ningun careo a traves de ellos era valido. Arreglado en
`testTerrainNodeShadeCost` (usa `Camera::getProjectionMatrix`); **quedan cuatro**.

**HALLAZGO 2 — al horizonte los dos backends dibujan cosas distintas, y el sospechoso es GL.**
Con la proyeccion del motor y la vista 2 (blanco plano = solo cobertura), camara a 800 m:

    OpenGL   ########  el terreno cubre el 100 % del cuadro
    Vulkan   --------  cielo arriba
             ########  terreno abajo

Parecia que Vulkan perdia medio cuadro. **No lo pierde**: apuntando al NADIR —donde no puede haber
cielo— los dos cubren el 100 % y el |delta| medio cae de **131 a 5,6**. O sea que Vulkan dibuja cielo
encima del horizonte y **OpenGL pinta terreno ahi**. Con `cull = None` el pase rasteriza tambien la
cara de ATRAS del planeta; si el depth la rechaza, queda cielo. **La hipotesis a comprobar es que el
descarte por profundidad no esta haciendo lo mismo en los dos backends, y que el que falla es GL.**

Cifras del careo (256x256, con la proyeccion del motor):

| captura | pixeles distintos | \|delta\| medio | peor canal |
|---|---|---|---|
| vista2 cobertura (horizonte) | 51,56 % | 131,48 | 255 |
| vista2 NADIR (control) | 65,81 % | **5,61** | 33 |
| sin sombreado | 70,05 % | 22,55 | 65 |
| sombreado | 98,76 % | 50,95 | 151 |

⚠️ El careo **mide y no sentencia**: solo el caso NADIR tiene `CHECK`, porque hasta saber quien acierta
en el JUEGO marcar fallo acusaria al backend equivocado. La suite sigue en 0 fallos a proposito.

### 🟡 HECHO A FALTA DE MIRARLO — previews de iconos del inventario en Vulkan (2026-08-29)

Eran DOS problemas, y el segundo era el grande. El primero, el que se veia venir: el HUD pasaba a ImGui
un id de textura ENTERO (`unsigned int itemPreviewTexture`), que solo funciona con `ImGui_ImplOpenGL3`
—donde `ImTextureID` ES el nombre de textura de GL— mientras que `ImGui_ImplVulkan` quiere un
`VkDescriptorSet`. El segundo, al abrir el fichero: **`item_preview.cpp` no usaba el RHI**. Eran 345
lineas con **114 llamadas de OpenGL crudo** (shaders, FBO, renderbuffers, VAO y ~40 lineas de salvar y
restaurar estado para poder dibujar a mitad del frame de otro). Bajo Vulkan no hay contexto GL, asi que
no habia nada que puentear: habia que portar un renderer entero.

**Lo hecho:**

  · Motor: `Device::imguiTextureId(TextureHandle) -> uint64_t`. En GL devuelve el nombre de textura; en
    Vulkan un `VkDescriptorSet` de `ImGui_ImplVulkan_AddTexture` cacheado por textura. La clave del
    cache es `TextureHandle::id`, que se RECICLA, asi que `destroy(TextureHandle)` borra la entrada
    (con `RemoveTexture`) o la siguiente textura heredaria el descriptor de la anterior.
  · Shaders `assets/shaders/item_preview.vert/.frag`: el GLSL en linea del RHI es solo-GL
    (`PipelineDesc`, opcion C), asi que para Vulkan tienen que ser ficheros que el build pase a .spv.
    Los uniforms sueltos pasan a UBO en `binding = 0` (en Vulkan no hay uniforms fuera de bloque).
  · Juego: `itemPreviewTexture` devuelve `uint64_t` y renderiza con el RHI (render target + pipeline +
    UBO). Las ~40 lineas de salvar/restaurar estado de GL desaparecen: el pipeline trae el suyo.
  · **UN UBO POR ITEM**, no uno compartido. Al abrir el inventario se generan muchos iconos en el mismo
    frame, y en Vulkan los comandos se GRABAN: con un UBO compartido los N dibujos leerian el ULTIMO
    valor y todos saldrian con las matrices del ultimo item. Es el mismo fallo ya medido en el bloom.
  · `CONFIGURE_DEPENDS` en el glob de `SHADER_SOURCES` (CMakeLists). Sin el, un shader NUEVO no se
    compila hasta relanzar cmake a mano, y el fallo es mudo: falta el .spv, el pipeline no se crea y lo
    que fuera a dibujar no aparece. Se perdio un rato con exactamente eso.

**Lo medido** (test nuevo del banco RHI, "icono de inventario", caja alta y descentrada a proposito
porque una simetrica saldria igual del derecho que del reves):

    OpenGL  11688 px con tinta (17.83% del cuadro)  filas 0..127  1.9% · filas 128..255 98.1%
    VULKAN  11688 px con tinta (17.83% del cuadro)  filas 0..127  1.9% · filas 128..255 98.1%
    careo: 98.1% vs 98.1% (diferencia 0.0 pts)

**Y la trampa que solo aparecio al medir:** la primera version SI invertia la Y en la proyeccion para
Vulkan, copiando lo que hace `Camera.cpp`. Parece lo correcto y no lo es — aquello corrige la imagen que
se PRESENTA, y un icono es una textura que se MUESTREA: el tejel (0,0) ya es el de NDC y=-1 en GL y el
de y=+1 en Vulkan, asi que el convenio ya esta en el destino e invertir ademas la proyeccion lo aplica
DOS VECES. Con el flip la tinta caia en las filas 128..255 en GL y en las 0..127 en Vulkan (espejado, 0
errores, se dibujaba perfecto); sin el, identicos. El test lo deja comprobado con un CHECK, no impreso.

**FALTA MIRARLO.** Nada de esto demuestra que se vea un icono en pantalla: la partida corre en Vulkan 30 s
con 0 errores de validacion, pero el inventario no se abrio, asi que el camino del preview no llego a
ejecutarse en la partida real. Hay que abrir el inventario con objetos dentro y mirar. Aparte, si en GL
los iconos ya salian del reves (ImGui dibuja el tejel (0,0) ARRIBA, y en una textura de FBO de GL ese
tejel es el de ABAJO), ahora Vulkan sale igual de al reves: se igualo a GL a proposito, que es la
referencia mirada. Si al mirarlo estan volteados los dos, el arreglo es pasar `uv0=(0,1), uv1=(1,0)` en
los `AddImage` de `survival_hud.cpp` — no tocar la proyeccion.

### 🟢 ARREGLADO — "id duplicado": era de ImGui, y NO estaba en la pantalla de carga (2026-08-29)

Andoni sospechaba que era de ImGui y no de Vulkan, y acertaba. Es el detector del propio ImGui,
encendido por defecto (`imgui.h`, `ConfigDebugHighlightIdConflicts = true`).

**Pero no podia venir del loading**, y eso descarto el sitio donde se estaba mirando: durante la carga
`Init.cpp` solo dibuja `g_loading.render()` y vuelve, y ahi dentro no hay UN SOLO widget con id —
`TextColored` y `ProgressBar` se registran con id 0, que el detector ignora. Ademas el aviso solo salta
**al pasar el raton por encima** de un item cuyo id comparten varios visibles (`imgui.cpp`: se compara
contra `HoveredIdPreviousFrame`), asi que lo que se vio venia de otra pantalla — el menu, que es lo
inmediatamente anterior.

**Ningun widget del motor ni del juego repite una etiqueta LITERAL** (auditado; los dos `##log` estan en
ventanas padre distintas, y el id de un hijo se acota al padre). Los conflictos estaban todos en
etiquetas DINAMICAS, que es donde ImGui saca el id de un texto que resulta no ser unico:

    menu.cpp:54          lista de partidas: el id salia de la etiqueta entera (nombre + mapa + fecha +
                         horas). Dos partidas creadas seguidas con el nombre por defecto -> mismo mapa,
                         misma fecha al minuto, 0h00m -> MISMO ID. Es el candidato de lo que se vio.
                         Cada guardado ya tenia un `s.id` unico sin usar.   <-- LA CAUSA PROBABLE
    settings_panel:170   lista de GPUs: dos placas del mismo modelo -> mismo nombre -> mismo id.
    settings_panel:274   dispositivos de audio de entrada (SDL): los nombres SE REPITEN a menudo.
    settings_panel:299   dispositivos de salida (OpenAL): igual.
    settings_panel:414   chips de teclas: acotados por indice pero NO por accion. Las tablas de ImGui
                         no meten la FILA en la pila de ids (solo la columna, y solo en las cabeceras
                         — verificado en imgui_tables.cpp), asi que dos acciones con la misma tecla en
                         la misma posicion compartian id y pulsar un chip reasignaba el de la otra fila.

Los cinco arreglados con `PushID` por elemento (el id real donde lo hay, el indice donde no). No es
cosmetico: dos widgets con el mismo id se pisan el estado, y en la lista de partidas eso significaba
que una de las dos no se podia seleccionar.

**Sin mirar:** el arreglo no esta visto en pantalla. La partida arranca y sale limpia (0 asserts de
`Mismatching PushID/PopID`, que ImGui comprueba, y 0 errores de validacion), pero para confirmar que el
aviso desaparecio hay que tener dos partidas con el mismo nombre y pasar el raton por encima. El caso de
prueba es exactamente ese: crear dos mundos seguidos sin cambiar el nombre.

### Reportado por el autor, sin reproducir

| # | Qué | Estado |
|---|---|---|
| K | **Las texturas no se ven / no se cargan en el inspector del IDE.** ⚠️ El camino del MOTOR está verificado en aislamiento: `getMaterialTextureGL` devuelve id GL válido para rutas del proyecto (y 0 para una inexistente, que dibuja el recuadro rojo), y `renderMaterialPreview` pinta la esfera con la textura aplicada. Lo que se vio en la captura era un planeta con **0/5 slots**, o sea nada que enseñar — pero eso no descarta que falle al ASIGNAR una. **Falta el repro**: asignar una textura a un slot de un objeto normal (un cubo, no un planeta) y decir qué pasa — ¿sigue gris, sale rojo, o se ve? Cada respuesta apunta a una pieza distinta. | Sin reproducir |

### Datos ya dañados por un bug ya arreglado

| # | Qué | Estado |
|---|---|---|
| 0 | **`Survival/scenes/main.scene` perdió el bloque `surface` de sus planetas** (Earth, Moon, Jupiter) al guardarla el IDE, cuando `SceneManager::save` aún no lo escribía. Arreglar el guardado no devuelve lo borrado. El backup `scenes/backups/main_20260731_131233.scene` **sí lo tiene**: de ahí se puede recuperar copiando solo la clave `surface` de cada objeto, sin tocar el resto de ediciones. | Pendiente de decisión del autor |

### Terreno del SimplePlanet (medidos con sonda offscreen, 2026-08-01)

| # | Bug | Evidencia |
|---|---|---|
| A | ✅ **ARREGLADO** — **Las normales del vértice eran RADIALES, no del terreno**: `v.n = normalize(dir)`, o sea la normal de una esfera perfecta. Consecuencias: `slope = 1 - dot(n, up)` vale **0 en todo el planeta**, así que el material de roca (pendiente > 0.55) **no se puede seleccionar jamás**; y el relieve no existe en la iluminación — una cordillera se sombrea igual que una llanura. | Render de material: nunca aparece la capa `rock` salvo en el limbo |
| B | **El terreno SUBMARINO se clasifica como tierra**: la humedad del vértice usa `ocean = elevKm < 0` → sobre océano vale **1.0**, y con temperatura cálida gana el material húmedo. El fondo oceánico entero sale de "pradera". Normalmente lo tapa la esfera de agua, pero el material no debería existir ahí. | ~80 % del disco visible clasificado como `green` |
| 0 | ✅ **ARREGLADO** — **el planeta era 97 % océano.** Medido sobre el disco visible: solo el **3 %** está por encima del nivel del mar (la Tierra real: 29 %). Todo lo demás que se ve raro **se deriva de esto**: el fondo oceánico se clasifica con humedad 1.0 y temperatura media 4.2 °C → gana `taiga` en el 77 % de la superficie, y el planeta se lee como una bola azul-verdosa uniforme. No es un fallo de materiales ni de biomas: es la distribución de ELEVACIÓN o el nivel del mar. | `heightFn` / nivel del mar |
| C' | ✅ **ARREGLADO** — **dos niveles del mar que no coincidían**: la clasificación usa `ocean = elevKm < 0` (nivel = `radius`) y la malla de agua se dibuja en `radius - 500`. 500 m de desacuerdo entre "aquí hay mar" y "aquí se dibuja mar". | `PlanetarySystem.cpp` |
| C | **`ClimateOutput::humidity` devuelve 1.0 sobre océano** y eso entra en el mapa de biomas y en la selección de material. Es correcto como "el mar es la fuente", pero no como "aquí crece hierba": el fondo oceánico sigue clasificándose con un material de tierra, aunque ahora lo tape el agua. | mismo render |
| ~~H~~ | ✅ **ERA UNA ENTRADA OBSOLETA (2026-08-24)**: `glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE)` **sí se llama**, en `GLDevice.cpp:375`. El grep que la abrió no lo encontró porque la llamada va tras `if (glad_glClipControl)` y el símbolo lleva el prefijo de glad. Lo que sí era un riesgo real: ese `if` fallaba **en silencio** si el driver no lo expone — modo degradado indistinguible de un bug. Ahora lo dice con un error explícito. |
| I | **`tiling` se usaba INVERTIDO** (`wp = vFragPos * tiling` con un scale de 0.5 encima): con `tiling=100` daba un tile cada **2 cm**, muy por debajo del píxel, así que la textura se promediaba a gris plano. Es la razón de que el terreno se viera sin grano ni relieve por muchos PNG de 4096 que hubiera. ✅ ARREGLADO: `tiling` es metros por tile. | lectura del shader inline |
| J | **La malla del SimplePlanet tiene un vértice cada ~39 km** (`faceRes=256` sobre 6371 km). A 2,5 km de altura estás sobre UN triángulo: no hay geometría que sombrear, así que el primer plano es plano por construcción. El detalle cercano es del terreno V3 por chunks (quadtree LOD), que existe y no está cableado para esta escena. | (π/2)·R/256 = 39 090 m |
| G | **Manchas claras en el océano**, alargadas y de borde suave, en posición fija sobre el planeta. NO son el agua (siguen con `HARUKA_NOWATER=1`) y NO son la zona (el volcado del color leído del mapa sale limpio: solo los 5 colores de paleta, ice al 0.0 %). Están por tanto en el pipeline de color/iluminación posterior a la selección de material — el sospechoso es la modulación por macro-variación (`col *= 0.85 + 0.30 * macro.r`). | render 4096 con y sin agua |
| D | **Costas ANGULARES**: las fronteras de continente son las celdas Voronoi de las placas, sin ruido que las rompa. Se ve como polígonos rectos desde órbita. | render a 120° |
| E | **Moteado sobre el mar**: puntos oscuros dispersos = terreno que asoma justo en la cota del agua. Bajar el nivel del mar un 0.5 % del rango no lo quitó. | render a 0° y 120° |
| F | **El umbral de roca (`slope > 0.55`) es inalcanzable en malla planetaria**: con ~39 km entre vértices la pendiente medida no pasa de 0.026, así que el material de roca nunca gana. El valor lo escribí pensando en terreno cercano. | medido: slope 0.0004–0.026 |

⚠️ **Trampa de la sonda, y cuesta caro**: `renderSimplePlanet` hay que llamarlo con la proyección
**reversed-Z** del motor (`Camera.cpp`, `near→1`, `∞→0`), no con `glm::perspective`. El pipeline
compara con GREATER y limpia depth a 0, así que una proyección normal **invierte el test** y se
queda con lo más LEJANO. Varias medidas de esta sesión se hicieron así y hubo que repetirlas; las
manchas claras (G) sobreviven a la corrección, o sea que son reales.

⚠️ Herramientas que dejó el diagnóstico, y su lección: las tres se encontraron **midiendo**, no razonando —
una sonda que enlaza el motor, llama a `renderSimplePlanet` contra un `RenderTarget` y vuelca un PNG, más
pintar el material elegido como color plano. Tres hipótesis previas ("es el agua", "es el hielo",
"es la temperatura") salieron falsas seguidas. Existe `HARUKA_NOWATER=1` para dibujar el planeta sin
la esfera de agua, que es lo que descartó la primera.

### Juego

| # | Bug | Estado |
|---|---|---|
| 7 | **¿El personaje se desliza, o son los edificios?** Los edificios son estáticos, así que un deslizamiento relativo apunta al PERSONAJE o al origin-shift del render a gran distancia. **Cómo separarlo**: pararse quieto mirando un edificio y ver si DERIVA (→ render/precisión) o si solo pasa al andar (→ controlador). | Sin diagnosticar |
| 8 | **Cintas de mar**: si el recorte del shader (`kSeaMinDepthKm=0.006`) no basta, la raíz es la generación (mid-relief hundiendo tierra bajo el mar) → riesgo de paridad. Tocarlo **con el test delante**. | Mitigado, no resuelto |
| 10 | **Los props no casan con el suelo que se dibuja** (reportado 2026-08-25). Se anclan con `sampleHeight`, que NO aplica el **geomorph por distancia** que sí aplica el render: `nodeParentMorph` mueve la superficie hacia la altura del padre según te acercas o alejas (hasta ~0,039 m a un nivel), y el prop se queda donde se plantó. Síntoma esperado: se hunden y salen **al moverte**, no estando quieto. **Descartado por medida**: el corte de octavas NO es la causa — en el nivel 17 `terrainTriM(0)`=0,5 m y el téxel 0,596 m dan la MISMA altura (0,0000 m), y donde difieren (0,333 m en nivel 15) cae a 0,14 px porque error y distancia escalan juntos. Ver `terrain_prop_anchor_mismatch`. **Cómo separarlo**: acercarse y alejarse de un árbol; si se hunde/sale → geomorph; si está mal puesto y quieto → otra cosa. | Causa acotada, sin arreglar |
| ~~11~~ | ✅ **CERRADOS (2026-08-25)**: no era la caída a ancestro (el juego reporta `por ancestro 0`). Era la dirección del vértice en FLOAT — 0,2148 m, el **36 % del téxel**, ruido a la frecuencia de la malla. Ver la sección de la sesión. La cadena de ancestros del pool se implementó igualmente (11 → 5 niveles al girar), pero el A/B demostró que las caídas profundas eran **transitorias**, no un estado estable. | `terrain_node.vert` |
| 12 | **Desde órbita el terreno se recorta / no se muestra bien en las esquinas** (reportado 2026-08-25). ⚠️ **NO es el recorte de nodos**: medido con rayos por el cuadro a 500/1000/2000/20000 km, **0 píxeles de planeta sin nodo que los cubra**, con presupuesto infinito y con el real del juego (3072). Y desde órbita el selector solo pide 638-1031 nodos, así que tampoco satura. El cono circunscribe las esquinas por construcción (`atan(t·√(1+aspect²))`). Ver `terrain_node_orbit_coverage`. **Quedan por descartar**: (a) el POOL — nodos elegidos sin hueco al llegar a órbita, 638 nuevos a 170/frame = ~4 frames; el log lo dice en `SIN HUECO n`; (b) la PROYECCIÓN — plano lejano / reversed-Z a distancia orbital, que recortaría geometría ya dibujada. | Selector descartado; causa sin encontrar |
| 9 | **Perf de la colisión**: parche frío de frontera ~43 ms. Mitigado por el refresco async (no bloquea el frame). Optimizar solo si molesta. | Aceptable |

---

## 🔍 Verificación pendiente (el autor ejecuta; yo no)

Todo esto tiene los tests en verde y **nadie lo ha visto funcionando**. No es lo mismo.

### ⚠️ TERRENO v5 (2026-08-24) — cinco cosas arregladas y NINGUNA vista en pantalla

Todo lo de abajo está demostrado por tests y **nada por el ojo**. El síntoma que lo arrancó
("no se ve el terreno al alejarte") no se ha vuelto a comprobar en el juego.

| Qué | Cómo está demostrado | Qué falta ver |
|---|---|---|
| El pase dibuja donde debe | cobertura en pantalla contra el horizonte analítico, 5 altitudes, 2 backends, error < 1,2 pts | que el terreno lejano aparezca de verdad |
| Costura entre caras del cubo | simetría 1488/1488 cruces · arista compartida a 0,0000 m · el cosido ve el nivel del vecino | que la grieta desaparezca |
| El nodo tiene continentes | paridad GPU↔CPU 0,0007 m con el bake · contraprueba: sin bake cambia hasta 2177 m | continentes y costa en el pase v5 (⚠️ **en OpenGL NO**, ver bug 9) |
| Sombreado real | +0,86 ms/frame en Vulkan (×1,08), caso peor · el 100 % de los píxeles cambian | que el nodo y el clipmap se vean IGUAL (si divergen, costura) |
| Recorte de frustum por esquinas | el cono cubre la esquina (49,66° vs 49,7°) · 0 nodos en pantalla descartados | ⚠️ el síntoma reportado ("chunks cortados") **NO se reprodujo**. Siguiente sospechoso: `nodeBelowHorizon`, que este test no toca |

⚠️ **Sin resolver desde el 2026-08-24**: el autor dijo *"veo con los 3 igual"* sobre las vistas de
depuración. No se aclaró si las tres se ven idénticas **entre sí** —lo que significaría que
`HARUKA_TERRAIN_V5_DEBUG` nunca llegó al shader y esas observaciones no midieron nada— o si el
terreno lejano faltaba en las tres. Ahora el nivel viaja por un `flat out` en vez del UBO, así que
esa vista puede comportarse distinto.

### ⚠️ Sombreado toon unificado (2026-08-18) — cambia el aspecto de TODO lo sombreado

`lib/surface_shade.glsl` unifica el terminador (**0,30**, término medio de los cuatro que había) y el
color de sombra (**ambiente real**, no la constante fría) en `final.frag`, `prop_inst.frag`,
`construction_inst.frag`, `planet.frag` y `Survival/prop.frag`.

**Nadie lo ha visto.** Hay que mirarlo **a distintas horas**: al amanecer y al atardecer es donde se
nota, porque antes ahí la sombra no cambiaba. `Survival/prop.frag` además perdió sus dos constantes
por hemisferio; el gradiente arriba/abajo se conserva como factor de brillo (×1,0 → ×1,25).

### ⚠️ Vulkan: el uso-después-de-liberar arreglado, sin ver en el juego (2026-08-18)

`VKContext::forgetBuffer` no limpiaba `m_vbs`/`m_ib` → `Invalid VkBuffer Object` + SIGSEGV al destruir
geometría. Reproducido y arreglado en el banco de tests. **Falta jugarlo en Vulkan** con el streaming
moviéndose, que es cuando se disparaba.

### ⚠️ Peñones enterrados de la roca (2026-08-14) — el ahorro es MUCHO menor de lo que dije

`bakeRockMesh` ya no genera los peñones que caen enteros dentro del blob principal. El test
`rock_interior` lo comprueba por **rayos** (629 200 rayos desde 26 direcciones: 0 ven la diferencia)
y trae contraprueba (recortando lo visible, sí se nota).

⚠️ **Corrección de una cifra mía**: dije "62 % de los crags son interiores". **Es falso.** Medido de
verdad sobre 200 semillas: **1,4 % de triángulos** (29 820 → 29 400). La diferencia está en que el
test correcto no es contra el elipsoide sino contra el **poliedro inscrito** (lat 4 × lon 7 → radio
seguro 0,83·R): con el criterio ingenuo se recortarían un 11 % de triángulos, pero 135 rayos ven la
diferencia — o sea que asomarían por las facetas planas. El cambio es correcto y gratis, pero **no
es una optimización que se vaya a notar**; no merece más tiempo.

- [ ] Nada que mirar en pantalla: la afirmación es justo que no se ve. Si se viera, es un bug.

### ✅ RESUELTO: "con RenderDoc y el backend en Vulkan carga OpenGL" (2026-08-12)

No elegía OpenGL: **fallaba la creación de la ventana** y el motor abortaba. El mensaje era mudo
(`Failed to initialize Window system`) porque `Window::init` hacía `if (!m_window) return false;`
sin registrar `SDL_GetError()`. Con eso puesto, la causa sale en una línea:

    [SDL] ventana VULKAN no creada: Installed Vulkan doesn't implement
                                    the VK_KHR_wayland_surface extension

**RenderDoc no soporta superficies Wayland.** Al inyectar su capa, la instancia deja de anunciar
`VK_KHR_wayland_surface` y SDL no puede crear una ventana Vulkan. No es un fallo del motor.

**Solución, verificada:** lanzar con `SDL_VIDEODRIVER=x11` (XWayland, que RenderDoc sí soporta).
Comprobado con `SDL_VIDEODRIVER=x11 renderdoccmd capture -d out ./survival` → *"Backend activo:
Vulkan (solicitado, sin fallback)"*. En la GUI de RenderDoc se pone en las variables de entorno de
la configuración de lanzamiento, junto con `HARUKA_BACKEND=vulkan` para no depender del ajuste.

⚠️ Descartado por medida, para no repetirlo: **NO es el directorio de trabajo**. Se probó lanzando
desde `/tmp` con el ajuste en Vulkan y arranca Vulkan igual — el `imgui.ini` se encuentra de todas
formas, pese a que la ruta sea relativa.

### ✅ VULKAN RENDERIZA (2026-08-12). Nueve bugs, y ocho eran OpenGL asumido

Punto de partida: bajo RenderDoc no arrancaba, y arrancando por su cuenta la UI se dibujaba pero el
MUNDO 3D salía negro. Al final del día: cielo con degradado y sol, terreno TESELADO con relieve
(`quad a los pies = 4.0 m`, idéntico a OpenGL), props con material, HUD, ~5 ms de
`renderFrameContent`, 0 errores de validación.

⚠️ **EL PATRÓN, que es lo reutilizable**: ninguno era "Vulkan roto" ni el backend mal escrito. En
todos, el motor daba por buena una semántica de OpenGL que Vulkan no comparte. Cuando aparezca el
próximo síntoma raro en Vulkan, ESA es la primera pregunta: *¿qué está asumiendo de GL?*

| Síntoma | Causa | Dónde |
|---|---|---|
| Con RenderDoc "carga OpenGL" | RenderDoc no soporta superficies Wayland → la ventana Vulkan no se crea y el motor abortaba. Reintento automático en x11 (XWayland) | `Core/Window.cpp` |
| Captura en negro absoluto | 4 fallos: `image(0)` cableada · `oldLayout=UNDEFINED` (autoriza a DESCARTAR) · leía el frame EN CURSO · copia con tamaño de ventana → `DEVICE_LOST` | `VKDevice.cpp` |
| Colores intercambiados | swapchain `B8G8R8A8`, el llamador pide RGBA | `VKDevice.cpp` |
| Manchas blancas | bindings de GL son PEGAJOSOS; un descriptor set es una TABLA. Sombra de estado que se vuelca en cada set nuevo | `VKContext.cpp` |
| **Cerraba el programa** | `vkCmdDispatch` DENTRO de un render pass es ilegal (en GL es normal). Compute movido a `TerrestrialPlanet::prepare`, antes de abrir el pase | `game/planet.cpp` |
| **MUNDO NEGRO** | el `loadOp` va HORNEADO en la render pass: `clearColor=false` limpiaba a negro igual, y el motor reabre el pase varias veces por frame → cada `begin` borraba lo anterior. 4 variantes por `(clearColor, clearDepth)` | `vk_device/vk_context` |
| Frame fantasma | la variante LOAD declara `initialLayout=COLOR_ATTACHMENT`, pero esas texturas venían de ser MUESTREADAS. Transición antes de abrir el pase | `VKContext.cpp` |
| Imagen repetida ×3 | el resize tomaba el tamaño LÓGICO; el swapchain usa PÍXELES | `Application.cpp`, `Window.cpp` |
| **TERRENO EN EL CIELO** | origen del dominio de teselación: GL `lower-left`, Vulkan `upper-left` → `gl_TessCoord.y` invertido. Solo afecta a lo teselado | `VKPipeline.cpp` |
| Props grises | un sampler sin atar en GL lee negro; en Vulkan el descriptor es INDEFINIDO. Textura blanca 1x1 de relleno en todos los slots | `ApplicationRender.cpp` |

**Eje Y — se probó DOS veces y solo la segunda forma es la correcta.** La compensación estándar
(altura de viewport NEGATIVA) **no sirve aquí**: afecta a TODOS los pases, y un pase de post-proceso
dibuja un quad fullscreen muestreando una textura, así que lo espeja otra vez. Con el bloom iterando
un número configurable de veces, la PARIDAD de espejados cambiaba y el frame salía derecho o del
revés ALTERNANDO. Va en la PROYECCIÓN (`Camera.cpp`: `p[1][1] = -f`), que solo toca lo que se
proyecta y deja intactos los quads en NDC.

⚠️ **Y la trampa de método que costó una hora**: la inversión de Y se descartó al principio porque
"no cambiaba nada" — no cambiaba nada porque el mundo estaba NEGRO por el `loadOp`. **No se puede
refutar una hipótesis sobre una imagen en la que no se ve nada.**

**Herramientas nuevas** (sin ellas nada de esto era medible):
- `HARUKA_BACKEND=vulkan|opengl` — fuerza el backend sin tocar `imgui.ini`. ⚠️ Se aplica ANTES de
  crear la ventana: aplicarlo solo al device daba ventana de un backend y device de otro → SIGSEGV.
- `HARUKA_SHOT_AFTER=<segundos>[,ruta.png]` — espera, captura un frame limpio y sale.
- Banco `haruka_tests_rhi`: **+2 tests** que cazan las dos trampas de portar GL→Vulkan (herencia de
  bindings entre pipelines, y dispatch dentro de un pase). 68 OK en los dos backends.

**NO hecho / sin verificar:**
- [ ] **Paridad GL↔Vulkan píxel a píxel.** NUNCA se ha hecho. Lo único comparado es una sonda
  numérica (el quad a los pies: 4,0 m en ambos), que no dice nada del relieve, el LOD ni las normales.
- [ ] **El swapchain es 1280x720 con la ventana a 1920x1080** (escalado del compositor). Funciona,
  pero se renderiza a menos resolución de la que se presenta. Decidir si se quiere nativa.
- [ ] Lanzar `haruka_tests_rhi` desde `build/` o `build/bin/` da igual (localiza los assets solo),
  pero el binario vive en `build/` y los assets en `build/bin/` — conviene unificarlo.

### ⚠️ Clima 3D (2026-08-11) — la nube ya es un volumen; falta que el ojo lo note

`cloudCover`/`precip` eran campos de SUPERFICIE: respondían "¿hay nube sobre este punto?", que basta
a ras de suelo y deja de bastar en cuanto despegas. Ahora `WeatherSample` lleva `cloudTopM` además
de `cloudBaseM`, y `WeatherSystem::cloudDensityAt(w, altM)` responde "¿estoy DENTRO?".

**Medido** (banco `weather_3d`, +17 checks): grosor medio **433 m sin lluvia · 3853 m descargando
(8,9×)**, techo de tormenta hasta **6336 m**; densidad 0 exacta bajo la base y sobre el techo en
3600/3600 muestras, con contraprueba (el modelo 2D da nube a cualquier altitud, incluida la órbita);
43200 combinaciones sin base ≥ techo.

Ya conectado: `sky.frag` tenía la cima del cúmulo **cableada a `base + 1700 m`** — el mismo
desarrollo vertical con buen tiempo que con tormenta. Ahora la trae el clima por `u_planet.w`.

**El cúmulo ya NO se pinta en el cielo.** Estaba en `sky.frag`, que es un pase de FONDO (sin
profundidad, antes que la escena): un telón que cualquier objeto tapaba y, sobre todo, **sin
interior** — atravesar una nube era imposible por construcción, y la única alternativa habría sido
fingirlo con un efecto de pantalla. Ahora lo dibuja `cloud_vol.frag` DESPUÉS de la escena, con la
profundidad a mano, marchando el rayo por la losa: estar dentro deja de ser un caso especial. El
cirro (8 km) y el altocúmulo (4 km) siguen de fondo — nunca se cruzan.

### ✅ "NO SON VOLUMÉTRICAS, SON UNA LÁMINA Y NO HAY CASI NUBES" (2026-08-14) — tres causas, medidas

Reportado en pantalla por el autor. **No era un bug de código**: el pase se ejecutaba y hacía lo que
decía. Eran tres cifras, cada una razonable por su cuenta, que se contradecían entre sí. Las tres se
midieron con sondas ANTES de tocar nada.

| # | Causa | Medida |
|---|---|---|
| 1 | **El campo era 2D extruido.** `harukaCloudField(uv)` no dependía de la altura, así que toda nube era un PRISMA: la misma silueta de la base al techo. Ningún raymarch arregla eso. | rasgo horizontal 2857 m contra 440-980 m de espesor = **6,5:1 a 2,9:1** |
| 2 | **La iluminación era CONSTANTE.** Sombreaba con `dot(normalize(p), sol)`, pero `p` va referido al CENTRO DEL PLANETA: sobre una nube de 3 km ese vector gira 4,7e-4 rad. Un volumen con un único valor de luz se ve igual que una calcomanía. | 3000/6,37e6 = **4,7e-4 rad de variación en toda la nube** |
| 3 | **La densidad era un número diminuto.** `max(campo − umbral, 0)` vale 0,054-0,21 sobre el campo real, y el umbral la encogía más cuanto menos cubierto el cielo. | cobertura **mediana del planeta 0,111**; opacidad resultante en el cénit **0,016**. El 60 % del planeta por debajo de 0,20 |

**Arreglo**, en tres piezas que se corresponden una a una:

1. `harukaCloudDensity` remapea la altura al **techo LOCAL** de cada nube (fuerza baja → jirón pegado
   a la base; fuerza alta → llena la losa) y erosiona el borde con **ruido 3D** de 2 octavas. Las
   panzas quedan todas a la misma altura y las cimas no — que es como se ve un cielo de cúmulos.
   Además la escala del campo pasa de 0,00035 a **0,0007** (1430 m de ancho) y el cuerpo de la losa
   de `260+900·cover` a `500+1400·cover`: relación ancho/alto **2,31:1 en el peor caso** (era 8,51:1).
2. La luz sale del **camino óptico analítico hacia el Sol** (distancia al techo local / elevación
   solar), que no cuesta ni una muestra extra del campo y **varía en horizontal** porque el techo
   local varía. Topado al ancho de la nube: con el Sol rasante la luz sale por el costado, y sin el
   tope el amanecer y el atardecer apagaban el cielo entero.
3. `harukaCloudStrength` **normaliza la fuerza a [0,1]**, así que el núcleo vale 1 y `kCloudExtinction`
   vuelve a ser un coeficiente por metro (0,014 → **0,008**). Medido con la fórmula nueva y la
   cobertura mediana: opacidad **0,974** contra 0,173 de la cota superior de la vieja.

Banco nuevo `cloud_shape`, con contraprueba en las tres: relación ancho/alto, visibilidad con la
cobertura real del planeta, y que el shader siga teniendo campo 3D + remapeo + normalización (esto
último leyendo el fichero, que es lo único que un test de CPU puede auditar del lado GLSL).
**25849 OK · 0 fallos.** GLSL validado con `glslangValidator` en Vulkan y en GL.

### ⚠️ SEGUÍA PLANA: era el MUESTREO, no el campo (2026-08-14, mismo día)

Con lo de arriba puesto, el autor reportó *"aún teniendo la nube pequeña no tiene altura"*. Al medir
la nube **que se dibuja** (columnas verticales sobre una rejilla de 6×6 km, densidad útil > 0,08) el
campo salió **0,82:1 — más alta que ancha**. O sea que la geometría estaba bien y el aplanamiento
venía de otro sitio.

⚠️ **El apartado 1 del test medía la LOSA, no la nube.** Pasó en verde con el muestreo roto. Es el
mismo error de método que con los peñones de la roca: **el test tiene que ir contra lo que se DIBUJA,
no contra la superficie ideal.**

**La causa: 24 pasos repartidos POR IGUAL.** Funciona mirando hacia arriba y se desmorona mirando al
horizonte — que es justo donde se ven las nubes de perfil y donde está casi toda el área de cielo.
Medido sobre la losa real (1303-1887 m) contra una nube de 332 m:

    cenit      0,6 km de recorrido ->  24 m de paso -> 13,6 muestras por nube
    70 grados  1,7 km              ->  71 m        ->  4,7
    85 grados  6,5 km              -> 271 m        ->  1,2
    88 grados 14,1 km              -> 587 m        ->  0,6   <- MENOS DE UNA

Con menos de una muestra por nube no queda relieve que promediar: sale un manchón uniforme. Y mi
cambio de escala lo **empeoró**, porque hizo las nubes la mitad de grandes.

**Arreglo: paso que CRECE con la distancia** (50 m al entrar, ×1,32 por paso). Fino donde la nube
ocupa muchos píxeles, grueso donde ya es subpíxel, con los MISMOS 24 pasos y por tanto **el mismo
coste**. 28,6 muestras por nube contra 0,38 del paso uniforme. El alcance de los 24 pasos (122 km)
tiene que superar el tramo rasante extremo (91 km) o las nubes del último trecho hacia el horizonte
se quedan sin marchar — con ×1,28 no llegaba, y el test lo cazó.

**25854 OK · 0 fallos.** El test nuevo incluye la contraprueba de que el paso uniforme se saltaba
nubes enteras.

### ⚠️ Y AUN ASÍ NO HABÍA NUBES: el planeta estaba DESPEJADO (2026-08-14)

Hipótesis del autor: *"seguramente sean sistemas diferentes"*. **La arquitectura sí son dos sistemas**
—`sky.frag` pinta cirro (8 km) y altocúmulo (4 km) como fondo, planos a propósito, con su propio
`cloudField`; `cloud_vol.frag` pinta solo el cúmulo— pero **no era eso lo que escondía las nubes**.

Medido: con la cobertura que tenía el mundo, **NINGUNO de los dos dibujaba nada**. El umbral del
cúmulo volumétrico quedaba en 0,54 y el del cirro de fondo en **0,683**, contra un campo cuyo
**máximo absoluto es 0,836** y cuyo p95 es 0,595. Cielo vacío por aritmética, en los dos sistemas.

**La raíz estaba en `cloudCoverAt`.** El fondo de nube era `0.12·H` y los frentes cubren poca esfera,
así que fuera de ellos todo caía a ese suelo: **0,078**. Mediana del planeta **0,111**, con el 60 %
por debajo de 0,20. La Tierra real ronda 0,67 de media. Cualquier ajuste del render se estaba
probando sobre un planeta sin nubes.

Fondo → `0.06 + 0.30·H` y frentes reforzados a `×(0.70 + 1.00·H)`. El fondo se deja BAJO a propósito:
es constante para una humedad dada, o sea un suelo plano, y subirlo daba cielo permanentemente
cubierto. La variación tiene que venir de los frentes, que sí se mueven.

| a humedad 0,65 | antes | ahora |
|---|---|---|
| mediana de cobertura | 0,111 | **0,302** |
| espesor mediano de nube | 359 m | **922 m** |
| cubierto (>0,85) | 4,6 % | 18,9 % |
| **lloviendo** | 11,0 % | **21,3 %** |

⚠️ **La lluvia casi se dobla y es INEVITABLE**: `precip` sale de la cobertura y no tiene otra fuente,
así que un cielo más nublado llueve más. Se compensó lo que se pudo subiendo `kPrecipCover` de 0,62
a 0,78 (sin eso habría sido 27,9 %); más arriba, la lluvia pasaría de nada a todo en una franja
estrechísima. **Si el 21 % te molesta, el mando es el término `0.30 + 0.70·H` de `sampleAt`, que
gradúa la INTENSIDAD, no este umbral.** Es una decisión de balance, no técnica.

Efecto secundario medido: con más cobertura la losa engorda, así que la relación ancho/alto de la
nube mejora sola a **1,63:1 en el peor caso** (era 2,31:1) y la opacidad del núcleo a 0,994.

**Capturado**: con el arreglo, la cobertura en el punto de aparición pasa de 0,06 a 0,21 y en la
captura **se ven nubes donde antes no había nada**.

⚠️ **LA FORMA SIGUE SIN JUZGARSE.** Las dos capturas salieron **de noche**, y de noche el término de
luz está en su suelo ambiental (0,18), que es justo lo que da el relieve. Hace falta una captura
**de día**: `weather 20` para acelerar los frentes, y mirar al HORIZONTE (de perfil), no al cénit —
desde abajo se ve la panza, que es plana por física.

⚠️ El coste no está medido — ver la lista de abajo.

⚠️ **NADA DE ESTE PASE SE HA EJECUTADO.** Compila y la suite está verde, pero la suite no dibuja un
píxel. Un raymarch recién escrito puede salir negro, invisible o costar el frame entero.

- [ ] **QUE SE VEA ALGO.** Primero de todo: que haya nubes. Si el cielo sale sin cúmulos, el pase no
  está pintando (mirar el log: `[Clouds] pase volumetrico: ok|FALLO`). Apagable con
  `m_volumetricClouds = false` → vuelve al cúmulo plano de antes, que es el estado conocido bueno.
- [ ] **QUE TENGAN FORMA DE NUBE**, que es lo que motivó el cambio: cimas abombadas y a alturas
  distintas, panzas todas a la misma cota, borde con grumos. Si siguen leyéndose como una sábana
  plana, el sospechoso ya no es la geometría (medida en 2,31:1) sino el ruido 3D: subir
  `HARUKA_CLOUD_ERODE` en `lib/cloud_volume.glsl`.
- [ ] **CUÁNTAS.** Con cobertura mediana (0,111) el cálculo da ~16 % del cielo con nube. Si sale
  mucho más cerrado o mucho más vacío que eso, el que está mal es el umbral `lo`, no la densidad.
- [ ] **⚠️ EL COSTE, que ha SUBIDO y no está medido.** El ruido 3D añade 16 hashes por paso donde hay
  nube (antes: 80 del campo 2D), o sea hasta **+20 % en el peor caso**, sobre un pase que nunca se
  midió. `scene.clouds.volumetric` en `HARUKA_PROFILE_DUMP`. `kCloudSteps` (24) es el primer número
  a bajar; el jitter nuevo hace que bajarlo cueste menos calidad que antes.
- [ ] **EL AMANECER Y EL ATARDECER**, que es donde el término de luz nuevo puede fallar: el borde de
  arriba tiene que encenderse y la panza quedarse oscura. Si sale todo gris plano, el tope al ancho
  de la nube se está quedando corto.
- [ ] **CUÁNTO CUESTA.** `scene.clouds.volumetric` en el profiler. Es un raymarch a pantalla
  completa con `kCloudSteps = 24`: es EL número a bajar, y si no basta, el pase va a media
  resolución. Sin medirlo no sé si es 0,5 ms o 15.
- [ ] **La oclusión contra la escena**: que una montaña delante tape la nube de detrás, y que la
  nube no se pinte encima de los props cercanos. Es lo que el pase de fondo no podía hacer.
- [ ] **ATRAVESARLA**, que es el requisito que pidió el autor: entrar en un cúmulo y perder
  visibilidad de forma continua, sin salto al cruzar la base.
- [ ] ⚠️ **MIRAR DESDE ARRIBA.** La parte más floja del shader: el tramo de marcha con la cámara
  POR ENCIMA de la capa invierte el orden de entrada/salida, y ese caso está derivado a mano y sin
  comprobar. Si desde un avión las nubes desaparecen o se ven del revés, es ahí.
- [ ] **La lluvia debería ocupar el volumen base→suelo**, no caer desde una cota fija. El pase de
  gotas usa `cloudBaseM` como techo; con la losa real, dentro de la nube no debería haber gotas
  distinguibles y por debajo sí.
- [ ] El look cambia: el cúmulo plano estaba estilizado a propósito (*"borde duro = el look de
  anime"*). Un volumen con autosombra no es lo mismo. Si no gusta, se decide a propósito.

✅ **Ya atado**: el perfil vertical estaba duplicado a mano entre C++ y GLSL. Ahora `kProfileRise`/
`kProfileFall` viven en `WeatherSystem.h` y el test `weather_3d` **lee
`lib/cloud_volume.glsl` y compara los números** (con contraprueba de que el lector distingue un
valor distinto). Si divergen, el test cae.

### ⚠️ Props: colisión y talado por partes (2026-08-11) — nada de esto se ha visto en pantalla

Los árboles del scatter global **no colisionaban ni se podían talar** desde que `gameOnInit` apagó
el `ResourceSystem` del juego (`setGenerationEnabled(false)`): ese sistema era el único que llenaba
`m_propsQuery`, y con él se fueron `registerPropColliders()` y `harvestAt()`. Ahora el collider sale
del **esqueleto** del árbol (`treeSkeleton` en `TreeMesh.h` → `PropCollider.h`): tronco y cada rama
por separado, con `partId` propio.

**Lo que SÍ está medido** (no hace falta volver a mirarlo):

- El refactor del esqueleto no movió un vértice: 12/12 huellas idénticas entre binarios de las dos
  versiones del fuente, con contraprueba (mover un radio 0,04 % cambia las 12).
- `prop_collider`: `64/64 puntos libres bajo la copa por partes · 64/64 bloqueados por la caja
  envolvente` (contraprueba) y `634 triángulos · 0 con vértices de dos partes`.

**Lo que hay que ver ejecutando:**

- [ ] **Chocas con el tronco y pasas bajo las ramas.** Es la propiedad que motivó hacerlo por partes.
- [ ] **El número de la sonda `PropCollider`** al arrancar: `N props en 96 m -> M cajas (X ms)`.
  ⚠️ Importa de verdad: cada `addPropOBB` sube `m_staticsVersion` y Jolt **destruye y recrea TODOS**
  los cuerpos estáticos. Si M se dispara, bajar `kColliderRadiusM`. El radio no puede bajar de la
  deriva entre refrescos del scatter (30 m, `refreshM`) o llegas a un árbol antes que su collider.
- [ ] **Talar el tronco** tumba el árbol y da madera; **golpear una rama** la arranca dejando el
  árbol en pie, y una rama ≥ 1,2 m da palos (`stick`).
- [ ] **La rama arrancada deja de colisionar Y deja de proyectar sombra** (el pase de profundidad
  lleva la misma regla; si faltara, la sombra delataría la rama que ya no está).
- [ ] **El árbol talado sigue talado al volver** tras alejarse > 1 km (es lo que prueba que el estado
  vive en `m_propState` y no en el registro de instancias, que el scatter regenera).
- [ ] **Guardar y cargar** conserva talados y ramas (`scatterProps` en el save).

**Huecos CONOCIDOS, decididos, no olvidados** (si molestan en pantalla, aquí está el porqué):

- [ ] **No hay rebrote**: lo talado se queda talado para siempre. Nada decrementa `regrow`. El
  sistema viejo tenía respawn 90 s / grow 60 s y ese camino no se ha reconectado.
- [ ] **El árbol no cae: desaparece.** `state=Destroyed` hace que el render lo salte — sin animación
  de caída, sin tocón, sin tronco en el suelo.
- [ ] **La copa cuelga del TRONCO** (`partId` 0), no de las ramas: arrancar una rama no se lleva
  follaje. Es lo simple y honesto; repartir blobs por rama es trabajo aparte.
- [ ] **Softbody de ramas**: fuera de alcance, pero el esqueleto YA es el rig que necesitaría (cadena
  de segmentos con radio en cada extremo). No hay que rehacer nada para añadirlo.
- [ ] **Roca y casa colisionan con UNA caja**, no por partes: su bake no tiene esqueleto.

### IDE

- [ ] **Viewport tras el fix del render target**: la escena (cielo + primitivas/objetos) debe pintarse
  DENTRO del `ImGui::Image` del viewport, no en el backbuffer.
- [ ] **Materiales por objeto**: asignar una textura a un slot del inspector (o hornear un grafo con
  Bake Textures) y ver que el objeto la lleva puesta en el viewport. Sobre una primitiva las UV son
  por proyección de caja → hay costura en las aristas; eso es esperado, no un bug.
- [ ] **Panel Objects + Inspector con una escena real** (capas, tarjetas, menú contextual).
- [ ] **`libHarukaEngine.so` + editor compilan** en la máquina del autor; crear proyecto nuevo →
  compile → Play Mode round-trip; smoke test (escena, primitivas, gizmo, materiales, shutdown).

### Juego — clima (lo más nuevo, lo que más pide ojos)

Mandos: `weather [escala]` acelera los frentes · `rain <0-1|auto>` fuerza la lluvia.

- [ ] **Que la lluvia caiga de las nubes y SOLO ahí**: con `weather 20` pasa una tormenta en minutos.
  Mirar que el cielo esté cubierto CUANDO llueve, y que bajo un tejado/árbol no caiga nada.
- [ ] **Densidad y tamaño de gota a tu resolución**: el ancho mínimo es ~1.4 px por cálculo. Si se ve
  como rayas gordas o como niebla de puntos, tocar `kMaxDrops`/`kBoxM`.
- [ ] **Suelo mojado**: silueta SECA bajo lo que tenga collider, charcos en las vaguadas, salpicaduras
  solo mientras cae, y que al escampar tarde ~4 min en secarse sin quedarse pegajoso.
- [ ] **Nieve**: que cuaje donde ve el cielo, que las huellas se lean por su SOMBRA (no como manchas)
  y que el frenazo al andar (62 %) sea interesante y no molesto. Ídem arena en el desierto.

### Juego — casting, construcción y mundo

- [ ] **Que el sufijo cambie lo que VES**: muro que se lea como muro, meteorito que caiga donde
  apuntas, tornado que arrastre, parpadeo que no te meta en el suelo. `spell <incantacion>` da los números.
- [ ] **Escribir la incantación**: que la glosa en vivo se entienda y que Intro → apuntar → clic no
  estorbe al moverse.
- [ ] **Que los archivos manden a la vista**: `building karsk 1 temple` y `city bram 7 0 capital` —
  templo monumental, almacén SIN ventanas, capital con avenidas más anchas. Tocar un `.json` de
  `empires/` y ver el cambio SIN recompilar.
- [ ] **Panel de mundo** (F3 o `world`): que el árbol servidor → zona → grupos se lea y que un
  edificio salga como padre con su (nº de piezas).
- [ ] **Instancing de piezas de construcción**: implementado, NO verificable headless. Riesgos
  concretos: offset de posición (origin-shift), luz distinta, o el fantasma de preview instanciándose.
- [ ] **El suelo**: que ya no se caiga ni flote al girar, props asentados, `mem` sano, sin cintas de
  mar, terreno cálido (no gris lavado).

---

## 💭 Ideas y decisiones abiertas

Sin versión asignada porque **falta decidir**, no porque falte tiempo.

- **CAPAS DE DEPURACIÓN SUPERPUESTAS sobre el mundo.** Poder ver, por separado y encima del
  terreno, la **temperatura**, la **humedad** y cada capa que decide algo — zonas, biomas, y las que
  vengan (zona de un tipo de árbol, densidad de recursos, rutas). Y **superponerlas** para ver cómo
  se distribuyen y cómo se afectan entre sí.
  *Por qué merece la pena, y no es un capricho de debug*: buena parte de los fallos de esta sesión
  —el clima de juguete que hacía inalcanzable el bosque, el 97 % de océano, el material equivocado
  en el fondo marino— se encontraron **pintando el dato como color plano** con una sonda offscreen y
  mirándolo. Con esa vista dentro del IDE, cada uno de ellos habría sido evidente en segundos en vez
  de en horas. Es la herramienta que convierte "no se ve bien" en "aquí está el problema".
  Nota de implementación: el motor ya sabe pintar el dato (lo hice tres veces a mano); lo que falta
  es un modo de render seleccionable y un selector de capa en el viewport, no un sistema nuevo.

- **CLIMA DINÁMICO "realista" por distancia al Sol.** Que la temperatura salga de la irradiancia
  recibida —distancia al astro, inclinación del eje, hora local— en vez del perfil por latitud
  cableado que hay hoy (`27 − 0.006·lat²`). Con eso, un planeta más lejano es frío **porque está
  lejos**, no porque alguien lo escriba, y las estaciones y el día/noche salen del mismo cálculo.
  ⚠️ Ojo con dónde vive: el clima ya es una **función pura de (semilla, tiempo, dirección)** para que
  cliente y servidor vean la misma tormenta compartiendo solo el reloj. Meter la órbita dentro
  mantiene esa propiedad (la órbita también es analítica), pero cualquier estado acumulado la rompe.

- **¿World UI editor, o basta el editor de objetos?** Si el editor de objetos exporta y edita
  cualquier `SceneObject`, puede que una UI de mundo sea el mismo editor con otro filtro. Decidir
  antes de escribir panel nuevo.
- **¿Se enciende el MESO?** Ya no está bloqueado: no mueve el suelo (`giro` en frío 0.000 m) y no
  rompe el 1 cm. La decisión es solo si su detalle compensa su coste. Criterio escrito en
  `mesoEnabled()`: `HARUKA_MESO=1 HARUKA_DISKCACHE=0 ./haruka_tests giro` ≤ 0.01 m.
- **¿`minLOD` a 3?** Hoy 2 (96 chunks). Subir a 3 son 384 chunks: solo si desde ÓRBITA se ve basto.
- **Outliers de paridad** (max 37.5 m, 3/4096): están en las RAMAS posteriores a la suma (recorte de
  costa `landMask>0.5` y lagos), no en los términos. Es lo más visible que queda del terreno.
- **Cuevas** e **islas flotantes**: aparcadas hasta que la superficie sea creíble — prerrequisito ya
  cumplido, así que la pausa es ahora una decisión, no un bloqueo.
- **Namespaces**: clases a sub-namespaces por carpeta, file-by-file. Cosmético.
- **Cinematics** (editor ImGui): material de vídeo para portfolio.
- **`bolsillo`** (utilidad de almacenaje) necesita inventario espacial; hoy avisa en vez de fingir.
- **Forma ESCRITA del idioma**: runas y grimorios como objetos del mundo.

---

## ✅ LA VOLUTA SALE (2026-09-07) — y lo que la desbloqueó fue CONCENTRAR, no apretar

Historia completa porque las dos hipótesis intermedias eran falsas y las dos llegaron a escribirse aquí:

1. ❌ *"el adelanto de cresta vive en `sin φ = 0` y no puede mover el jacobiano"*. **FALSO**: el
   desplazamiento es `H·cos φ·(1+g·cos φ)` y su derivada `−H·sin φ·(1+2g·cos φ)` — entra por el producto.
2. ✅ Había un **error de derivada** real: se acumulaba `(1+g·cos φ)` en vez de `(1+2g·cos φ)`, o sea
   la mitad del efecto del adelanto, en la magnitud que decide si la ola rompe. Arreglado en los dos
   gemelos (alimenta también la NORMAL) y verificado contra la derivada numérica de
   `oceanDisplacement` — el gemelo del desplazamiento completo, que tampoco existía y es lo que
   permite que la fórmula deje de ser su propio juez: `peor |analítico − divergencia| = 0,0004`.
3. ❌ *"la voluta se descarta: haría falta ×8 de escarpado, y `OCEAN_MIN_QUAD_M = 4 m` no la
   representa"*. **Las dos partes eran falsas.** El techo de 4 m era del **clipmap borrado**; el
   `quadM` sale ahora del nodo del quadtree. Y el ×8 salía de intentar que UN tren plegase contra los
   otros siete.

**La causa real, medida con los autovalores del mapa horizontal** (playa 1:20, peor punto):

```
              lambda1  lambda2    det
 12,0 m        0,673    0,746    0,502
  8,0 m        0,286    0,552    0,158
  5,0 m        0,192    0,722    0,138
```

El escarpado por divergencia ya pasaba de 1 (`max(1−jac) = 1,162` a 8 m): compresión sobraba. Pero se
**repartía entre las dos direcciones**, y un determinante no se anula así — hace falta que UN autovalor
cruce el cero. La refracción alinea los trenes sólo en parte (un tren oblicuo de 70° entra a 38° con
5 m de fondo, no a 0°).

**`oceanBreakerGain` / `harukaBreakerGain`**: refuerza el semieje horizontal del **tren 0 refractado** —
crestas paralelas a la orilla, como se organiza un surf real — en vez de repartir más entre los ocho.
Gateado por el índice de rompiente arrancando en el **0,78 clásico** (no en el 0,60 del adelanto:
peraltarse es una cosa y volcar es otra). Resultado:

```
                max(1-jac)   min(det)   horiz max
OCEANO 12 m       0,580       0,502      3,028 m   <- sin tocar, el refuerzo no llega
OCEANO  5 m       1,458      -0,121      9,787 m   <- PLIEGA  (lambda = -0,127 y 0,948)
OCEANO  3 m       1,355      -0,086      7,564 m   <- PLIEGA
CHARCA 0,30 m     0,403       0,601      0,879 m   <- IDENTICA a antes de todo esto
```

⚠️ **Y sin refracción NO pliega** (det +0,064 contra −0,055 con ella). Las dos mitades juntas son lo
que demuestra que el mecanismo es la CONCENTRACIÓN y no simplemente más compresión; las dos están
fijadas como CHECK.

⚠️ **La regresión de 2026-08-29 no puede volver, y está medida como guarda en `ocean_break_fold`**: el
índice de rompiente no llega a 0,78 en una charca, y el refuerzo es una FRACCIÓN de `oceanHorizAmp`,
que ya escala con la amplitud. Charca de 30 cm con fetch de 100 m: horizontal máx **0,879 m** sobre
celdas de 4,4 m, determinante **+0,609**.

⚠️ **A 1,2 m de fondo NO pliega, y es correcto**: ahí el límite de rompiente ya ha aplastado la
amplitud (`Σamp ≤ 0,55·d`). La voluta vive en la BARRA, no en la orilla — donde rompe una ola de verdad.

⚠️ **EL COSTE, sin verificar en pantalla**: el desplazamiento horizontal pasa de 5,66 a **9,79 m** a 5 m
de fondo (~15 % de la longitud de onda local, geométricamente plausible para una cresta que se lanza).
Nadie ha mirado si la malla del agua lo lleva sin estirones visibles.

## ✅ HECHO — la espuma llega a la FÍSICA, y refracción en la velocidad (2026-09-07)

- **`oceanFoam` no la consultaba nadie**: la rompiente sólo existía para la cámara. Cadena
  `sampleWaterFoam` → `IWorldProvider::waterFoamAt` (default 0, inerte para el DGS y los tests) →
  flotación. El agua blanca está aireada: **−25 % de empuje** (flota 1,24 m más bajo) y **arrastre
  ×3** (a 0,36 s dentro del agua va a ×1,46). Con espuma 0 el resultado es **bit a bit** el de antes.
- **`oceanWaveVelocity` aceptaba `upSlope` y no lo usaba nunca**: la altura refractaba al perder fondo
  y la velocidad no, así que en una playa el agua empujaba en la dirección del mar abierto. El llamante
  real sí la pasaba. No se veía porque **todo el test usaba las sobrecargas SIN pendiente**, donde
  `oceanRefract` devuelve `d0` exacto. Con pendiente: error 3,206e-04 m/s · la versión con el bug
  0,057 m/s = **179× peor**.

## ✅ HECHO — BORREGUILLOS de viento + agua blanca de rompiente (2026-09-07)

El océano salía liso y oscuro hasta la costa. Ahora son dos términos separados **con su propio
oráculo**, y llegar ahí costó tres intentos fallidos que quedan aquí porque cada uno enseña algo:

1. ❌ **`1−jac` con umbral absoluto.** Calibra en mar abierto (1,47 % contra el 1,562 % de Monahan) y
   **blanquea la costa**: espuma media 0,283 a 8 m. `1−jac` es la DIVERGENCIA del mapa horizontal y
   lleva dentro el `1/tanh(k·d)` de la elipse orbital, que en el bajío ensancha la órbita sin que la
   ola se incline más. **La divergencia no es el escarpado.** ⚠️ Éste es el bug que se vio en pantalla.
2. ❌ **Normalizado por su σ.** Arregla la costa y **mata la dependencia del viento**.
3. ❌ **La pendiente `|∇η|` con umbral absoluto.** Bien en profundo, pero la cola de una gaussiana es
   exponencial: **×18,7 de cobertura con ×1,27 de viento**.
4. ✅ **La pendiente con el umbral DERIVADO de la cobertura empírica**: se conoce la cobertura que toca
   (Monahan) y la escala de la distribución (σ), así que sale de invertir la cola. Monahan **por
   construcción a cualquier viento**.

⚠️ Y hacía falta porque el mar de PM de este motor escala amplitud y λ **las dos con `U²`**, así que su
escarpado es invariante con el viento y ningún criterio de pendiente podía dar `U^3,41` por sí solo.

La blancura que crece hacia la costa la trae `shoreFoam`, que ahora mira el **índice de rompiente** y no
metros de profundidad. Sin eso el perfil salía INVERTIDO (33 % a 8 m y 0 % a 1,5 m): el límite de
rompiente aplasta la amplitud justo donde la ola revienta, así que la pendiente cae — y un criterio de
pendiente no ve espuma donde la ola YA se rompió.

```
cobertura:  400 m 1,364 % · 60 m 1,362 % · 20 m 1,465 % · 8 m 1,873 % · 3 m 100 %   (Monahan 1,562 %)
viento 11,44 -> 15,05 m/s (mar de PM entero): 1,364 % -> 4,750 %   (Monahan 3,982 %)
```

⚠️ **Mi contraprueba de viento no era un cambio de viento**: multiplicaba amplitudes dejando λ quietas,
o sea un mar más ESCARPADO. Ahora usa `oceanStateFromWind`, que ya existía.

⚠️ **NaN cazado por el test del `fade = 0`**: sin ola σ = 0 y `smoothstep(0,0,·)` divide por cero. Un
NaN en la espuma no se ve como espuma rara, se lleva el píxel. Suelo de 1e-6 en los dos gemelos.

⚠️ **La lección**: el banco tenía paridad, límites analíticos y contrapruebas, y aun así el criterio
medía la magnitud EQUIVOCADA. Ningún test podía cazar eso — hizo falta mirar la pantalla.

## 🟡 `smoothstep` CON BORDES INVERTIDOS EN GLSL ES UB POR ESPECIFICACIÓN (2026-09-07)

La espuma usa `smoothstep(0.55, 0.05, jac)` y `smoothstep(1.6, 0.7, ...)`: `edge0 > edge1`, que el
spec de GLSL declara **comportamiento indefinido**. Todas las implementaciones reales lo calculan
como `t = clamp((x−e0)/(e1−e0), 0, 1)` —lo mismo que `glm::smoothstep`— y el careo CPU↔GPU pasa hoy
en los dos backends, pero es una apuesta sobre el driver y no una garantía del lenguaje. Si algún día
un backend nuevo da espuma rara, mirar aquí primero.

## 🤔 Sin decidir (2026-08-24) — el mar, medido y esperando criterio

| Qué | El número | La pregunta |
|---|---|---|
| **Escala de marea ×15** | `OceanWave.h:167` multiplica el término P₂ por 15 → **5,6 m** de carrera de marea | La marea real de la Tierra en mar abierto son ~0,5 m; 5,6 m es la de un estuario. ¿Se queda por jugabilidad o baja a lo físico? |
| **`buoyRatio = 1.1` a fuego** | `PhysicsEngine.cpp:1422` — razón densidad agua/objeto, la MISMA para todo | Un tronco y una piedra flotan igual. ¿Va por material, por cuerpo, o se queda? |

## 🤔 Sin decidir (2026-08-18) — medido, esperando criterio

**El maestro de biomas se hornea a 25× lo que se sube.** `upload 18750x9375 -> 3750x1875`: se evalúan
25 píxeles por cada uno que llega a la GPU. Son **14,6 s de los 21 s** del arranque en frío.
Hornearlo a la resolución de subida lo dejaría en <1 s (arranque ~6 s), a cambio de perder el maestro
que el streaming futuro querría y de re-hornear al subir la calidad de terreno.

**393 líneas de solver a mano** (`integrateForces`, `broadPhaseAABB`, `detectCollisions`,
`resolveCollisions`, `resolveStaticCollisions`) = el **19 % de `PhysicsEngine.cpp`**, alcanzables
solo con `HARUKA_JOLT=0`. No es código muerto por accidente, pero obliga a hacer cada cambio dos veces
o se pudre en silencio — y Jolt cuesta 0,02 ms/frame.

**Escalones en las costuras de la colisión lejana**, medidos y publicados en cada rebuild:
`0.5 km:0.51 m · 2.0 km:2.38 m · 8.2 km:9.07 m · 131.1 km:113.63 m`. El arreglo acordado (sin
implementar) es **costura bloqueada**: sustituir la altura de los nodos del borde exterior del anillo
fino por la interpolación lineal de sus dos vecinos gruesos — el valor que `terrainRingSeamStep` ya
calcula para MEDIR el error. Toca solo el perímetro y la sonda existente lo verifica (pasaría a
`0.00 m`). ⚠️ Baja la fidelidad para ganar continuidad. Alternativa de fondo: los anillos lejanos
sobran el día que haya raycast contra la función de altura.

**Un test que vigile los `.spv`.** Un fallo de compilación a SPIR-V es invisible: el motor cae al GLSL
del driver, se ve igual y los tests pasan. Comparar `assets/shaders/**` contra los `.spv` del build
sería barato y taparía un agujero real.

**Tres duplicados exactos de shader sin fusionar** (cosmético, 6 ficheros → 3):
`planet/clipmap.vert` = `planet/ocean.vert` · `equirect_to_cubemap.vert` =
`irradiance_convolution.vert` = `prefilter_env.vert` · `screenquad.vert` = `brdf_lut.vert`.


## ⚠️ ABIERTO: LA ESCALERA DEL HORIZONTE (19-09, reportado con capturas)

**Síntoma**, en palabras de Andoni y con dos capturas (una en zoom): la silueta del terreno contra el
cielo sale como una **escalera de rectángulos planos** del ancho de un nodo; la capa de nube se
**recorta con líneas rectas** paralelas al horizonte y por eso parece acabarse más cerca de lo que
está; y por debajo de cierta altura aparece «un fantasma de una nube, un manchurrón como si estuviera
lejos». Sigue ahí después de todo lo de abajo.

**Lo DESCARTADO, con medida** (no repetir):
- El recorte contra la profundidad de escena. Sonda `HARUKA_CLOUD_MODES=263` en la partida: **azul
  puro en todo el cielo**, o sea que ahí no hay escena contra la que recortar.
- El tope de la marcha a 4·L de perspectiva aérea: perfil de óptica por elevación **con la base de la
  partida** (2 470 m), sin escalón — el mayor salto entre filas vecinas es 0,67 y es ruido dentro de
  la pared (test `6-C` del banco).
- Los segmentos de cobertura correlada (ya sustituidos por la forma continua `harukaCorrT`).
- La malla base del planeta: con el pase v5 no se dibuja.
- Saturación del presupuesto de nodos: con el cono de visión la demanda es **447 → 966** nodos contra
  **3 072** de presupuesto (el «6 215» de una nota anterior era sin cono, y era mío: corregido).
- El grosor de la malla lejana: el quad dibujado mide **~5,2 px de ancho de 5 km a 400 km**, uniforme.
- La huella del PÍXEL en el LOD de la nube: con `HARUKA_CLOUD_RESDIV=1` (pase a resolución completa)
  el manchurrón **no desaparece**.
- `sSub`/`wFund` con el píxel solo (sin el paso): grano del nivel medio 6 → 12 %, presencia 32 → 15 %.
- Huella isótropa por media geométrica de paso y píxel: grano del cúmulo 56 → 63 %, sin ganar forma.
- En el PASE, tomar la profundidad más lejana de la huella: deja de recortar (la cordillera pasa de
  0 % a 99,3 % de nube por delante). La más cercana: agranda el escalón.

**Lo HECHO que lo mejora pero no lo cierra**:
- Horizonte de nodos por COTA (`R + maxM`), que es lo que devolvió las cordilleras al cuadro.
- No dibujar la MESETA del horizonte: un nodo caído ≥ 2 niveles a ancestro y más allá de 1,2× el
  horizonte liso se salta (`FrameStats::plateauSkipped`, sale en el log del terreno). Con el pool de
  la partida casi no dispara (test: pool 96 → 5 saltos; pool 4096 → 0).
- LOD de la FUNDAMENTAL del campo a Nyquist (`HARUKA_CLOUD_LOD0_*` = 1/4, 1/2): la forma de la nube
  llega al doble de distancia; las octavas finas se quedan en (1/6, 1/3) porque aflojarlas dispara el
  grano (medio 6 → 16 %).
- Composición de la nube **guiada por profundidad** (`cloud_upsample.frag` lee la copia de
  profundidad y pesa los 16 taps por afinidad): error en el borde de una silueta escalonada **14,6
  contra 17,8 de 255 (18 % menos)**.

**Lo que queda por mirar**, en este orden:
1. La SILUETA del terreno en sí: de dónde salen los escalones planos del ancho de un nodo si el quad
   mide 5 px. Candidato con más peso: la resolución del bake global de altura (**512 × 256 = 78 km
   por téxel**) que da la forma de baja frecuencia a lo lejos; el detalle procedural se corta por
   `quadM`. Instrumento listo: `HARUKA_TERRAIN_V5_DEBUG=4` (color por zancada, también el agua) y
   `=1` (por nivel), y el log `descartes: ... / MESETA del horizonte N`.
2. El manchurrón: queda la huella del PASO de la marcha (se satura en ~359 m a media distancia y mata
   las octavas de detalle). Filtrar anisótropo de verdad (a lo largo del rayo) es la vía correcta; la
   media geométrica ya se probó y sube el grano.
3. Coste: el pase de nubes va a **27,9 ms** en GL a 256²/64 pasos tras la luz física. Sin medir en el
   juego (falta una corrida con `HARUKA_NO_VSYNC=1`).

## HECHO (parcial): ANILLOS DE ZANCADA Y DE NIVEL EN EL AGUA DE COSTA (19-09)

**Síntoma** (Andoni): círculos concéntricos de tono azul distinto, **sobre todo en costas**; la vista
`HARUKA_TERRAIN_V5_DEBUG=4` los enseña por construcción (colorea por zancada) y ningún test falla.

**Mecanismo, medido** (`terrainDetail` con el corte a `quadM` y a `2·quadM`, 2 000 direcciones):

```
quad    salto MEDIO de la cota dibujada al cruzar la banda    peor
 4,8 m            0,382 m                                    1,252 m
19,1 m            1,150 m                                    3,754 m
38,2 m            0,952 m                                    3,107 m
```

Al cruzar una banda de zancada, `quadM = téxel × zancada` se DOBLA y `harukaTerrainDetail` suelta una
octava: el fondo dibujado salta hasta **3,75 m**. En mar abierto eso no se ve (la absorción satura).
En 1-5 m de agua cambia la profundidad un 20-100 %, y con ella **todo lo que depende de la
profundidad**: la ley de Green (`d^-1/4`), el límite de rompiente (`0,55·d`), la espuma de orilla (por
índice de rompiente) y el color. De ahí los anillos, y de ahí que se vean *en la costa*.

**Por qué ningún test lo caza**: `terrain_node_edge_audit_all` mide el escalón entre NIVELES (y
publica `strides 0/0` porque en su escena no hay cambio de zancada en aristas auditadas); los tests de
agua usan fondo CONSTANTE (2 500 m o 20 m) o mar abierto, donde el salto es invisible. El test nuevo
`ANILLOS` (rugosidad por fila) tampoco lo ve por lo mismo: mide el mar sintético, no una costa real.

**Decisión** (Andoni: «no quiero añadir disparidad en ningún concepto»): se descartan las dos
opciones que tocan el corte del detalle (profundidad continua sólo para el sombreado = «dos suelos»;
corte continuo en el terreno = detalle que la malla gruesa no representa). Lo único que queda es
**afinar la malla donde el agua es somera**, que ACERCA lo dibujado al campo que se pisa.

**HECHO** (las dos son la misma regla: lo que el corte esconde ≤ `kWaterReliefFrac` = 0,25 × la
profundidad del punto más hondo del nodo; `nodeMissingReliefM` lo sabe en metros sin muestrear):
- **Zancada** (`TerrainNodeRenderer::draw`, `FrameStats::waterStrideCapped`): la zancada de un nodo
  bajo agua somera no puede perder más que eso respecto a su téxel. Banco: costa (3 m) 45 de 92
  nodos acotados, 0,67 M tris; mar abierto 0 acotados, 0,48 M. Igual en GL y VK.
- **Nivel** (`nodeShallowWantsSplit` en `nodeSelectVisible`, `FrameStats::waterSplit`): el nodo se
  parte aunque la pantalla no lo pida mientras su téxel esconda más que eso respecto al campo
  entero. ⚠️ Con **alcance** `TERRAIN_NODE_WATER_SPLIT_REACH` = 2 (sólo nodos con error en pantalla
  > errorPx/2, o sea a menos de 2× su distancia de partición): sin tope, una plataforma de < 15 m
  vista desde órbita pediría decenas de miles de nodos. Medido en `terrain_node_shallow_split`
  (plataforma plana de 3 m y 30 km, el peor caso): alcance 2 = +80 % de nodos (494 → 890),
  3 = +172 %, 4 = +251 %. La frontera 14→13 que saltaba 0,42 × profundidad a 6 km se va a 10,4 km
  y dentro del alcance el peor salto queda en 0,10. Banco: 14 particiones del agua en la costa, 0
  en mar abierto.
- De paso: `TERRAIN_NODE_MAX_LEVEL` era la constante 17 calculada para la Tierra; ahora
  `nodeMaxLevelFor(R)` (primer nivel cuyo téxel baja de λmin/4 = 1,125 m: Tierra 17, 4 R⊕ 19,
  R⊕/4 15) y la constante es el tope duro de la clave (26).
- Y el banco medía mal: `setHeightSampler` no re-acotaba los residentes del pool (cache), así que
  la tirada «costa» sólo veía el fondo en el nodo recién generado (1 acotado). Ahora
  `TerrainNodePool::rerange`.

**NO elimina**: los anillos de nivel más allá de 2× la distancia de partición (allí el nodo mide la
mitad en pantalla), ni el anillo en una playa de pendiente normal —que no existe: con 2 m por
100 m las fronteras de nivel caen ya en agua honda (17→16 a 692 m con 29 m de fondo, salto 0,04 m).
Los anillos que se ven son de PLATAFORMAS de pocos metros durante kilómetros, que es lo que deja
el bake al interpolar la costa sobre 80 km. **Sin verificar en el juego** (nada visto en pantalla).

## HECHO (a falta de mirarlo): CÍRCULOS EN EL TERRENO (19-09, «no es de agua sino de terreno»)

**La raíz, medida** (`terrain_node_stride_ramp_continuity`, CPU sobre los mismos mapas que dibuja
la GPU; `testStrideRingsOnLand` en el banco): el corte de octavas era un **diente de sierra en la
distancia**. Dos dientes:

1. **Zancada** (150 y 300 m): el vértice pasaba de su mapa al del padre y al del abuelo de golpe.
   En el nivel 17 vale 1,8 cm y 8 cm de relieve, 0,010 / 0,027 de pendiente: tenue.
2. **Nivel** (614 m, 1,2 km, 2,5 km, 4,9 km…): con zancada 4 el corte es 4×téxel, y el téxel se
   dobla por nivel; dentro de cada banda el corte iba de 16 px a 8 px y en la frontera volvía a 16.
   A 1 228 m se llevaba el 85 % de la octava de 22 m (**0,38 m**; bultos de 19 px a 1080p). Con el
   morph apagado (30-08) nada lo suavizaba. Fronteras de nodos (cuadrados de 152 m a 1,2 km) que a
   esa distancia se leen como circunferencias. Escalón medido hijo-contra-padre en el mismo vértice:
   **0,131 m de media, 0,958 el peor** (400–3 000 m).

**Hecho — el corte continuo** (`nodeStrideMapF`, gemelos en `terrain_node.vert` y
`terrain_node_water.vert`; `TERRAIN_NODE_STRIDE_RAMP`): el mapa que lee cada vértice es un índice
FRACCIONARIO por su distancia. Cerca (< 300 m) es la ley de zancada con el tope de cerca hecho rampa
(25 % del radio). Lejos, el espaciado del mapa mide `vertexPx` píxeles a cualquier distancia:
`f = log2(vertexPx / téxel_px)`; en la frontera el hijo lee 8×téxel = el 4×téxel del padre. Para eso
el vértice lee hasta el **tatarabuelo** (k = 4; `IN.misc.zw`): el nivel se decide por el punto más
cercano del nodo y `f` va por vértice, así que la esquina lejana de una hoja pide hasta 3,43 (con
k = 3 quedaba un escalón de 0,075 m). La normal va al paso del MAPA, no de la malla (el mismo mapa
daba rugosidad 0,31 a zancada 1 y 0,55 a zancada 4). Resultado: **escalón en las fronteras de nivel
0,0000 m** (hijo y padre leen el mismo mapa en el mismo punto). GPU = CPU comprobado con las
vistas 12 (mapa leído) y 13 (distancia): residuo 0,30 contra la ley, 1,01 sin la rampa.

**Lo que cuesta**: es la opción (A), «el lado grueso del diente en todas partes»: más allá de 300 m
la mitad lejana de cada banda pierde una octava antes que antes (a 1,2 km hasta 0,38 m = 0,3 px; a
4,9 km 3,8 m = 0,8 px). Bajo los pies y hasta 300 m no cambia nada (medido: idéntico bit a bit fuera
de las rampas de 112–150 y 225–300 m, donde añade ≤ 12 cm). **`vertexPx` es el mando**: con
`HARUKA_TERRAIN_V5_VERTPX=4` es la opción (B), el lado fino (×3,5 triángulos, 22 ms medidos en su
día), sin tocar código. `HARUKA_TERRAIN_V5_STRIDE_RAMP=0` devuelve el escalón de zancada (no el de
nivel). Vistas: `HARUKA_TERRAIN_V5_DEBUG=12` mapa leído, `=13` distancia.

**Dos bugs que salieron al mirarlo (20-09)**:
- Los nodos **caídos a ancestro** leían el ancestro crudo sin la ley: contra un vecino bien dibujado,
  0,317 m de media / 1,46 el peor de desnivel en la frontera (Andoni: «el desnivel de geometría…
  como que no ha sido adrede»). Ahora un caído mide la ley desde su mapa base (`f − kUp`) y lee los
  ancestros `kUp + S`: idéntico a lo que dibujaría con sus datos (0,0000 m).
- La ley medía la distancia a la **esfera lisa** (`dir·R`), no al terreno: con el terreno a +286 m el
  vértice creía estar a 339 m estando a 59 y leía el mapa del abuelo bajo los pies (lo cazó `v5 F3`
  cuando su gemelo del UBO pasó a 240 B y `uStrideRamp` dejó de leerse a cero). A 1 000 m de cota
  todo el campo cercano se dibujaba con el corte de 1 km más lejos. Ahora la distancia va a la cota
  del mapa del abuelo (función de la posición: las dos caras de una arista leen lo mismo); el agua,
  al campo analítico al mismo corte.

- Y un tercero, con la vista 11 desde alto: una **costura recta naranja** en la costa. Los nodos que
  la partición bajo agua somera baja dos niveles piden el mapa 5–6 niveles arriba para leer el mismo
  corte absoluto; con 4 ancestros se recortaban y dibujaban un mapa más fino que el vecino (0,093 m
  de media / 0,96 el peor en el mismo vértice, medido en CPU). Ahora `slot.w` lleva los ancestros 5
  y 6 (16 bits cada uno): 0,0000. De paso, la cota de la ley se lee en el vértice colapsado (u0,v0),
  no en (u,v): regla 1 del 25-08.

**El test que pedía Andoni** («que el valor dado en la imagen y el horneado se verifique»):
`testFrameDrawnVsBaked` en el banco: un frame entero del renderer real con bake (equirect + cubo),
vista 14 = |dibujado − pisado| en 16 bits por píxel (misma referencia que la vista 11, con el bake),
por bandas de distancia. Medido: < 150 m 1,9 mm de media / 5,6 cm peor · 150–300 m 3 cm / 29 cm ·
300–1 000 m 10 cm / 65 cm · 1–2 km 37 cm / 1,29 m (VK = GL). Contraprueba: un bake 3 m distinto para
el vértice sale como 2,9–3,0 m. ⚠️ Salió de paso: la vista 11 en el juego compara contra un planeta
SIN bake (referencia `detail(dir, R)`), o sea que con continentes pinta magenta por el bake, no por
un fallo; la 14 es la buena. Y el compute sólo compone el bake si hay campo del cubo atado
(`uMisc.z`): con equirect solo, el nodo es detalle puro sobre R.

**Sin verificar**: nada visto en el juego con estos dos arreglos. El coste en vértice (+4 muestras
del mapa en las rampas, +1 del abuelo para la cota). En el banco a 256 px la esquina lejana está 3×
más lejos y `f` pediría 4,6: ahí queda un residuo; a 1080p no. Con el pool escaso el selector emite
hojas más bastas de lo que la ley pide (nivel 13 a 300 m): ese escalón es del hambre, no de esto.

## 20-09 — «el viento me mueve solo»: no era el viento, era el frame (CERRADO con números)

Sonda `HARUKA_WIND_DIAG=1`: deriva 0,000 m/s parado, pies en el suelo 90-100 %. Lo que pasaba era
el frame: 67-98 ms. Volcado de GPU (`HARUKA_PROF_LOG=120 HARUKA_NO_VSYNC=1`, costa): `v5.agua`
10-16 ms, nubes 11-30, terreno seco 5-9, `compute.prepare` 14 a ráfagas.

- **Nubes: 64 → 24 pasos** (`HARUKA_CLOUD_STEPS`). Medido contra 256 pasos: 1,2 → 2,4/255; alcance
  igual; **el Sol igual** (r 0,202/0,206, fase ×1,10, exigido ahora por el banco 6-L). En juego 16 → 9-11 ms.
- **Nubes: rayas horizontales** (ya estaban): planos de muestreo coherentes anclados en la cámara.
  Muestreo estratificado por tramo en `cloud_vol.frag`. Andoni: «ya no está». `HARUKA_CLOUD_PNG=<dir>`
  vuelca la vista rasante desde el suelo (el banco no la tenía y no las veía).
- **Agua: 98 % vértice** (A/B de viewport en el banco, `agua.costa_*`). Desglose a 256²: suelo de
  vértices 34 %, Gerstner 28 %, ruidos 9 %, pendiente del fondo 8 %, dir fp64 8 %. Hecho: ruidos
  ×3 → ×1 (`harukaTerrainDetailNoises`, bit a bit igual): 5,39 → 4,62 ms. `WATERFIX=0` demostró
  que los parches de costa NO son el coste. Lo que queda es número de vértices: sólo se baja
  dibujando el agua con menos vértices que el terreno donde las olas no los necesitan.
  **HECHO (20-09, tarde) — el agua tiene su propia zancada por nodo** (`Water::waveQuadMinM` = 2 m y
  `Water::waveVertexPx` = 2 px; `HARUKA_WATER_QUAD_MIN` / `HARUKA_WATER_VERTEX_PX` para medir, 0 =
  como antes). Nunca más fina que la del terreno; la física no cambia porque lee el quad DIBUJADO
  (`waterQuadAt`, que ahora devuelve el del agua). Medido intercalado (3+3, banco de costa 256²):
  VK 6,16 → 5,37 ms (−13 %); GL 4,73 con lo nuevo; 11 de 92 nodos con más zancada que el terreno.
  El histograma nuevo del banco (`nodos de agua … por zancada`) dice DÓNDE están los vértices: 58
  de los 92 nodos a zancada 2 (nivel 14, quads de 5-10 m, sub-píxel a 256²), y el tope ahí lo pone
  la ley del terreno (constante 8/errorPx + colisión), no las olas. **Lo que NO se hizo, medido**:
  un tope fijo de zancada 4 da −60 % (1,97 ms) pero mata el tren de 137 m visto desde 5 km (7 px
  allí; el test «la ola viaja» cae) y baja la rugosidad de 0,68 a 0,24 desde 200 m; con 8, −78 % y
  negros en la línea del mar. En el juego (1080p) el grueso son niveles 14-16 a zancada 4 entre
  150 m y 3 km: 2,4-4,8 m de quad = 3,6 vértices por ola de 8,7 m, el mínimo visual para el tren
  más corto, que allí mide 10-60 px. Bajar más = perder trenes visibles: decisión de Andoni con los
  dos mandos y `HARUKA_PROF_LOG` (`v5.agua`). La salida estructural de verdad sería llevar los
  trenes cortos a la NORMAL (por píxel) y dejar la geometría a los largos con malla ×4 más gruesa —
  pero la altura de la física ya no sería la dibujada en ±0,3 m (los trenes cortos), y eso es
  disparidad: no se toca sin que él lo decida.
- ⚠️ `tests/baseline/` ha desaparecido del árbol de trabajo (20-09, 21:02; `git status` lo da
  como borrado, y `.gitignore` tiene `test/baseline/` —sin la «s»—). Sin él `baselineMetric` no
  comprueba nada: el banco pasó de 460 a 420 comprobaciones (−37 en nubes, −1 en RHI, agua y
  escena). Los valores aprobados hoy (`agua.costa_ms`, `nubes.pase_24pasos_ms_1080p`) estaban
  sólo en esos ficheros sin commit. `git checkout -- tests/baseline` recupera los de HEAD; los de
  hoy están en las notas de esta sesión (VK agua.costa 4,618 · costa_vertice 4,617 ·
  nubes 24 pasos 293,1 · 64 pasos 580,3; GL 5,686 · 5,553 · 423,1).
- `compute.prepare` 14 ms a ráfagas = 170 nodos × 0,08 ms del presupuesto elástico (por diseño, ver
  `init` del renderer: «la fidelidad depende de esta tasa»). No tocado.
- ✅ El banco de Vulkan se colgaba 2 de 7 tandas (`vkQueueSubmit = -4`, device lost). CERRADO
  (20-09, tarde): era la **cache de shaders en disco de NVIDIA** (`__GL_SHADER_DISK_CACHE`, driver
  615.71.09). Reproductor `vk NodeWaterDraws` 35 % / `vk TerrainNodeCoverage` 40 %, siempre en el 2.º
  o 3.º frame de un renderer nuevo, 4,3 s de `vkDeviceWaitIdle` y -4 (o bloqueo mudo). Con la cache
  apagada 0/20 intercalado con 5/10 con ella; con una cache nueva y vacía la corrida que la escribe
  pasa y las que la leen cuelgan 2/12 (el driver cargando el pipeline, no una entrada corrupta).
  Descartado con ≥10 corridas cada uno: contenido (instancias bit a bit iguales al frame anterior),
  pase de agua, cosido, partición somera, present mode, Wayland/X11, barreras, reuso del command
  buffer, anillo de descriptores, timestamps. RADV 0/10. El banco la apaga en `main`
  (`HARUKA_NV_SHADER_CACHE=1` para volver a medirlo). **El juego NO se ha tocado**: si cuelga al
  arrancar en Vulkan, es esto (`__GL_SHADER_DISK_CACHE=0 ./build/bin/survival`). De paso, dos
  hazards reales que la validación de sincronización sacó y que NO eran la causa: la dependencia de
  subpase sin la profundidad (WAW del clear) y `renderFinished` único para todo el swapchain (VUID
  00067) → uno por imagen. `endFrame` ahora loguea el resultado de `vkDeviceWaitIdle`, el frame y
  los ms.

## 20-09 — build y bancos

- `HARUKA_BUILD_TESTS`: OFF con `CMAKE_BUILD_TYPE=Release` o `RELEASE=ON` (motor y juego): sin
  targets, sin CTest, sin binarios. La CI lo pide con -D. Release completo COMPILADO una vez.
- CMake dividido: motor 822 → 294 + `cmake/Haruka{Version,BuildFlags,Dependencies,Modules,Shaders,Tests}.cmake`;
  juego 325 → 181 + `cmake/Survival{Tests,Shaders,Assets}.cmake`. Verificado: mismos targets, mismos
  flags por fichero, mismos comandos de shaders.
- Tests por grupos con contador `[grupo i/N · test j/M]`, tabla por grupo y filtro por grupo o por
  nombre: CPU 14 grupos (198 tests), RHI 7 (57), juego 5 (12, UN binario `survival_tests` en vez de
  doce). Dos bugs que salieron al hacerlo: `BuildingGenerator::generate` ignoraba la semilla
  (`random_device`; ciudades distintas en cada arranque, cliente ≠ servidor) y `survival_ground_api`
  apuntaba a un script que nunca existió (escrito: el suelo se lee por `getTerrainHeightAt`).
- `HARUKA_NETWORK` del juego se declaraba DESPUÉS de traerse el motor: `cmake` a secas compilaba sin
  red y `network.h` no compilaba. Movida antes de FetchContent.

## 21-09 — HIERBA DENSA EN GPU, que se aplasta (Andoni: «hierba bastante, realista, muy optimizado»)

- **Hecho**: `renderer/grass_renderer.{h,cpp}` + `grass_gen.comp` / `grass.vert` / `grass.frag` /
  `grass_press.{vert,frag}`. Compute por (celda del cubo 2,4 m, brizna) con hash del mundo; altura
  del **mapa del nodo dibujado** (tabla `TerrainNodeRenderer::nearNodes` + `heightsBuffer`, la
  misma bilineal que `terrain_node.vert`, caída a ancestro incluida); densidad = material del suelo
  (`grass` por material, `g.w`; `harukaGrassAmount`) × pendiente (≤ 0,30 = 46°) × LOD por
  distancia (menos briznas, más anchas); cono de frustum; `drawIndexedIndirect` con la cuenta
  atómica. Aplastado: mapa de presión 512² a 25 cm (128 m) anclado al mundo a saltos de téxel,
  decae en 4 s, hasta 64 sellos/frame (`addStamp`: jugador en `player.cpp`, cuerpos con física en
  `dynamic_props.cpp`; criaturas y vehículos aún NO estampan). Viento y reloj: los de los props.
- **Medido** (banco `vk|gl hierba`, 256², 8 nodos, 414 k hilos): 49 652 briznas en el cono, todas
  en radio/cono, raíz a < 2 cm del mapa del nodo (bilineal en CPU del mismo mapa), 0 briznas con
  `grass = 0`, 0 sin tabla de nodos, girar 180° da otro conjunto del mismo tamaño; presión bajo el
  pie 0,64 tras el sello, 0 a los 6 s, y un sello a 20 m no toca el pie. Coste a 256²: 0,1 ms
  (`hierba.pase_ms`). Imágenes: `HARUKA_GRASS_PNG=<dir>` (con/sin/pisada).
- **Densidad (21-09, Andoni: «la hierba es basta, cada milímetro»)**: cada instancia es ahora una
  MATA de 3 briznas (45 índices; ×3 cobertura por el mismo compute), 100 matas/m² a los pies
  (~300 briznas/m²), briznas de 0,26 m × 1,2 cm, LOD desde 8 m hasta el 10 % en el radio con las
  supervivientes ensanchadas hasta ×3,5; el descarte de LOD va ANTES de buscar el nodo (con la
  distancia aproximada y 10 m de margen, misma cuenta que sin atajo). Banco a 256²: 164 511 matas
  en el cono de 1,72 M hilos, **0,86 ms GL · 0,91 ms VK** (era 0,1 ms con 50 k briznas sueltas).
- **Culling (21-09, «¿frustum, oclusión?»)**: el cono se cambió por los **cuatro planos del
  frustum** (la cámara pasa su `up` por `prepare`): misma imagen (SE VE 19 141 vs 19 135 px) con
  un 33 % menos de matas en la ventana 1:1 del banco, y más en 16:9 (el cono de 49,7° envuelve un
  rectángulo de 30°×46°). Con eso la densidad subió a **160 matas/m²** (~480 briznas): 175 508
  matas en el cono, 0,97 ms a 256²; radio 80 m → 295 721 y 1,7 ms. **Oclusión: no hay** (ni Hi-Z
  del frame anterior ni auto-oclusión del terreno); es lo siguiente si hace falta, con números.
- **Sin verificar**: el juego (no lo lanzo): coste a 1080p (el fill de 500 k briznas), el aspecto
  (`HARUKA_GRASS_DENSITY`, `HARUKA_GRASS_RADIUS`, `HARUKA_GRASS=0`), y que el material real de la
  escena reparta la hierba donde toca (por defecto `grass = 1` en los materiales cuyo albedo se
  llama `grass*`).
- **Lo que no hace (v1)**: sombra (ni la proyecta ni la recibe), colisión, la esquina de la otra
  cara del cubo, zonas pintadas (`harukaGrassAmount` no mira el mapa de zonas), criaturas/vehículos
  sin sello. Tres bugs del banco por el camino: el readback sin fence leía el frame anterior en GL;
  la cámara sobre el bake y no sobre el suelo dibujado (−88 m); la distancia aproximada con el
  suelo al nivel del mar se comía el 97 % de las briznas cuando el suelo está a −87 m.
- De paso, **el pase a pantalla de OpenGL no fijaba el viewport** (`GLContext::beginRenderPass` con
  target 0): heredaba el del último pase a textura, y la app lo salvaba con un `setViewport`
  explícito que el banco no hacía — el mapa de presión de 512² dejó el cielo del test siguiente
  dibujado a 512² sobre 256² (9 fallos en «cielo y nubes» solo tras «hierba»). Ahora GL fija el de
  la ventana (`GLDevice::framebufferSize`, que antes devolvía 0), como Vulkan. El filtro del banco
  admite `a|b` para correr dos grupos en el mismo proceso, que es como se cazó.
- ⚠️ El IDE (CMake Tools) reconfigura `build/` **en Debug** cuando cambia un CMakeLists: pasó dos
  veces hoy en los dos árboles (`CMAKE_BUILD_TYPE:STRING=Debug` en la caché). Devueltos a
  RelWithDebInfo; es «esta en debug parece».

## 21-09 — MANDO: el sistema de entrada solo sabía de teclado (Andoni: «¿no está planteado otro device?»)

- No lo estaba: las tres fuentes eran listas de `SDL_Scancode`, `evaluate` recibía
  `SDL_GetKeyboardState`, y `SDL_INIT_GAMEPAD` no se iniciaba nunca (SDL enumeraba el joystick y
  nadie lo abría). **Hecho**: cada fuente lleva teclas Y mando (`DirectBinding`: botones + gatillo
  por umbral; `Axis1DBinding`: eje o dos botones; `Axis2DBinding`: stick —Y invertida, zona
  muerta radial reescalada— o cruceta). `Input::Gamepad` (`input/gamepad.*`) abre el primer mando,
  sigue conexión/desconexión y rellena `InputState`; `SettingsManager::update` lo lee cada frame.
  El ini guarda la mitad del mando tras `;pad=` (botones/ejes por posición, huecos vacíos =
  sin asignar); un ini viejo sin esa parte conserva los defaults. `Character` gira con la acción
  "Look" (stick derecho, 160°/s a tope, independiente de la sensibilidad del ratón). Reparto en
  `init_console.cpp`: stick izq/cruceta mover · stick der mirar · A saltar · B bajar · X usar ·
  Y inventario · LB conjurar · RB colocar · LT construir · RT romper · Start ajustes · Back consola
  · L3 esprintar. `HARUKA_GAMEPAD=0` lo apaga.
- **Medido**: `haruka_tests input` (19 comprobaciones: stick/zona muerta/cruceta/teclado+stick,
  gatillo por umbral, fases, ida y vuelta de nombres, huecos por posición; contraprueba: sin mando
  abierto los ejes no cuentan y el teclado sigue igual). CPU 332 740 OK, juego 549 OK.
- **Panel de ajustes (21-09, «los inputs no se leen y pone que hay 4 inputs; ¿dividir?»)**: los
  «4 inputs» eran los 4 huecos VACÍOS de teclado de «Mirar» (solo mando) pintados como botones
  sin nombre; y el panel capturaba solo teclas, así que un botón del mando «no se leía». Ahora la
  pestaña tiene dos columnas, **Teclado** y **Mando** (botones por hueco y ejes con `~`), los huecos
  vacíos salen como «—», al clicar un chip del mando se captura el botón o el eje que muevas
  (> 0,6), y arriba dice si SDL ve el mando y cuál (`ctrl.padNone` si no). Sin verificar en
  pantalla (no lanzo el juego). Botones del RATÓN como binding: no existen en el sistema.
- **Sin verificar**: con un mando REAL (no hay ninguno aquí): que SDL lo reconozca como gamepad
  (si solo es "joystick" sin mapeo, `SDL_GetGamepads` no lo lista → `SDL_GAMECONTROLLERCONFIG`),
  la sensación del stick de mirar, y el panel de ajustes: enseña y reasigna solo las TECLAS; la
  mitad del mando se cambia a mano en el ini o en `registerActions`.

## 21-09 — SONIDO POR PUNTOS LÓGICOS, agrupados (Andoni: «un pie sobre una rama crea un punto donde se rompe; el viento… ¿global?; los que hacen el mismo sonido se agrupan»)

**Qué había**: OpenAL con tonos procedurales y WAV, `playSound(pos)`/`addSource(pos)` con oclusión
por pathfind, y NI UN asset de audio (assets/ no tiene carpeta de sonido). Nada sonaba en el mundo.

**Qué hay** (`src/Haruka/Audio/`):
- `sound_synth.*`: 12 sonidos SINTETIZADOS al arrancar (bucles: viento en el oído, hojas, rompiente,
  chapoteo, sumergido; disparos: pisada hierba/arena/roca/nieve/agua, chapuzón, crujido). Ruido
  filtrado + envolvente con periodos enteros en el bucle + fundido cola→cabeza. ~3 MB PCM a 22 050 Hz.
- `sound_points.*`: PUNTOS. `add/set/remove` persistentes (objetos que suenan mientras algo les pasa)
  y `emit` (hechos). Los del MISMO sonido se agrupan por sector (12 azimut × 3 anillos 15/45/160 m,
  más el "centro" a < 1 m del oído): una voz en el centroide con la energía SUMADA (√N: cien
  árboles = 10× uno). Presupuesto 24 voces; un grupo conserva su ranura (no reinicia el bucle);
  el que se va se apaga en 100 ms. Atenúa esto (ref 6 m, 1/d), no OpenAL (rolloff 0).
- `AudioManager::points()` + `setVolumes(master, ambiente, efectos)` (MasterVolume NO se aplicaba
  en ningún sitio: ahora es AL_GAIN del listener) + `setSubmerged` (amortigua ×0,15). Ajuste nuevo
  `AmbientVolume` (panel, ini, `audio.ambient`).

**Juego**: `scripts/WorldSound.cpp` — viento en el oído (punto en la cámara, potencia por
`windAt`, tono 0,85–1,15), cada árbol a < 120 m con hojas (no hierba/muerto/cactus) un punto
en la copa (barrido cada 0,5 s), retícula polar 12×3 (18/40/90 m) de agua: rompiente por espuma
y chapoteo por presencia, sumergido si la lámina tapa la cámara. `Player::updateSounds`: pisada
por zancada (0,85 m) con material (charco/nieve/arena/hierba), chapuzón al cruzar la lámina.
`Init.cpp`: crujido DONDE se rompe la rama/tronco. Consola: `sonido`.

**Medido** (`haruka_tests sonido`, 53 comprobaciones): costura de cada bucle ≤ p99 de saltos
vecinos (y la contraprueba con un salto a mano la detecta); hojas 60 %+ de energía > 800 Hz,
viento < 20 %; rompiente 3 olas/vuelta; 100 árboles al este = 1 voz g=0,75 (√100 × 0,075), uno
solo 0,075; 50 este + 50 oeste = 2; hojas+rompiente mismo sector = 2; 72 grupos → 24 voces, las
más fuertes; cruzar de sector apaga la vieja y nace otra; 5 crujidos = 1 disparo √5 más fuerte.

**Sin verificar**: TODO lo del juego (no se ha lanzado): cómo suena cada síntesis, las potencias
relativas (0,9 viento, 0,35 hojas, 0,8 rompiente, 0,25 chapoteo, 0,4 pisada), que el barrido de
árboles encuentre árboles (depende de que el scatter global esté vivo), el coste del barrido de
agua (36 celdas × 3 muestreos de terreno cada 0,5 s). No hay oclusión de los grupos por terreno
(los `addSource` viejos sí la tienen). Pisada "roca" existe pero nada la dispara (no hay material
roca en `groundCoverAt`). Criaturas y vehículos no emiten puntos. Al cruzar una frontera de
sector la voz vieja y la nueva se solapan 100 ms con fases distintas del mismo bucle.

## 21-09 — LOG LIMPIO (Andoni: «limpia los logs de terreno y del selector de GPU, la detección, etc.»)

- El nivel por defecto del logger pasa de DEBUG a **INFO** (`Logger.cpp`): las trazas `[DEBUG]`
  (colliders de props, escalas, listas de GPU) salían en cada sesión. `HARUKA_LOG_LEVEL=debug` o
  `HARUKA_DIAG=1` las devuelven.
- GPU: cuatro bloques (pre-resolución, lista del VK, lista de la aplicación, elegida) → **una línea**
  `[RHI/VK] GPU = <elegida> (ajuste del juego|automatica|via HARUKA_VK_GPU) · vistas: a, b, c` más
  `Backend activo`. Swapchain extent/recreación e ImGui a DEBUG.
- Terreno/física/vox por frame o por reconstrucción → `HARUKA_LOGDIAG` (sólo con `HARUKA_DIAG=1`):
  `sel N -> dibujados`, anillo cercano (SIN suelo / publicado / suelo CERCANO / twist / escalón),
  paredes de cueva, chunks vox (generados, mallados, dibujados, syncVoxColliders, props retirados,
  ventana de recorte, trazos), `[Mar] celda del agua`.
- Detalle del arranque del planeta → DEBUG: capas «gana», capas decodificadas, pipelines, pasos de
  build (shaders/mesh/orilla/macro/bioma/altura ok), BakeCache cached/upload, bisección, NearGround,
  recorte volumétrico, paredes con la roca. Quedan a INFO: `build 'Earth': radius=…`, clima del
  planeta, `agua SI …`, array de terreno, pool de nodos, hierba, `init OK`, `[Mar] viento del mar`.
- Sin verificar: el log del juego con estos cambios (no se ha lanzado); nada del banco depende de
  DEBUG (`haruka_tests` 332 797 OK, `gl hierba` 15 OK después del cambio).

## 21-09 — MÓDULOS FUERA DE `application_*` (Andoni: «ya tengo el renderer; los módulos están todos en application_*»)

Plan acordado: `core/` = lo indispensable; `renderer/` = piezas + pases; `world/` (nueva) = planeta
y lo que hay encima (hoy `core/terrain` + `core/planet` + `game/`); `physics/ audio/ net/ ui/ scene/`
igual. Primero sacar los ★ de `ApplicationRender.cpp` sin mover ficheros; después UN commit de
`git mv` a `world/`.

**★ 1/5 hecho — props** (`src/Haruka/World/Props/prop_system.{h,cpp}`, 1 220 líneas): scatter global,
registro, mallas/materiales de prototipo, pase instanciado (cull, LOD, buckets), sombras, colliders
por parte, `breakAt`, estado persistente. `Application` reenvía en una línea (`breakPropAt`,
`propRegistry`, `serializePropState`…): Survival no cambia. `renderer/fallback_texture.*` para las
texturas de relleno (las usan props y construcción). Cifras: `ApplicationRender.cpp` 4 751 → 3 500;
`Application.h` 1 025 → 885 (18 miembros `m_prop*` → 1 `m_props`). Los props tienen ahora SU
`GPUInstancing` (antes compartían el de construcción): +1,9 MB host, y `beginFrame` propio.

**Sin verificar**: el juego no se ha lanzado con el corte (el banco RHI no tiene `Application`, así
que el pase de props sólo está probado por compilación; `gl hierba|nube` 147 OK, juego compila).
Riesgo concreto: el orden `beginFrame` → `refreshScatter` → `draw` es el mismo, pero el anillo de
instancias es otro objeto.

**★ 2/5 nubes** → `renderer/cloud_pass.{h,cpp}` (855 líneas): horneado del cielo en hilo, fundido,
deriva integrada, marcha a 1/N, composición. `CloudPass::enabled()` es lo que consulta el pase Y
el conmutador de `sky.frag`. `m_volumetricClouds` (24 miembros `m_cloud*`) → `m_clouds`.
**★ 3/5 post** → `renderer/post_pass.{h,cpp}` (301): `begin(w,h,editor)` decide escala/FXAA/bloom
y crea el target; `composite()` al final. `renderBloom`, `setupQuad`, `_postScene`, `m_bloom*`,
`m_present*`, `m_quadBuf` y los cuatro `RenderTarget` legacy sin uso se van.
**★ 4/5 alambre** → `renderer/collision_wire.{h,cpp}` (~380): la malla de Jolt + OBB/conos/mallas
de props + el autotest contra la función de altura. Queda en Application `renderMaterialPreview`
(102 líneas, editor: comparte los UBO de escena) y el diagnóstico de emisores.
**★ 5/5 red** → `net/entity_sync.{h,cpp}`: crear/mover/caducar entidades remotas en la escena,
`adoptWorldObject`, uuid local. `ApplicationNetwork.cpp` (126) se queda: son los reenvíos a
`DGS::Client`. Compila a nada sin `HARUKA_NETWORK`.

Cifras finales de la fase ★: `ApplicationRender.cpp` **4 751 → 2 024**, `Application.h`
**1 025 → 810**; `renderFrameContent` sigue en 1 380 líneas (cielo, escena, construcción, sombras,
terreno, fluido, lluvia — la LISTA de pases todavía es esta función). Sin verificar en el juego
(compila; `haruka_tests` 332 797 OK, `haruka_tests_rhi gl nube|hierba|agua` 219 OK).

**`git mv` a `world/` HECHO** (56 renombrados, en el índice; 95 ficheros con includes reescritos en
motor, tests, Survival y el editor `haruka/`; CMake de `haruka_simbase` actualizado):
```
src/Haruka/World/            weather_system, world_system(_provider), cloud_column, cloud_motion, ground_layer, noise_generator
src/Haruka/World/Planet/     planet, planetary_system, planet_fields, planet_geology, biomes, climate, geology, orbit, soi
src/Haruka/World/Terrain/    terrain_node*, terrain_lod/grid/detail/material/strata/deform/sample, base_field, cube_sphere, bake_util
src/Haruka/World/Water/      ocean_wave, water_fill
src/Haruka/World/Vox/        vox_world, cave_system, island_system
src/Haruka/World/Props/      prop_system, prop_*, zone_shape, instanced_object, prop_assembler, terrain_prop_field
```
`core/` queda con lo indispensable (+ scene/, components/, cache/, sky_ambient, propagation);
`game/` con character, spawn_system, construction/, inventory/, ports/, prefab/. Los renderers de
mundo (terrain_renderer, vox_renderer, grass_renderer, fluid_*) se quedan en `renderer/`.
Verificado: motor y juego compilan, `haruka_tests` 332 797 OK, `gl nube|hierba` 147 OK. El editor
`haruka/` tiene los includes cambiados pero NO se ha compilado (ya no compilaba antes).

**`renderFrameContent` ES LA LISTA** (25 líneas): `frameBegin → passCompute → passSky →
passSceneSetup → passSceneObjects → passProps → passPlanetUpdate → passShadows → passPlanet →
passGameWorld → passPrecipitation → passFluid → passClouds → post.composite → frameEnd`. Cada pase
es una función miembro con su trozo (el mayor, `passSceneObjects`, 288 líneas) y `RenderFrame`
lleva lo compartido (tamaño, target, contexto de escena, UBO por frame, contadores). Los `static`
de bloque pasan a `static` de función: mismo significado. Un cambio de semántica a propósito:
sin escena, `_iTotalDrawCalls` sigue siendo el tamaño de la cola (antes también). Sin verificar
en el juego (compila; `gl nube|hierba` 147 OK). Convertir cada `pass*` en clase es ya mecánico.
**Y tres pases más como módulo**: `renderer/sky_pass` (el fondo + `SkyPass::weather()`: lluvia,
nieve, viento, mojado y nieve acumulada integrados, aire — lo escribe sólo el cielo, lo leen
lluvia/fluido/nubes/props/sombras; `getSnowAccum`/`getGroundWetness` reenvían),
`renderer/shadow_pass` (sombra del sol + máscara cenital + `setGroundWet`; `skyMaskTexture()` para
la lluvia, `shadowReady()` para el UBO) y `World/Water/fluid_bridge` (las lambdas del `FluidHost`
que capturaban `this`, ahora `[ps]`). `ApplicationRender.cpp` 2 024 → **1 650**; `Application.h`
53 miembros. Compila motor y juego; `gl nube|hierba|agua` 219 OK; juego sin lanzar.
**Y cuatro más** (Andoni: «sigue con el mover líneas»): `renderer/scene_pass` (objetos +
construcción instanciada, 460 líneas; abre el pass sin clear y lo deja abierto para los props;
`pso()`/`perObjectUBO()` para props y preview), `Renderer/SceneUBO.h` (PerFrame/PerObject UBO +
bits de material, compartidos), `World/Vox/vox_system` (cuevas → Jolt + anillo del suelo cercano),
`renderer/frame_lights` (sol, luna, ambiente SH → UBO y planeta; diagnóstico de estrellas). Se fue
`_mainShader` (se creaba y nadie lo usaba). `ApplicationRender.cpp` **4 751 → 963**, `Application.h`
171 → 48 miembros. Test `net_entity_visible` actualizado a la primitiva `CHARACTER`. Compila motor y
juego; `haruka_tests` 332 805 OK; `gl nube|hierba|agua` 219 OK; juego sin lanzar.
Queda en `Application` lo de la aplicación: `frameBegin` (tamaño, post, near, clear), el resto de
`passSceneSetup` (flags de features, el `advance` de la física), `passPlanet` (orden terreno +
alambre + stats), precipitación (45 líneas), `renderMaterialPreview` (editor), `buildRenderQueue`.

## 21-09 — PANEL DE DEPURACIÓN (Andoni: «anclado arriba derecha, transparente, fondo estático»)

`tools/debug_overlay.*` reescrito (el viejo no lo llamaba nadie). F5 o `debug` en la consola. Sin
fondo ni bordes ni ratón; texto con sombra. Líneas: fps · p50/p98/p99.5 (ms, ventana de 240 frames;
rango al índice más cercano: p99.5 = 2ª peor muestra, p98 = 6ª) · mem RSS/total MiB y % (cada 0,5 s)
· `integrado (sin DGS)` o `head <rtt> min/avg/max` + `tx/rx KiB/s` (media del último segundo) ·
reloj del mundo · servidor / zona · objs (escena) + props (scatter) + ghosts · xyz del mundo · cpu ·
gpu · pantalla (nombre, modo, Hz) · API. Decisiones pedidas: latencia sólo al HEAD sin tocar el
protocolo (cronómetro de cada consulta de zona + `TCP_INFO` del kernel, que sólo se actualiza cuando
fluye algo por ese enlace); tx/rx de todos los enlaces sumados; coords XYZ; reloj del mundo.
DGS: `Client::stats()` nuevo (contadores atómicos tx/rx en los tres enlaces + RTT min/avg(EMA 16)/max)
— repo `dgs`, `libdgs_client.a` y `client.h` copiados a `external/dgs`; sus 4 tests de cliente pasan.
Motor: `Application::networkLinkStats()`; juego: `Network::linkStats()`, acción `DebugPanel` (F5).
Banco: `haruka_tests sonido` → `debug_overlay_stats` (percentiles con 1/2/6 tirones, fps, KiB/s).
**Latencia a la zona (UDP)** — Andoni: «latencia udp». `PKT_PING`(25)/`PKT_PONG`(26) en el protocolo
DGS: el cliente manda secuencia + su reloj por el enlace del juego, la zona devuelve el MISMO
payload sellado al remitente (sólo contesta a quien abre el sello: no es un amplificador), el
cliente resta su reloj. `Client::pingZone()` + `stats()` lo hace sola cada segundo; sin pong en
2 s = perdido. `LinkStats` gana `zoneRtt{Ms,Min,Avg,Max}`, `pingsSent`, `pingsLost`. Test en
`client_world_e2e` (bloque F): 3 pings/3 pongs, RTT 0,15–0,29 ms en loopback, 0 perdidos, tx/rx > 0;
contraprueba F': con las claves UDP olvidadas el pong llega y no se abre → perdido y sin muestra
nueva. La suite del DGS entera: 35/35. Panel: línea `zona <rtt> min/avg/max [perdidos N]`.
⚠️ Hace falta REDESPLEGAR el `zone_node` (el viejo ignora el ping: el panel dirá «sin pong»).
Sin verificar: el panel en pantalla (posición, legibilidad sobre cielo claro, ancho de las líneas de
cpu/gpu), el RTT con un head/zona reales, y `SDL_GetDisplayName` en Wayland.

## 21-09 — LA CÁPSULA DEL JUGADOR (Andoni: «quiero hacer un mini vídeo pero la cápsula no está bien dimensionada»)

Dos cosas estaban mal y ninguna era una cápsula:
- **Física**: el personaje era una ESFERA de 0,4 m en los pies (`SphereShape(radius)`): 0,8 m de bola
  y la cabeza (cámara a 1,71 m) sin volumen — pasaba bajo ramas y dinteles con la cámara dentro.
  Ahora `RigidBody::characterHeight/characterRadius` (jugador: 1,9 m / 0,35) → `CapsuleShape` dentro
  de un `RotatedTranslatedShape` con la base en el pie; `position` sigue siendo pie + 0,4 (el juego no
  cambia su matemática). `SetRotation(sFromTo(Y, up))` cada paso: sin él la cápsula quedaba tumbada a
  cualquier latitud. `mSupportingVolume` = casquete inferior (Jolt lo pide para cápsulas).
  Test `physics_character_capsule`: viga a 1,2 m para la cápsula en x=3,13 (borde 3,15); la misma
  viga a 2,3 m se pasa (x=12), y la esfera de antes pasaba la de 1,2 (x=12). `physics` 62+3 OK.
- **Dibujo** (otros jugadores, ghosts, entidades sin modelo): la primitiva `CAPSULE` genérica (0,5 ×
  1,5, centrada) puesta en el PIE con Euler del mundo: medio enterrada, gorda y tumbada fuera del
  ecuador. Nueva primitiva `CHARACTER` (0,35 × 1,9, base en el origen — las MISMAS cifras que Jolt) y
  `getCharacterTransform`: de pie sobre la vertical del planeta, yaw alrededor de ella.
Sin verificar: en el juego (agacharse NO cambia la cápsula: `crouchingHeight` 1,2 sigue siendo sólo
cámara; escalones de 0,40 m con la cápsula; el jugador local no se dibuja — no hay tercera persona).

# Doblado del trozo: qué pierde el mar (2026-11-05)

Pregunta: ¿por qué el arranque con la ley de Plant va con lo observado y lo pierde al doblar el trozo? Todo desde el
estado real de g·t/U 3 500 (`build/bakes/hos_predouble_3500.bin`, regenerado con el binario congelado: mismos Hs, λp,
cola y roturas que la tirada original), N 256, U 10 m/s. Las variantes que doblan lo hacen en g·t/U 3 750, de 163 a
326 m. Logs: `build/bakes/dbl_*.log`, `dbl2_*.log`, `dbl3_*.log`.

| variante | Hs en 4 000 | Hs en 4 750 | frente a 0,391 observado | λp en 4 750 (obs. 9,14 m) |
|---|---|---|---|---|
| control | 0,308 | 0,306 | −22 % | 10,11 |
| sumidero ×1 (`SPINUP_SINK=1`) | 0,314 | 0,313 | −20 % | 10,11 |
| viento en 4 puntos (`SPINUP_WIND_POINTS=4`) | 0,331 | 0,372 | −5 % | 16,31 (falla la comprobación del 40 %) |
| sin sumidero (`SPINUP_SINK=0`) | 0,354 | 0,345 | −12 % | 10,11 |
| sin sumidero, viento en 4 puntos | 0,404 | 0,450 | +15 % | 12,74 |
| sin doblar (`SPINUP_DOUBLE_K=0 SPINUP_KH=100`) | 0,377 | 0,456 | +17 % | 12,74 |

⚠️ Las variantes con mandos los aplican desde 3 500, no desde el doblado: en 3 750 ya salen distintas (sin sumidero y
4 puntos, Hs 0,392 frente a 0,355).

Resultados:
- **La caída es del sumidero de cola** (`tailSink`). Con informes cada 10 unidades, de 3 760 a 4 000: con sumidero la
  energía baja un 24 % y la varianza de los modos 64-128 pasa de 1,04e-3 a 3,2e-4; sin él, −4 % y se mantiene. Va por
  índice de malla y doblar duplica el índice de cada ola, así que olas que estaban a salvo caen dentro del filtro.
- **La rotura no es**: 0 roturas en esa ventana con el sumidero puesto (por eso `SPINUP_BREAK=0` da un estado idéntico).
- **El crecimiento lento es del corte del viento**: tras doblar, el pico (modo ~29) queda junto al corte (modo 32) y el
  73 % de la varianza queda por debajo del corte.
- **`m_keep` no recorta nada al doblar**: cubre todo |índice| < N/2.

Trampa: ×1 frente a ×10 NO sirve para medir este sumidero. Con κ³⁶, multiplicar la tasa por 10 solo mueve el borde un
6,6 % (10^(1/36)); hay que apagarlo. Por esa comparación lo descarté primero, mal.

Sin probar: nada de esto ha pasado por un segundo doblado ni por más de 1 250 unidades; sin sumidero la energía podría
amontonarse en la escala de la malla a la larga. El sumidero se puso porque la malla fina reventaba con k_máx·Hs ≈ 6;
justo tras doblar son 0,86. La GPU (`GpuHosOcean`) y `FineSea` usan la constante `kWindPointsPerWave`, no el mando.

# El parche 3D conectado al mar (2026-11-05)

`ApicFluid::setInflowColumns` + `LiquidPatch::sampleSea`: el parche lee por su borde la misma cota que se dibuja y se nada
(`sampleWaterLevel`) y su velocidad, y se siembra con esa cota. Sin esponja. `setInflow` a secas solo acepta otro `ApicFluid`.

- **Test `ApicFluidColumnInflow`**: se graba cota y velocidad media en x = 2 m del tanque con pala y se reproduce como borde de un
  tanque cortado ahí, sin pala. Tubo en x = 9,24 m y bolsillo de 0,20 m en Vulkan, 8,79 m y 0,175 m en GL (con pala, 9,21 m y 0,175 m en Vulkan).
- **En el juego** (31,08 / 126,06, `HARUKA_HOS_WIND=15`, logs `build/crashlogs/liquid_sea_*`): sin cuelgues y con el presupuesto de 3 ms el
  parche acaba en 21×21×21 celdas de 0,12 m, 2,5 m de lado, ~3,3 ms de GPU. Borde: horizontal 0,08-0,20 m/s; vertical 0,3-1,1 m/s.
  **No hay rizo**: la ola de pico es de 36,5 m y el parche entero sube y baja con ella.
- Trampa: la vertical por diferencia de cota entre dos frames daba 5,78 m/s, porque la cota del mar llega a saltos. Ahora, ventana de 0,1 s.
  La vertical aún sale 2-3 veces por encima de lo esperado (~0,3 m/s).
- Sin resolver: el fondo del parche es sólido a 1,5 m aunque el mar sea hondo, y una ola larga lo nota como un bajío; el parche se dibuja
  encima del agua de columnas (dos renders), contra la regla, por eso sigue `Liquid=0` por defecto.

## La franja, probada en la costa (2026-11-05)

`LiquidPatch` es ahora una franja periódica de través: largo = media ola de pico (12-60 m), X hacia donde sube el fondo (o con el viento),
ancho = lo que dé el presupuesto (`kBudgetMs` 24, `HARUKA_LIQUID_BUDGET_MS`). `HARUKA_LIQUID_PROBE=<carpeta>` mide el bolsillo de aire sin parar el
frame. Con `HARUKA_HOS_WIND=15`, logs `build/crashlogs/strip_*`:
- **31,0899 / 126,066**: franja de 18,4 m de largo y 128 520 celdas de 0,12 m (4,8 m de ancho) a ~22 ms de GPU, estable. **0 rizos.**
  Calado 8,3 m: el lecho no entra en la franja y el fondo es el falso (1,5 m). Cota en el borde −0,03..+0,04 m frente a rms 0,19 m del mar abierto.
- **31,08 / 126,10**: terreno a +2 m, sin agua: no se crea franja. `[Agua]` da "cota nan" en seco.
- El medidor no ha saltado nunca en el juego: no está comprobado con un rizo de verdad.

## Dónde se pierde la ola camino de la costa (2026-11-05)

`HARUKA_WATER_TRANSECT=<s>` (Planet.cpp): recorrido fijo desde la cámara hacia lo hondo. 31,0899 / 126,066, `HARUKA_HOS_WIND=15`, λp 36,5 m, 4 ventanas de 60 s,
log `build/crashlogs/transect_1105_2134.log`:

| tramo | fondo | celda | peso mar | relax | sd columnas | sd de lo que se dibuja |
|---|---|---|---|---|---|---|
| 0-150 m | 8-11 m | 4,4 m | 0 | **0** | 0,01-0,03 m | 0,03-0,04 m |
| 200-1 200 m | 12-40 m | 17,4 m | 1 | **0** | 0,01-0,10 m | 0,08-0,22 m |
| 1 600-6 400 m | 69-330 m | 70-279 m | 1 | **0** | ≤ 0,01 m | 0,08-0,23 m |

**El traspaso mar → columnas vale 0 en todo el recorrido.** `relaxTarget` pide a la vez kh ≥ 2 (fondo ≥ 11,6 m) y celda ≤ λ/4 (9 m); aquí las celdas de 4,4 m acaban a ~175 m,
con 11 m de fondo, y más allá ya son de 17,4 m: nunca se cumplen las dos. En esa misma frontera el mar deja de dibujarse (peso 1 → 0) y la ola cae de ~0,14 m a ~0,035 m de golpe.
El banco `columns_relax_coast` pasaba porque sus celdas son finas también en lo hondo.

## El traspaso por ms y un dueño por sitio (2026-11-05)

Andoni: "sin anillos hardcodeados solo por ms" y "no quiero dos capas".
- **Presupuesto de las columnas** (`HARUKA_WATER_BUDGET_MS`, por defecto sigue en 1): con 1 ms el lazo está clavado en su suelo (detalle 0,02, gasta 2,14 ms). Con 4 ms (detalle 0,24, ~4 ms) las
  celdas de 4,4 m llegan a 400 m, el traspaso se enciende solo (relax 0,36-0,67 con 14-15 m de fondo) y la ola en columnas pasa de 0,02 a 0,05-0,13 m hasta los 8 m de fondo, sin tocar la física.
  Con 12 ms, celdas finas hasta 600 m; el lazo aún subía a los 240 s (6,6-7,2 ms).
- **Un dueño por sitio** (`PlanetarySystem::setWaterOwner`, `uOwner*` en `terrain_node_water.frag`): dentro de la franja el agua de siempre no se dibuja y la cota que se nada es la de la franja,
  por lectura asíncrona. La franja lee su borde con `sampleWaterLevelOutsideOwner`. Tests `NodeWater` en verde en los dos backends. La velocidad que se nada dentro sigue saliendo de las columnas.
- **Sin rizo**: a 1,23 m de fondo (31,0899 / 126,0716, lecho real dentro de la franja) la velocidad de las columnas es 0,001-0,009 m/s, frente a 0,07-0,18 m/s a 8 m. La cota del borde aún se mueve
  (−0,07..+0,08 m): sale de las lupas sumadas, que no llevan velocidad. Sin comprobar: dónde muere la ola entre 8 y 1,2 m, y si la franja se ve bien (el suelo se transparenta mucho en las capturas; `water_surface.frag` recibe 1,5 m de fondo falso).

## La ola sí llega, y la suma es lo que se ve (2026-11-05)

Presupuesto de columnas por defecto: 4 ms (`columns_lod_loop` ligado al presupuesto, en verde).
- **Corrección**: la ola no muere entre 8 y 1,2 m; aquella medida duró 100 s y la ola tarda ~200 s en cruzar. Desde 1 m de fondo (log `transect_shore_1105_2227`), a los 241 s: sd columnas 0,14-0,20 m a 14-18 m,
  0,06-0,08 m a 5-9 m, 0,04-0,06 m a 1-4 m, y |v| 0,05-0,21 m/s también a 1-1,5 m. Baja a un tercio entre 14 y 6 m, sin explicar; aún podía no estar estacionario.
- **`HARUKA_WATER_ONE_STATE=1`** (un dueño, sin lupas; logs `onestate_*`, 31,0899 / 126,066, 15 m/s): la física de las columnas no cambia (sd 0,12 m en ambos a 8 m), pero **la imagen se queda como una plancha**:
  todo el relieve visible venía de la suma. La ola de 36 m y 12 cm de sd tiene pendiente ~0,02, casi invisible. Por eso sigue apagado.

## Opción A (celdas finas) medida en un test, no en el juego (2026-11-12)

Andoni eligió A para el rizo, "pero el performance tiene que ser decente", y pidió tests reales en vez de pasadas por el juego.
Test de GPU `ColumnsFineCoast` (`haruka_tests_rhi vk ColumnsFineCoast`, log `build/crashlogs/finecoast_1112_2255.log`):
- **Montaje**: el lecho es el del transecto medido (31,0899 / 126,066: de 0,94 m en la orilla a 17,7 m a 1,2 km) en una franja de 1,3 km × 140 m (0,18 km²).
  El mar entra con la regla de `OpenSea::relaxTarget`: JONSWAP de 15 m/s, Hs 0,68 m, λp 36 m. Encima hay viento de 15 m/s.
  El paso es asíncrono y repartido por el pool, como `PlanetWater`, y se mide con los scopes `agua.columnas`.
- **Resultados**, con los 150 últimos s de 300 (CPU medida sin el mar de fuera, `COLUMNS_FINE_NORELAX=1`):

| celda | GPU ms/paso (NH) | GPU ms/frame a 60 fps | CPU ms/paso | Hs a 1 m de fondo | \|u\| rms a 1 m | pendiente rms a 1 m | rompen |
|---|---|---|---|---|---|---|---|
| 4,3 m | 2,56 (2,04) | 0,43 | 1,1 | 0,276 m | 0,11 m/s | 0,015 | 0 |
| 2,2 m | 7,44 (6,08) | 1,24 | 2,5 | 0,262 m | 0,17 m/s | 0,022 | 0 |
| 1,1 m | 27,8 (22,1) | 4,64 | 8,5 | 0,320 m | 0,23 m/s | 0,035 | 0 |

- **La altura de la ola en la orilla casi no depende de la celda**. Pasa de 0,68 m mar adentro a ~0,4 m a 8 m de fondo y a 0,3 m a 1 m (H/h 0,3, lejos de romper).
  Las celdas finas doblan la velocidad y la pendiente, pero **con ningún tamaño hay rotura ni rizo**: lo que falta es mar que entre en las columnas, no resolución.
- **Coste**: el NH es el 75-80 % de la GPU. A 1 m, solo 0,18 km² ya gastan más que todo el presupuesto del agua (4 ms). A 2 m cabe.
- **CPU**: `refreshGusts` (Phillips) evalúa por celda octavas de ruido hasta 2 celdas, aunque `phillips` sea 0, cada ~0,19 s.
  A 1 m eran 25 ms en serie, unos 5 con el pool. Es lo más caro de la CPU del paso fino.
- **Dónde se pierde la ola** (mismo test, celda de 2 m, una sola ola de λ 36 m y Hs 0,68 m con `COLUMNS_FINE_MONO=36`):
  - Con todo encendido: 0,68 m a 14 m de fondo, 0,51 a 8, 0,41 a 4 y 0,28 a 1. La teoría lineal (asomeramiento) da ~0,75 a 1 m.
  - Sin rozamiento, sin viento, con `HARUKA_NH_SKIP=0` o con la tolerancia NH a 1e-8: igual.
  - **Sin advección**: 0,68 / 0,57 / 0,58 / **0,65** m.
  - **La causa es la advección del momento**: toma la velocidad de la celda de aguas arriba (primer orden), con una viscosidad numérica ν ≈ |u|·dx/2 ≈ 0,15 m²/s.
    En los ~300 s que tarda en cruzar, deja la ola en ~0,3 de su amplitud. Es la caída "a un tercio entre 14 y 6 m" que se vio en el juego.
  - Una ola de λ 20 m muere entera (0,54 → 0,02 m) en los 160 m entre 14 y 11 m de fondo: kh 3,6-4,4, fuera de lo que vale una capa.

## 2026-11-27 — `ApicFluidCalmFoam` cerrado (sale del TODO)

La fila que había:

| `ApicFluidCalmFoam` tras las celdas cortadas (22-11) | "37×1 m, mar de fondo 20 cm" rompe en x 31-35 m (H/h ≈ 0,9, Weggel 0,91); "burbujas antes del vuelco" 8-9 = el tubo en x 41,0 m t 10,20 s (carrera con el detector, 10,2 vs 10,3 s) | Antes no rompía porque el agua veía la playa a ESCALONES de celda (celda con el centro bajo el lecho = sólido entero) y eso frenaba la ola. ¿Ola marginal más pequeña y el detector cuenta el tubo como vuelco? Dejado como está. ¿Los escalones que se ven en la playa del juego eran esto (agua) o el terreno? |

Cerrado (Andoni 27-11: "haz el uno"): el caso marginal "37×1 m, mar de fondo 20 cm" rompía de verdad (Weggel) desde las celdas cortadas → pasa a 12 cm (H 0,24; ~70 % de Weggel en el fondo de 0,61 m): 0 espuma en 5/5. El tubo antes del vuelco: `runRollo` da por vuelco el aire con agua encima POR ENCIMA del reposo en el campo dibujado (el labio), y prohíbe solo el aire atrapado por debajo del reposo. Rompiente 3/3.

# Archivo del TODO, agua hasta el 27-11 — la sección 1 tal cual (antes de quitar la franja y las columnas)

## (TODO §1) Agua: un solo fluido — hasta el 2026-11-27

- [ ] **20-11 AGUA FINA EN TODAS PARTES (sin columnas)** — decidido con Andoni: el APIC adaptativo sustituye a `WaterColumns`;
  celdas de 12 cm (rompiente, cuerpos, orilla) a 2 m (mar tranquilo), 5 niveles ×2; presupuesto 5 ms de GPU en High (la
  calidad escala desde ahí). Medido: `ApicFluidCost` 37×15 m = 30,6 ms (con masa adaptativa) ≈ 37-42 ns/celda; uniforme a 12 cm
  no cabe ni de lejos. PASO 1 (en curso): VERTICAL + BLOQUES. (a) test `ApicFluidTallCell`: tanque hondo con ola conocida, misma
  ola (altura, fase, energía a 60 s) con celdas altas que uniforme, a una fracción del coste; (b) REJILLA DE CELDAS ALTAS
  restringida (Chentanez y Müller 2011): por columna una banda de N celdas finas alrededor de la superficie (con partículas) y
  UNA celda alta del lecho a la banda (sin partículas, velocidad lineal en vertical); presión y multigrid con su esténcil; la
  banda sigue a la superficie. En mar de 20 m: ~170 → ~17 celdas por columna. (c) BLOQUES dispersos (no guardar aire ni lecho).
  PASO 2: niveles horizontales (12 cm → 2 m) por física (rotura, pendiente, cuerpos, λ local), paso de tiempo por nivel.
  HECHO 20-11 (fase 1a): `Config::tallCellBand` (`APIC_TALL`): suelo de la banda por columna, celdas SOLO REJILLA debajo (sin
  partículas, agua, guardan la velocidad proyectada; `nodeRho`/`deepFill`: la densidad del agua llena, nadie ve el suelo); el
  suelo SE MUEVE (Andoni: "todo tiene que ser móvil"): superficie lenta, sube en `P_ETA`, baja en `P_EMIT` sembrando la fila
  entera (reserva atómica: sembrar a medias vaciaba la banda). `ApicFluidTallCell` (16 m, ola de 8 m, banda 48): ola 3 % en 20 s,
  dibujo dentro del ruido entre dos uniformes, energía 2× mejor (la uniforme amortigua), partículas 8 %; COSTE 59 % — la presión
  y el multigrid recorren todo el array. Descartado: fondo falso bajo la banda (`APIC_TALL_SOLID`, rms 7,4 %). Masa adaptativa
  pesada: sustituida (grumos de densidad → burbujas dibujadas en calma). SIGUIENTE: compactar el dominio de la presión (celda alta
  colapsada, 2 incógnitas por columna; o bloques que no se lanzan). 20-11 PROBADA la celda alta colapsada con UNA presión por
  columna (lecho < 0 = la columna sigue debajo de la rejilla; `P_TALL`, Dirichlet a dx/2 + H/2 para la fila 0; test
  `ApicFluidTallCell` con `APIC_TALL_LAYER=85`): la ola de los primeros segundos igual (rms 5,6 %) pero SE APAGA (energía 0,08 de
  la uniforme a 60 s), coste 68 %. Causa: una sola muestra en el centro (a 5 m) da mal la vertical de la cara de arriba (la
  presión de la ola decae en λ/2π, no lineal en H/2) y la capa 2D no converge con 8 rojo-negro. SIGUIENTE: dos muestras por celda
  alta (Chentanez: arriba, a una celda de la banda, y abajo, lineal) + multigrid 2D para la capa; y con la banda de la fase 1a.
  20-11 HECHAS las DOS MUESTRAS (Galerkin de la columna virtual sobre presión lineal, sumatorios en forma cerrada, 2×2 por columna;
  `APIC_TALL_SWEEPS`). Arreglado el ARRANQUE (presión de la rejilla hidrostática si hay celdas altas: en calma −2 mm, la uniforme
  −8,6) y el relleno con crédito de la fila de abajo. Con ola: los primeros 15-20 s iguales (rms 5,7-6,6 %), pero la ENERGÍA cae
  después (0,03-0,19 de la uniforme a 60 s), peor con más pasadas → pérdida sistemática, no convergencia. SIGUIENTE: la energía en
  el tiempo y las velocidades de la capa; luego multigrid 2D y juntarla con la banda (partículas ~8 %); coste ahora 69 %.
  20-11 RESUELTO lo de la energía: era la MEDIDA (ola estacionaria: su varianza va de máxima a ~0 dos veces por periodo; en un
  instante no dice nada). El test mide ahora la envolvente, el ruido entre dos uniformes, la ola sin el nivel medio, el nivel medio
  y el PERIODO contra Airy. Con la capa convergida (60 pasadas): periodo +0,6 % (uniforme +0,8 %), se hunde menos, energía 0,98,
  dibujo dentro del ruido → igual o mejor; con 4 pasadas no (energía 0,84). Falta solo CONVERGER barato: multigrid 2D de la capa
  (bloque 2×2 por columna con acoplamientos cruzados: no cabe en el esténcil de 7 puntos de `GpuGridMultigrid`).
  20-11 la corrección BAROTRÓPICA (multigrid 2D nx×1×nz de la presión media de cada columna, `P_TALL` 4/5, `APIC_TALL_MG`)
  VACÍA el agua — las cuentas cuadran, falta depurar la integración; APAGADA. De serie 8 pasadas rojo-negro: ola 2,8 %, periodo
  como la uniforme, se hunde menos (−7,8 cm contra −12), energía 1,09, dibujo 27 nodos (el límite depende del ruido entre dos
  uniformes, 6-14: medir con más corridas); coste 71 %. SIGUIENTE: juntar la capa con la banda de la fase 1a (partículas ~8 %).
  20-11 PASO 1 VERTICAL HECHO: capa colapsada + banda móvil juntas, `ApicFluidTallCell` 9/9 (banda 24): ola 1,7 %, periodo como
  la uniforme, se hunde menos, energía 1,02, dibujo dentro del ruido, partículas ~12 %, COSTE 21 % en un tanque ancho (67×64
  columnas: 41,5 → 8,75 ms; en el estrecho manda el coste fijo de los dispatches). La rejilla tiene que llegar a ~λ/2 bajo la
  superficie (con 2,9 m la ola se aparta un 14 %). PENDIENTE: el fondo de la rejilla (techo de la capa) aún es fijo — que se mueva
  y se dimensione por λ ("todo móvil"); depurar el multigrid barotrópico (dominios de km); bloques dispersos; llevarlo a
  `LiquidPatch` (apagado hasta pasar la regresión); paso 2, niveles horizontales.
  20-11 tarde, BLOQUES DISPERSOS del multigrid (máscara por grupo de 128 celdas y nivel, `HARUKA_MG_SPARSE=1`): ARREGLADO — el
  bloque del gradiente conjugado (`op >= OP_PCG_INIT1`) se tragaba OP_MASK_CLEAR/OP_MASK0 (13/14) → máscara del nivel 0 vacía, no
  se suavizaba nada. Ahora `GridMultigrid` 19/19 en VK y GL con residuos IDÉNTICOS ON/OFF (V-ciclo y MGPCG). Pero el ahorro medido
  es nulo (`ApicFluidCost` con `APIC_MG=2`: 35,64 → 35,60 ms, ruido): las celdas d = 0 ya salían al momento y el MG aquí lo pagan
  los dispatches. Sigue APAGADO de serie. Lo que de verdad hace falta para km es NO GUARDAR ni despachar los bloques vacíos
  (memoria + lista de bloques activos), no saltarlos dentro de un dispatch denso.
  20-11 noche, `ApicFluidNested` REHECHO (Andoni: sí al modo que conserva y al test nuevo) → 6/7. Playa de verdad (línea de agua
  ~30 m, solo se fuerza el extremo de mar), z ancho (48), 2 referencias (ruido), 5 estaciones sin media, nivel aparte, los tres en
  modo que conserva + `LevelLoop` del juego. Pasan: feed exacto (contra la CPU), fino MEJOR que el grueso (33 % frente a 61 %; en la
  orilla el grueso queda seco), nivel a +0,3 cm, sin burbujas, COSTE 65 %. Falla "≤ 2× ruido" (ruido 4-6 %, el fino 33 %).
  Medido por qué: (1) EL BORDE estropea la ola, más cuanto más ancha la banda — con la fuente PERFECTA (otra referencia,
  `APIC_NEST_FEEDREF=1`) banda 4 m → 22 %, 1,5 m → 20-22 %, 0,5 m → 9,9 % (de serie ahora 0,5), 0,25 m → 11,5 %. Afecta a TODO
  borde abierto (la franja del juego también: su banda de mar es de metros). (2) El feed daba la u de SUPERFICIE a columnas que la
  ponen igual en toda la columna → ahora la MEDIA (28 → 22 % con fuente perfecta, nivel +1 → +0,4 cm; A/B `APIC_NEST_UMEAN=0`).
  (3) La fuente 3D (`setInflow`) ya admite una fuente CON PAREDES (el grueso): `APIC_NEST_SRC=1`, mismo resultado que columnas; y no
  apaga ya `inRate` (remuestreo/celdas altas). (4) Empezar el fino antes NO ayuda (6,2 m → 39 %, 9,4 → 36 %, 12,5 → 33 %): la ola
  ya sale distinta de la banda de mar del GRUESO (5,5 m a 24 cm). SIGUIENTE: por qué la banda deforma con fuente perfecta
  (hipótesis: se mezcla solo v de la partícula, no su C de APIC; o el objetivo va un paso por delante con el subpaso); luego la
  banda de mar del grueso y la de la franja del juego. Diagnóstico: `APIC_NEST_CSV`, `_BAND`, `_LEVEL=0`, `_T`, `_NZ`, `_X0`,
  `_FEEDREF`, `_SRC`, `_UMEAN`, `_X1`.
  20-11 noche, LA BANDA (por qué deforma con fuente perfecta): (1) con borde de presión (modo 8) la banda lleva la VERTICAL a 0 —
  eso daba la dependencia del ancho: imponiendo la de la fuente (`APIC_BAND_VY=1`) 0,5/1,5/4 m → 11/12/14 % (antes 10/20/22 %).
  Pero en el caso REAL con banda 0,5 m empeora (33,6 % ×2 → 38 % ×2) → de serie sigue a 0; banda estrecha (0,5 m) es el arreglo.
  (2) Sin la presión fantasma (`APIC_NO_GHOST=1`): peor (11,5 → 15,9 %) → se queda. (3) El fino ahora llega a tierra seca (x1 = 37 m,
  `APIC_NEST_X1`; coste 70 %); no era la pared del lavado (27 m sigue en ~29 % con fuente perfecta). Lo que queda con fuente perfecta:
  armónicos +5-10 % de amplitud, fase ±3°, en las hondas 8-9 % (ruido 3 %). Lo que queda en el caso real (34 %) es del GRUESO: a
  0,24 m la ola de 10 cm es sub-celda (a/dx 0,4) y H2/H3 llegan desfasados 25-40° al fino; el fino no lo puede deshacer.
  SIGUIENTE (decidir): criterio físico de dónde puede acabar el grueso (que resuelva la ola: a/dx_grueso, no lineal) y un test donde
  el grueso resuelva la ola en el borde del fino; estrechar la banda de mar de la franja del juego (medir con CalmFoam/GameLevel).

  20-11 NOCHE, LOS 18 PUNTOS DE SEGUIDO (Andoni: "solo compila y después mira": NADA EJECUTADO; todo compila, Survival incluido).
  Opción b (sin columnas, niveles hasta el horizonte) con WaterColumns INTACTO y la ruta nueva APAGADA (`HARUKA_WATER_LEVELS=1`);
  autoridad en red = estado del mar (`PlanetarySystem::setWaterAuthoritySeaState`, la pone la app con DGS conectado).
  Hecho: `LiquidLevels` (criterio por física, planificador, presupuesto, subciclado, alimentación 3D, retorno y siembra con
  `ApicFluid::relaxTo`/`fluid_relax_to.comp`, lazos de nivel, fondo móvil) · `SubcellSea` + `lib/subcell_sea.glsl` (normal del agua)
  · agujeros de dueño y curvatura r²/2R en el dibujo · marea (`setBodyAccel`, `tideAccelAt`) · RHI `dispatchIndirect` + bloques
  dispersos de verdad en el multigrid · determinismo (hashes por posición, `posKey`) · remuestreo que conserva DE SERIE, fuera la
  masa adaptativa y `APIC_TALL_SOLID` · banda de la franja 4 celdas · `LiquidSea` (mundo) · `OpenSea::swellSpectrumAt`.
  Arreglado en la revisión: `shiftGrid` cerraba el frame del juego (graba en el de quien llama; filas en `uPass.z`).
  Tests ESCRITOS sin correr: GPU `ApicFluidCoarseSwell`, `ApicFluidTideTilt`, `ApicFluidDeterministic`, `LiquidLevels3`,
  `LiquidLevelsMove`, `GridMultigridSparse`; CPU `liquid_levels_{criterion,plan,time,budget,curvature}`, `tide_accel`,
  `subcell_sea_complement`. PENDIENTE: correrlos (y la regresión: el remuestreo de serie cambió); cupos atómicos del remuestreo
  (determinismo completo); ríos solo por el borde de la raíz; probar `HARUKA_WATER_LEVELS=1` en el juego.
  20-11 madrugada, CORRIDOS los tests nuevos. CPU 7/7 (4 fallos eran del test: P₃ de la marea, tope de 64 subpasos, peticiones
  pegadas al borde). GPU: `GridMultigridSparse` 4/4 (bit a bit), `ApicFluidTideTilt` 2/2 (−1 %). `ApicFluidDeterministic` FALLA
  (2464/2464 columnas, peor 2,8 cm: los cupos atómicos del remuestreo). `ApicFluidCoarseSwell` 4/8: 2 m periodo +2,1 %, amplitud
  105 %, pero nivel −0,40 m (masa −1,4 %: fuga en el suelo de la banda con el modo que conserva); 8 m periodo +10,8 %, amplitud 64 %,
  nivel −1,9 m → la opción b NO está demostrada a 8 m. `LiquidLevelsMove` 1/3: nace −3,8 cm (asentamiento de lo recién sembrado; el
  criterio de forma hijo = padre está mal planteado: el padre de 0,48 m no resuelve la ola). `LiquidLevels3` 3/6: raíz sola 211 %,
  tres niveles 137 %, raíz −15 cm: la raíz de 0,48 m NO resuelve una ola de 10 cm (por el propio criterio pide ≤ 0,22 m): rehacer el
  test con la raíz resolviendo la ola (Froude ×4: 6 m de fondo, ola de 0,4 m).
  ARREGLADO al correrlos: (1) `P_DIV` comprimía las celdas cuya densidad VE un borde en diagonal/2.ª fila (agua poco honda para la
  celda, suelo de la banda) y el lazo del modo que conserva vaciaba el nivel (−6,8 m → −0,4 m); las solo-rejilla ya no se corrigen;
  la medida de compresión, solo en celdas que no ven bordes. (2) El modo que conserva DE SERIE se VOLVIÓ ATRÁS (`TallCell` 10 → 8;
  con él atrás 10/10, `Still` 5/5, `MassConserved` 3/3); `LiquidLevels` lo pide por nivel. Diagnóstico: `SWELL_GRID`, `SWELL_LOOP`,
  `SWELL_ONLY2`, `MOVE_TRACE`.
  20-11 madrugada, EL ERROR DE PERIODO DE LOS NIVELES GRUESOS, BAJADO (Andoni: "bajar el error", no endurecer a 80 celdas/λ).
  Causa: la superficie que ve la PRESIÓN, φ = (0,5 − ρ)·dx interpolado entre centros, responde NO lineal al movimiento real dentro de la
  celda (a/dx 0,5) → fuerza recuperadora floja. Arreglo: φ = −inversa exacta de la densidad de celda de una superficie plana
  (`densityStepInv`, acumulada de la B-spline media de sus dos filas de nodos), solo en 0,1 < ρ < 0,9 (en las colas su pendiente
  amplificaba ruido). `ApicFluidCoarseSwell` (40 celdas/λ, celdas altas): 2 m +4,3 % → +1,3 %, amplitud 81 %; 8 m +10,8 % → +1,4 %,
  amplitud 80 %. Descartado midiendo: el paso de tiempo, la convergencia de la presión (APIC_MG=10, 60 it), la superficie por distancia
  (+72 %). Con celdas altas, la ganancia de compresión fija del modo que conserva realimentaba la ola (periodos −46 % … +3 %): en
  `LiquidLevels` con celdas altas `compressionGain` = 0 (el nivel lo lleva la válvula del borde). Regresión: Still 5/5, Surface 5/5,
  MassConserved 3/3, TallCell 10/10, MatchesSea 7/7. A/B nuevo `APIC_RK2=1` (avance de segundo orden: periodo +0,5 % mejor,
  hundimiento −30 %; apagado). SIGUE ABIERTO: el nivel en el tanque cerrado (−0,38 a a 2 m, −0,27 a a 8 m): deriva de compresión
  por paso (×8 menor con dt/4); en un nivel abierto la sostendría la válvula — falta un test con borde abierto.
  21-11, `LiquidLevels3` REHECHO (playa ×3 por Froude: la raíz de 0,48 m cumple el criterio en lo hondo; 2.ª referencia = ruido):
  sigue mal (raíz sola 89 %, tres niveles 81 % en lo hondo; 150 ms). Causa medida: la RAÍZ y la referencia GENERAN olas distintas con la
  misma banda. Banco nuevo `ApicFluidWaveMaker` (fondo plano, ola progresiva analítica, forzada en los dos extremos): con banda de 4
  celdas, estacionaria R ≈ 0,3 a TODAS las celdas — la banda de salida RADIA lo que no casa (no es reflexión: llega antes de lo que
  tardaría). ARREGLADO: (1) banda de la raíz de ~2λ (`LiquidLevels::Config::rootBandM`, `LiquidSea` 2·λp); (2) con columnas la banda
  impone la VERTICAL de la fuente (a 0 frenaba la ola: 80 %); (3) a las columnas va la u MEDIA de la columna (con la de superficie,
  +16 % de caudal con kh 0,69) y la vertical de superficie (∂η/∂t; `LiquidSea` del ritmo de la cota). `ApicFluidWaveMaker`: 0,48 m
  89-99 %, 0,24 m 91-100 %, 0,12 m 96-102 %, fases ≤ 7° (antes 67-162 %). Las bandas de HIJOS siguen estrechas (fuente completa).
  Regresión: Still, MassConserved, MatchesSea, TallCell enteros; GameLevel 3 fallos = los de siempre (14-11). PENDIENTE: `LiquidPatch`
  pasa la u de SUPERFICIE a las columnas (Q·k/tanh kh) — revisar; `LiquidLevels3` con banda de raíz ancha (su raíz de 11,5 m de
  través no cabe: rehacer su geometría); el coste (150 ms).
  Multijugador: decide el ESTADO DEL MAR (función pura del
  reloj, CPU, servidor y clientes); el agua fina es del cliente, alimentada por él (borde de presión); servidores con GPU.

Las reglas de Andoni:
- Un solo líquido, con un render y una colisión.
- Las olas **salen de la física**: no hay olas escritas a mano ni capas.
- Se ve igual de cerca que desde la órbita.
- Se reparte por física, no por distancia.

Todo esto está sin commit.

**Cómo encenderla en el juego**: `HARUKA_WATER_COLUMNS=1 HARUKA_WATER_GPU=1 HARUKA_WATER_HOS=1`. Sin esas
variables corre el agua vieja de Gerstner.
- El estado arrancado del mar está en `bakes/hos_sea.bin`. Hay **dos copias**: `haruka-cpp/bakes` y
  `Survival/build/bin/bakes`. También se puede pasar con `HARUKA_HOS_STATE`.

| pieza | qué es | [→ archivo] |
|---|---|---|
| `WaterColumns` + `PlanetWater` | Columnas no hidrostáticas en todo el planeta: marea, costa, ríos y rotura en la playa. Paso en la GPU, ~0,8 ms/frame. | [→ Nivel de COLUMNAS], punto 5 y 6 |
| `HosOcean` + `GpuHosOcean` | Mar hondo HOS M=3 en la GPU. Viento de Plant 1982 y rotura en agua honda. | [→ HOS EN EL JUEGO] H1-H5 |
| `OpenSea` | **Un solo mar vivo con memoria**: viento real junto a la cámara, el trozo se dobla al crecer, validez k·Hs ≤ 2 y repetición del pasado al llegar. | [→ UN MAR VIVO CON MEMORIA] |
| `FineSea` + `SeaLadder` | "Lupas" del mismo fluido encima del grueso. Llegan hasta unos 10 cm. | punto 6, F1-F4 |
| `ApicFluid` | APIC 3D cerca, para barriles. En el juego está apagado (`Liquid=0`). | [→ Abierto en el solver] |

**Ahora (2026-11-04)**
- [ ] **Arranque del mar con la ley de Plant: TERMINADO** (04-11, 21:40). Resultado en `build/bakes/hos_sea_n256plant.{log,bin}`.
  - En g·t/U 20 000: Hs 0,832 m frente a 1,148 observado (**−28 %**) y λp 29 m frente a 38,5 (−24 %). Aun así
    supera al de Jeffreys que se sirve hoy (−64 %).
  - **Lo pierde al doblar el trozo, y solo entonces**:
    - Antes de doblar va con lo observado: +8 % en 3 750 y −0,8 % en 12 250.
    - Tras doblar a 326 m y a 652 m, Hs **baja** (0,355 → 0,308 y 0,803 → 0,69) y luego crece a la mitad de ritmo.
    - En cada doblado solo se va un 0,2-0,4 % de la energía, y la "cola" salta de 0,08 a 0,8.
  - **Causas medidas (05-11), dos y distintas** [→ Doblado del trozo: qué pierde el mar, en HISTORIAL]:
    - La **caída** es de `tailSink`: actúa por índice de malla y doblar duplica el índice de cada ola. Sin sumidero, Hs no cae.
    - El **crecimiento lento** es del corte del viento: tras doblar, el pico queda justo en `kWindPointsPerWave` = 8.
  - **Decidir**: ¿se instala ya (mejor que el actual) o se relanza con el arreglo? Candidato: corte de viento en
    4 puntos con el sumidero puesto, −5 % en g·t/U 4 750, pero solo probado 1 250 unidades y λp sale larga.
    Se puede seguir desde `build/bakes/hos_predouble_3500.bin` (~2,5 h de CPU).
**Decisiones de Andoni pendientes**
- [ ] **Horizonte del pasado que se repite** al llegar. Con 6 h, la carga dura 65 s de juego. Se ajusta con
  `HARUKA_SEA_REPLAY_H`, `_N` y `_SUBSTEPS`.
- [ ] **La racha del clima es global**: ±25 % que salta cada ~3 s en todo el planeta a la vez.
  - No es física: la turbulencia es local.
  - Ya llega a la física del mar (3,6 → 5,2 m/s en 5 s).
- [x] **14-11 MAR NUEVO INSTALADO por defecto** (Andoni: "instala el mar de manera definitiva"): columnas + paso en
  GPU + HOS encendidos sin variables (`=0` solo para comparar); bake de Plant (`hos_sea_n256plant`) servido en las
  dos copias (las de Jeffreys guardadas como `hos_sea_jeffreys_antes_plant.bin`). La repetición del pasado se acota a
  `OpenSea::kReplayWallS` = 60 s de carga (con calma no acababa nunca: 52 ms/frame); al día, frame 24 ms = agua vieja.
- [ ] **14-11 MAR DE FONDO ACOPLADO** (`World/Water/PlanetSwell` + `Physics/Fluid/SwellForcing`, tests `planet_swell`,
  `swell_forcing`): oleaje del planeta (5°, arranque de 4 días en 11 s de fondo), el trozo HOS se dobla hasta que
  caben 6 olas de pico, el mar que ya había llegado entra como estado y luego como tasas por ola (solo lo que falta en
  la banda; tasas de la GPU resubidas cada frame: el buffer Dynamic las perdía 2 de cada 3 frames). En la costa de
  31° N: Hs 0,4 m, T 6,8 s, ola de 73 m, rms junto a la cámara 0,16-0,23 m. FALTA: verlo de lejos (desde lo alto el
  mar lejano sale liso: medir el dibujo a distancia); el oleaje durante la repetición del pasado.
- [x] **14-11 BANCO DE ROMPIENTE** (`haruka_tests_rhi all ApicFluidRollo`, Andoni: ola artificial SOLO en el test): una
  solitaria analítica H/h 0,4 entra por el borde (el camino de columnas del juego) en una playa 1:15, a tres escalas de
  Froude (olas de 0,5 / 5 / 20 m). Teoría: índice de Grilli et al. 1997 para solitarias en pendiente (Hb/hb 2,35 con
  S0 0,16, VOLUTA); ⚠️ no McCowan 0,78 (fondo plano: con él el banco acusaba al líquido de romper tarde). Medido en GL y
  VK, igual a las tres escalas: primer vuelco a +4,7 % de la playa del punto teórico, tubo en la orilla; la ola pequeña
  no vuelca. Imágenes y películas en `build/crashlogs/{gl,vk}_rollo_*`. El líquido 3D sabe romper: lo que falta en el
  juego es que le llegue mar (el mar de fondo es de 0,4 m) y que `LiquidPatch` cueste ~5 ms.
- [x] **14-11 MÁS MAR EN LA COSTA (el clima)**: `WeatherSystem` con 80 REMOLINOS SINÓPTICOS (altas y bajas de
  750-1 900 km, 2-5 días, viajan con el zonal; solo viento, sin nube) y fronteras de célula que ONDULAN ±8° (ondas
  planetarias, 12 días). Test `weather_wind_climate`: media 5,83 → 6,62 m/s (Tierra ~7), franja 20-40° 6,7 m/s, calma
  de 30° el 14,5 % del tiempo (nueva comprobación). `planet_swell`: costa de 31° N viento 0,8 → 4,7 m/s y mar de fondo
  Hs 0,37 → 0,99 m (T 7,5 s); Hs media del océano 2,67 m (Tierra ~2,5). COSTE: 95 → ~148 ns por muestra de viento
  (cubo de celdas de remolinos, sin trigonometría en la ondulación, cuerda en vez de acos; era 300 sin eso).
- [ ] **Sale LISO en la costa de 31° N** (Andoni 14-11 "no hay ni olas ni oleaje"): viento 0,8-1,1 m/s ahí porque la
  franja de 30° es donde el zonal cruza cero y el clima no tiene remolinos (Tierra: ~4-5 m/s), y el MAR DE FONDO de
  `SpectralOcean` no está acoplado. Siguiente: acoplar el mar de fondo; variabilidad sinóptica en la franja de calmas.
- [ ] **El viento del clima es flojo**: media de 3,5 m/s, cuando sobre el mar de la Tierra es ~7 m/s.
  Se toca en `kFrontWindMS` y en el zonal de 5,5. Con el viento de hoy, el mar sale pequeño (rms ~1 cm).

**Física que falta**
- [ ] **Mar de fondo que viaja**: no se modela el oleaje que llega de temporales lejanos. Solo hay memoria local.
- [ ] **Espuma desde la física**: resaltos y roturas de columnas y de HOS. Hoy es 0.
- [ ] **H5: acople HOS ↔ columnas en la costa** (kh < 3).
- [ ] **Columnas: Jeffreys (U − c) con la c de cada celda**.
- [ ] **`advect` sigue con Perot** en las fronteras de nivel, sin la corrección de mínimos cuadrados.
- [ ] **Lo fino cerca (punto 9)**: la celda mínima es de 4 m. Los rizos y los tubos los pondrá `ApicFluid`
  acoplado en su borde. La capa capilar, por debajo de 10 cm, va para más adelante.
- [ ] **Rizo en el juego** [→ El parche 3D conectado al mar, en HISTORIAL]: el parche ya lee el mar por el borde y el tubo sale sin pala en el banco,
  y la franja (18 m × ~5 m, ~22 ms) corre estable en la costa, pero **0 rizos**: a 8 m de calado la cota apenas se mueve (±4 cm frente a rms 19 cm mar adentro).
  Las columnas ya gastan 4 ms y la ola llega a 1 m de fondo, pero con Hs ~0,2 m y celdas de 0,12 m la franja no puede resolver un tubo [→ La ola sí llega].
  **Decidir** qué hacer con la suma: sin lupas (`HARUKA_WATER_ONE_STATE=1`) el mar se ve como una plancha.
  Andoni eligió A (celdas finas). Medido el 12-11 en el test `ColumnsFineCoast` [→ Opción A medida en un test]:
  - 2 m cabe (1,2 ms/frame en 0,18 km²); 1 m no (4,6 ms solo eso).
  - A 1 m de fondo la ola llega con Hs ~0,3 m con cualquier celda y no rompe: falta mar que entre, no resolución.
  - `refreshGusts` es lo más caro de la CPU con celda fina.
  - **La ola la pierde la advección** (aguas arriba, de primer orden): sin ella llegan 0,65 m a 1 m de fondo; con ella, 0,28.
    En curso (13-11, sin commit): MUSCL + van Leer en CPU y GPU → 0,41 m (celda de 2 m), 0,53 m (1 m).
    **`columns_runup` caso 3 (rompe, sin frente hidrostático) se hace INESTABLE**: a t≈46 s el CFL baja a
    h≈6·10⁻⁶ s (velocidades ~10⁵ m/s) y no acaba. Los demás `columns_*` en verde (13-11, con un juego abierto:
    sin medir coste). Falta: arreglar eso, `columns_cost_awake`, paridad `ColumnsGpuStep`, HISTORIAL.
    14-11 causa del cuelgue del caso 3: la rama de "extremo suave" (no TVD) de `vanLeerHalf`; sin ella acaba, pero el
    caso 2 remonta +17,5 % (límite 15) y la cresta junto a la orilla queda en 1,12 H (pide < 1; sin MUSCL 0,86). Con
    primer orden en las celdas que rompen: 0,91 H pero remonte +23 %. Falta elegir esquema (CPU y GPU a la vez).
    14-11 coste CPU: el MUSCL casi doblaba el paso con el mar movido (35,7 → 61,5 ns/tubería); ahora pendientes una vez
    por tesela (`tileSlopes`, vectorizado), MISMOS bits: 35,5. `columns_cost_awake` 26,1 (límite 25): medir en máquina libre.
  La franja ya es dueña de su sitio (sin dos renders); falta el fondo falso, su borde lateral y comprobar cómo se ve.
- [ ] **19-11 LA FRANJA SE HUNDE ~5 cm A LOS ~2 MIN y el lazo del nivel se SATURA** (`LevelLoop`, `gainMax` 0,02). Reproducido
  4/4 en el juego (`AUTOTEST_OLAS=0 tools/autotest_burbujas.py con`) y en el test nuevo **`ApicFluidGameLevel`** (GPU, la franja
  ensanchada del juego 308×21×17 de 0,12 m, 240 s; casos agua quieta / Airy con velocidad / cota sin velocidad como el juego;
  `APIC_LEVEL_CASE`, `APIC_LEVEL_T`, `APIC_GAIN_MAX`). CAUSA medida: el REMUESTREO quita agua comprimida (el PI de `P_THIN` mira
  las celdas hondas, algo apiñadas por el residuo de la presión) → masa perdida (agua quieta: −2,8 % de partículas, −2,5 cm a
  los 170 s; sin remuestreo ±4 mm). Y la banda de entrada fija la velocidad a la del mar: hace de pared para el caudal neto, lo
  perdido no vuelve. HECHO: presupuesto del remuestreo (`P_THIN` solo quita lo que `P_EMIT` añadió, `uStats.w`), encendido por
  `LevelLoop` cuando el nivel baja > 5 mm (`Config::thinBudget`, `LevelLoop::drive`; `APIC_THIN_BUDGET=0|1` A/B). Siempre
  encendido rompía `SeaTile` (rebrote 8-24×), `CalmFoam` (5 fallos) y `MatchesSea` +8,6 % partículas: quitar sin tope es lo que
  borra el relieve congelado. Gobernado por el lazo: los 9 de regresión en verde (MatchesSea +1,95 %, SeaTile, CalmFoam 48,
  FollowsSea, Body, GameSolitary, Rollo, SortIntegrity, P2GExact); `GameLevel` agua quieta OK (peor 9 mm).
  ABIERTO: CON OLAS aún baja −2/−3 cm con la ganancia saturada (antes −3,5/−4,7). El estado estable con olas pide MÁS partículas
  que al principio (presupuesto siempre encendido: nivel bien con +8 %): agua comprimida que `densityGain` ≤ 0,02 no deshace.
  Probado y peor: error filtrado τ 5 s para el presupuesto (−5,9 cm, ±10 000 partículas); `gainMax` 0,04 (oscila −2 → +4,4 cm,
  +25 000 partículas en 30 s y vuelta: el borde, el remuestreo y la ganancia se pelean). Siguiente: medir cada fuente de masa por
  paso (emisión del borde, remuestreo añade/quita, salidas) en `GameLevel` antes de tocar nada más.
  MEDIDO 19-11 (`ApicFluid::readMassCounters`, contadores `uMass` en el buffer State; `GameLevel` los imprime cada 10 s): con
  olas NO es compresión, FALTA masa (−1,8 % de partículas = −2 cm). Cada 10 s: el borde mete +6 400 y saca −5 000 (bombeo neto
  +1 000/+1 500); el remuestreo trasiega 10 000-30 000 en cada sentido y, cuando el presupuesto se suelta (error > 0 un instante,
  las olas lo hacen saltar ±1 cm), se come 4 000-6 000 de golpe. Probado un RELLENO PROPORCIONAL (`Config::massRate`, permisos por
  paso en `uForce.y`/`uStats.z`, rellena celdas de dentro bajo 7/8): con el presupuesto siempre puesto `GameLevel` 6/6 (peor
  1,9 cm, sin saturar) pero `CalmFoam` 37×1 m con mar de fondo de 20 cm: 17 columnas de espuma y una gota a 2,5 m/s (4 fallos);
  todo-o-nada con umbrales oscila ±6 % de partículas; con el error filtrado, peor en los dos. CONFLICTO: quitar donde se apiña es
  lo que evita los tirones de presión (espuma, gotas, relieve congelado) y es también lo que pierde masa. De serie queda el
  presupuesto gobernado por el nivel (sin regresiones; con olas −2/−3 cm); el relleno, A/B con `APIC_MASS_GAIN=1`.
  Siguiente idea (sin probar): el apiñamiento viene de la compresión que deja la presión (MGPCG 3 + GS 4); más precisión ahí
  (más V-ciclos) apiñaría menos, se quitaría menos y se perdería menos masa — medir con `GameLevel` + `CalmFoam` y su coste.
  PROBADO 19-11 (`APIC_MG` 3/6/10): NO. Peor error quieta/Airy/juego 0,9/4,9/2,3 cm · 1,1/3,2/4,4 · 1,1/3,1/2,3 (dentro del ruido
  entre ejecuciones), la ganancia se satura igual; `CalmFoam` 48 → 47 OK; franja 37×1 m 3,36 → 4,12 → 5,14 ms/paso. Se queda en 3.
  Revisado 19-11 lo demás de la franja: (a) HISTÉRESIS: ya no re-siembra (1-2 colocaciones por corrida: la de inicio y un
  ensanche a los 10 s); (b) los +0,15-0,21 m de "lazo del nivel" de los autotest eran las SOLITARIAS forzadas (llevan volumen y
  remontan; vuelve a ±0,02 m ~25 s después) — no es un fallo; (c) ORIENTACIÓN: el flujo solo se medía con la franja activa,
  así que valía 0 al colocarla → ahora se mide desde el arranque y como covarianza ⟨η'u'⟩ de las COLUMNAS (la cota dibujada
  lleva la escalera, sin velocidad: sin correlación). En calma a 1 m de calado las columnas dan ~5e-7 m²/s (umbral 1e-4):
  manda la pendiente, como debe. Sin comprobar con oleaje de verdad.
- [ ] **19-11 TIRA EN EL BORDE entre la fina y la gruesa** (Andoni, en el juego, las dos: franja y parche del cuerpo). CAUSA (código):
  el dibujo fundía los últimos 2 m con el REPOSO fijo de la siembra (`uEdge.y` = `m_depthM`), y el agua gruesa se corta en seco en el
  rectángulo (`terrain_node_water.frag`, discard) a SU altura → escalón del tamaño de la ola de fuera (+ la marea desde la siembra),
  por el que se veía el fondo. La física ya fundía con lo de fuera (`publishOwner`): se nadaba una y se veía otra. HECHO: el borde
  suave de `iso_mesh.vert` (genérico) se funde con una REJILLA de alturas (`IsoSurface::DrawUBO::edgeField/edgeDims`, SSBO binding 5);
  `LiquidPatch::updateEdgeGrid` la llena cada frame con `sampleWaterLevelOutsideOwner` cada 1 m en la banda del perímetro de toda la
  zona (copias incluidas). `water_surface.frag` con el bloque entero (GL no enlazaba con uno más corto). Tests: `ApicFluidEdgeDraw`
  (VK y GL: filas de agua 108 con la rejilla frente a 111 esperadas; sin ella 122/125) y `ApicFluidEdgeCover` (el campo llega a sus
  bordes: 0 nodos hundidos). SIN MEDIR: el coste de CPU (~450 consultas/frame la franja con copias, ~50 el parche; sale en la línea
  de diagnóstico "borde con lo de fuera X ms CPU" con `HARUKA_DIAG=1`) y cómo se ve. Con 1 m de rejilla la ola corta de fuera (la
  escalera, λ 1-3 m) se suaviza: puede quedar algo de escalón con ella.
- [x] **19-11 EL PARCHE DEL CUERPO** (Andoni: "una sola agua fina, sin más ms"): un cuerpo que no cabe en la franja (diámetro >
  ancho/3) la REFORMA en un parche cuadrado NO periódico centrado en él, con las mismas celdas, sin copias y con el mar por los cuatro
  bordes (`LiquidPatch::kBodyLeaveS` 3 s para volver a la franja, recoloca a ¼ del lado; `HARUKA_LIQUID_BODY=0` A/B). Test
  `ApicFluidBodyInStrip` 7 OK: proa 9,8 cm / estela 0,019 frente a 7,1 / 0,025 en agua ancha; contraprueba la franja de 1,08 m
  estela 0,067. En el juego (autotest, jugador de pie en 1 m): entra solo ("PARCHE DEL CUERPO 6,4 x 6,4 m", 1 esfera), nivel ±6 mm
  sin hundirse, líquido 5,7-6,0 ms GPU y frame 22,2 ms frente a 22,3 con la franja (mismo binario, seguidas). La sonda de burbujas ya
  vale para el parche abierto (`nz + 1`) y descuenta el interior de los cuerpos (111 → 2). Sin mirar aún cómo se ve.
- [ ] **16-11 El personaje y los objetos NO deforman el agua fina** (Andoni): ni ola de proa, ni estela, ni hundimiento.
  - Columnas y HOS no reciben cuerpos (solo `LiquidPatch` lee `getBodies`).
  - La franja 3D solo coge cuerpos de diámetro ≤ un tercio de su ancho (`LiquidPatch.cpp:341`). A 5 ms mide ~1-1,6 m, así
    que el jugador (~1 m) queda fuera: se quitó el 15-11 porque taponaba la franja periódica y salía una lámina vertical.
  - Falta: los cuerpos como presión/volumen desplazado en las columnas (la misma agua que se dibuja y se nada), y en la
    franja un ancho propio alrededor del cuerpo. Primero un test que lo acote (estela y ola de proa medidas).
  - 19-11 TEST `ApicFluidBodyInStrip` (GPU; `APIC_BODY_NZ`): esfera r 0,4 m medio hundida a 1,4 m/s, celda 0,12 m, 1 m de agua, frente
    a un tanque ancho de referencia (proa 7,0 cm, estela rms 0,025 m). Franja periódica de 0,96 m: proa 9,7 · estela 0,086 · sube
    14 cm (FALLA estela y lámina) · 1,08 m: 8,2 · 0,069 (FALLA estela) · 2,04 m (la ensanchada del juego): 10,4 · 0,043 (pasa) ·
    4,08 m: 9,0 · 0,022 (pasa). En física basta ancho ≥ ~2,5 diámetros (hoy se excluye por encima de ancho/3). PERO la franja se
    DIBUJA repetida (16 copias por lado): la estela saldría en cada copia (jugadores fantasma cada 1-2 m) → decisión de diseño.
- [ ] **16-11 Nudos / cordones en la franja 3D** (burbujas falsas): huecos de muestreo dentro del agua que `P_MARK` tomaba
  por aire y se dibujaban (`ApicFluidMatchesSea`: hasta 86 nodos). ARREGLADO EN EL BANCO con el REMUESTREO en lazo cerrado
  (`ApicFluid::Config::resample`, de serie): añade donde faltan, quita donde sobran (nunca junto al aire ni a un sólido) y un
  PI mueve el umbral de quitar para que el interior tenga sus 8 por celda. `MatchesSea` 7 OK: 0 burbujas, ola 12 %, +3,6 %
  de partículas. 17-11 VISTO EN EL JUEGO (`Survival/tools/autotest_burbujas.py`, `HARUKA_LIQUID_BUBBLES=1`): con remuestreo
  0 burbujas en 33 ventanas; sin él crecen con el tiempo (máx 25). `FollowsSea` saca 1 celda suelta en la física
  (0 en el dibujo). Siguiente idea (Andoni): número de partículas DINÁMICO (cada una con su volumen; partir y juntar).
- [ ] **17-11 Manchas claras en línea en la franja = ESPUMA FALSA** (no burbujas): la ROCIADA de la aireación contaba la piel de
  cualquier superficie que se mueve. Arreglado: rociada solo si ninguna vecina es agua (`apic_fluid.comp`); test nuevo
  `ApicFluidCalmFoam` (ola que no rompe: 0 columnas de espuma, antes 76; rompiente: 0 antes del vuelco, 36 después). En el
  juego: de 10-20 columnas fijas a 0-4. Margen justo: la aireación en calma llega a 0,25-0,30 (se pinta desde 0,30). El pico de ~60-190 columnas a los ~35-50 s era la franja sembrada ANTES del arranque del agua (×40 durante 360 s de
  agua): recibía el oleaje llegando como un escalón (+0,28 m). Arreglado: `TerrestrialPlanet::waterAtPace()` y la franja no se
  siembra hasta entonces. En el juego, 25 ventanas con ola de fuera 0,04-0,18 m: espuma máx 4 columnas (media 0,1), burbujas
  máx 14 en una ventana (media 0,1). Además 5-6 columnas secas fijas sin explicar.
- [ ] **17-11 SALTO ENTRE AGUA FINA Y GRUESA (Andoni: "mucha diferencia, 0,3-0,5 m")**: la franja 3D (APIC) y el agua de
  fuera (columnas/mar abierto) no casan en cota. Lo que ya mide el juego (`[Liquido] casa con el mar de fuera`, 64 puntos de su
  zona): con ola de fuera rms 0,1-0,2 m, diferencia rms 0,08-0,14 m y MÁX 0,25-0,36 m; en calma 0,02-0,05. Falta: medirlo en el
  BORDE (donde se ven las dos a la vez, no solo dentro), un test que lo acote (la franja junto al agua que la alimenta: salto
  en el borde ≤ x % de la ola) y la causa (desfase de la ola dentro, fondo falso, lazo del nivel, la orientación).
  MEDIDO 17-11 (franja 37 × 1 m, 16 copias por lado, ola de fuera rms 0,07-0,15 m): la ola PROPIA es la MITAD (rms 0,02-0,08 m)
  y casi SIN CORRELACIÓN con la de fuera (−0,27…0,68, típico 0,1-0,3); diferencia rms ≈ la ola de fuera, media +2…+7 cm.
  No crece hacia los lados de través. Lectura: una franja de 1 m periódica y repetida solo puede tener crestas rectas
  idénticas en toda su zona (31,7 m), y el mar de fuera es de crestas cortas (mar de fondo con dispersión + mar de viento):
  la zona entera no puede casar. DECIDIDO (Andoni 17-11): "deja el salto entre fino y grueso, el objetivo es solo fino" — no se
  arregla fundiendo ni recortando la franja; se va hacia que el agua fina sea la única (más ancha/barata hasta cubrir lo visible).
- [ ] **17-11 Rociada con margen**: la gota suelta solo airea si va deprisa (`ApicFluid::Config::aerationSprayV`, agua 1 m/s;
  ruido de una ola que no rompe ≤ 0,4 m/s, rompiente 5-7 m/s). `ApicFluidCalmFoam` 27 OK: aireación 0,00 sin romper (antes
  0,25-0,35), rompiente 0 espuma antes del vuelco / ~30 después, 0 burbujas y 0 secas también con las dos franjas del juego
  (lecho en rampa). En el juego (`autotest_burbujas.py`, `HARUKA_LIQUID_BUBBLES=2` dice DÓNDE): sin cuerpos en la franja;
  burbujas en los EXTREMOS (i 0-1, la banda de entrada, con las solitarias de `liquido ola`; y el último nodo, el de tierra) y,
  con la solitaria de 0,8 m (H/h ~0,5), 38 burbujas / 53 espuma / 51 secas en el interior durante ~5 s (¿rotura de verdad?).
  Test de los extremos hecho: solitaria H/h 0,4 por la banda, y la entrada COMO EL JUEGO (cada 1 m, sin w, las dos puntas):
  0 burbujas antes del vuelco y 0 con mar natural → las del borde en el juego solo salen forzando solitarias de 0,3-0,8 m en
  ~1,3 m de agua. ABIERTO: un nodo-burbuja suelto (campo 0,43-0,50, 2 celdas bajo la cima) en ~1 de 3 ejecuciones de
  `ApicFluidCalmFoam` (el test exige 0 y falla a veces): `P_EMIT` rellena por debajo de 4/8 = el umbral del dibujo. Subirlo a
  "< 5/8 hasta 6/8" EMPEORA (`MatchesSea` +15,8 % partículas, cresta 1,41 a; `SeaTile` rebrota): revertido. Idea: que el
  umbral de añadir lo mueva también el lazo PI (como el de quitar), no un número fijo. 17-11 probado "una más por paso si
  un nodo de la celda < 0,6": PEOR (burbujas en el caso de 20 cm 3 de 3, rompiente 6-8): revertido. Lo que se añade lo quita
  el lazo en otro sitio; el siguiente intento tendría que ser el número dinámico de partículas (cada una con su volumen). Falta decidir si lo de 0,8 m es físico.
- [x] **17-11 VULKAN: `ApicFluid::readField` devolvía el campo de la lectura ANTERIOR** (la primera, vacía): copiaba con
  `Device::copyBuffer` (`submitOneShot`, sale en el acto, antes que el `buildField` del mismo frame). Ahora `Context::copyBuffer`
  grabado en el frame. `ApicFluidCalmFoam` prohíbe lecturas vacías (0 de 120); `MatchesSea` 7 OK (rms 13 %). Los tests que
  usaban `readField` medían con una lectura de retraso. Con el campo a su hora, la rompiente dio UNA vez burbujas antes del
  vuelco (otra ejecución 0): el mismo nodo suelto del remuestreo, o el campo adelanta al detector de vuelco (partículas).
- [x] **17-11 La solitaria de 0,8 m del juego ROMPE de verdad** (`ApicFluidGameSolitary`, geometría y solitaria del juego):
  0,3 y 0,5 m no vuelcan, 0,8 m vuelca en x 24,3 m con 0,86 m de agua, como Grilli (H/h ~1,05 con S0 0,034).
- [x] **17-11 MAR DE FONDO CONTADO DOS VECES al doblar el trozo** (la "mitad de ola" con el doblado de una era lo correcto):
  `initSwellModes` comparaba modo a modo y, tras doblar (la energía de antes en 1 de cada 4 modos), llenaba los vacíos: +75 % del
  objetivo por doblez; el estado acababa con ×1,6 de Hs y la costa recibía ×2,3 de energía. Ahora por CASILLA del espectro
  (f, θ): pone lo que falta. `swell_forcing` (nuevo: 2 dobleces +9/+8 %, antes +32/+55 %); `OpenSeaStartup` de una 1,06 (antes
  1,58); en el juego Hs del estado 0,77-0,81 m (llega 0,78). De uno en uno aún 1,46 (cerrado 19-11, ver "Arranque del mar abierto").
- [ ] **17-11 COSTE DE LA FRANJA, por fases** (`ApicFluidCost`, 37×1 m = 52 k celdas, 200 k partículas): 3,48 ms/paso =
  presión 1,29 (40 it; 20 it = 0,67) · partículas→rejilla+marcar+remuestreo 1,11 · proyectar+rejilla→partículas 0,78 · campo
  dibujado 0,31 (vuelve a repartir las partículas en los nodos, como ya hizo el paso). LINEAL con el ancho (~60 ns/celda: 15 m
  de ancho = 49 ms): no es coste de lanzar pases. Palancas por elegir (Andoni): presión (multigrid / menos iteraciones con
  precisión medida), los splats de partículas (atómicos: 81+27 por partícula y paso; agrupar en memoria compartida), reusar
  la densidad del paso para el campo, fp16, número dinámico de partículas.
- [x] **19-11 GPU bajo ASan + UBSan** (`build-asan/haruka_tests_rhi vk`, 105 tests, 27 min; sin `stdbuf`: su LD_PRELOAD tumba
  ASan): 0 errores de ASan/UBSan en el motor; solo 512 bytes de fuga dentro del driver (`vkEnumeratePhysicalDevices`, Mesa). Los 21
  checks en rojo fallan IGUAL en la build normal: nubes (`CloudHighLayers` 5, `CloudMarchConvergence` 2, `CloudPassOrbit` 2,
  `CloudMotionFrames` 1, `CloudShape3D` 1 — SIN APUNTAR antes: revisar), líquido conocidos (`Verify` 2, `Channel` 1, `FroudeDebug`
  1, `GameLevel` olas, `CalmFoam` 2 solo bajo ASan). Log `build/crashlogs/asan_gpu_vk_1911.log`.
- [ ] **17-11 SANITIZADORES (ASan + UBSan), suite de CPU PARADA a medias** (grupo 17/22, test 47/63 `columns_cost_awake`; ~1
  min/test con sanitizadores). Cómo: `cmake -B build-asan -DHARUKA_SANITIZE="address,null,nonnull-attribute,returns-nonnull-attribute,
  bounds,alignment,bool,enum,float-cast-overflow,integer-divide-by-zero,object-size,return,shift,signed-integer-overflow,
  unreachable,vla-bound"` (sin `vptr`: Jolt va sin RTTI y no enlaza) y ejecutar con `LD_PRELOAD=/usr/lib64/libasan.so.8
  ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1` (el runtime tiene que cargar el primero). Log:
  `build/crashlogs/asan_cpu_1117.log`. Hasta ahí: ASan 0 errores (ni nulos ni fuera de rango ni uso tras liberar). UBSan 62:
  - desbordamiento de `int` con signo en hashes (comportamiento indefinido; hoy da la vuelta): `Tools/ProcGraph/ProcNoise.h:176`
    (×~45) y `:29`, `World/Terrain/BakeUtil.h:62`, `Tools/ProcGraph/TreeMesh.h:259`, `ProcOrganic.h:63/130` → hacerlos en `uint32_t`.
  - `World/WeatherSystem.cpp:419`: `(uint32_t)(m_time * 0.35)` con hora NEGATIVA (−30240): conversión indefinida → resultado
    según máquina (racha distinta en otra CPU/compilador). Hacerlo con `int64_t` y luego a `uint32_t`.
  **18-11 ARREGLADO**: hashes en `uint32_t` (mismos bits: ProcNoise, BakeUtil, PlanetGeology/PlanetFields — éstos no
  salían aún —, semillas `m_seed + entrada` con vuelta) y la racha con `int64_t(floor(...))`. Re-pasada (log
  `build/crashlogs/asan_cpu_1118.log`): ProcGraph y World con 0 errores. Corriendo: Terrain, Physics/Fluid … Network.
  Re-pasada completa (ProcGraph, World, Terrain, Fluid, Machine, Construction, Prefab, Ports, Network): 0 errores de
  ASan/UBSan; solo fallos de TIEMPO en Fluid (columns_cost_awake ×3, columns_lod_loop) por ir lento. ⚠️ Network ABORTABA:
  ODR de Jolt (`Factory::sInstance`) entre `libharuka_rules.so` y el ejecutable — el módulo exportaba 5074 símbolos (4777
  de Jolt, que lleva dentro estático como el motor). ARREGLADO: solo exporta su ABI (`HARUKA_RULES_API`), visibilidad
  hidden + `--exclude-libs,ALL` (11 símbolos); Network 106 OK normal y con sanitizadores.
  Falta: los tests de GPU (`build-asan/haruka_tests_rhi vk <Test>`).
- [ ] **19-11 PUNTO 8: PARTÍCULAS CON MASA (partir y juntar)** (idea de Andoni). Test `ApicFluidMassConserved` (tanque CERRADO con
  olas, 60 s): el remuestreo de serie PIERDE 5,4 % del agua (añade 8 900, quita 12 300). HECHO: (1) la masa en `x.w` (1 nominal, 0
  muerta), todo pesa por ella (P2G, splat, SDF), `uCellU` = número (16 bits altos) | masa en 1/16 (bajos): con masa 1, IDÉNTICO bit a
  bit al shader anterior (`APIC_P2G_DUMP`, mismo fichero). (2) `Config::resampleConserve` (`APIC_RESAMPLE=c`, modo 8): `P_SPLIT`
  PARTE en dos mitades donde hay pocas partículas y MUDA una a la vecina de dentro con poca masa; `P_THIN` (4 colores) JUNTA la víctima
  (masa ≤ 1) con otra de su celda. Masa 0,25-2 (con tope 4: nodos de burbuja en el dibujo). Resultado: agua 61 835 → 61 835 exacto,
  0 burbujas (rejilla y dibujo), partículas −15 % (52 000: el apiñado se junta). APAGADO de serie hasta pasar `GameLevel` y la
  regresión con él. Siguiente: más partículas ligeras donde hace falta detalle (superficie, rotura) y pesadas en el fondo.
  CON ÉL (`APIC_RESAMPLE=c`): `GameLevel` 6/6 (peor 0,4/1,7/1,6 cm, la ganancia nunca se satura, partículas −4 %) — arregla el
  hundimiento con olas. Regresión: 10/13 en verde (SeaTile, FollowsSea, Body, GameSolitary, Rollo, SortIntegrity, BodyInStrip,
  EdgeCover, Breaker, Still); FALLAN `CalmFoam` 4 (37×1 m con mar de fondo de 20 cm: espuma y nodos de burbuja dibujados),
  `MatchesSea` 1 (nodos de burbuja dibujados; partículas +1,86 %) y `ColumnInflow` 1 (rompe en otro tramo que con la pala).
  Siguiente: dónde salen esos nodos (¿partículas ligeras de 0,25 en la superficie? partir/mudar solo mira "sin aire al lado").
  **20-11** (todo en modo 8, el de serie igual): (a) la COMPRESIÓN media iba sin corregir (banda muerta `densityBand` 3 % por celda:
  +2,8 → +3,9 % en las hondas) y el lazo del nivel la tapaba METIENDO agua (+2 %) → `uDeep` (densidad media de las celdas hondas,
  en la GPU) se corrige entera, la banda solo sobre lo que se aparta de ella; `densityGain` fija `compressionGain` 0,01
  (`APIC_COMP_GAIN`). (b) Juntar CONSERVA EL MOMENTO (v, C, aireación por masa; índice de la víctima en `uSdfAcc`, su masa en
  `cu.w`). (c) Los permisos de devolver lo creado al tapar huecos van en MASA (1/MQ): contando partículas se devolvía menos
  (víctimas de 0,25-1) → `MassConserved` +0,00 %. (d) Borde en DOS SENTIDOS, sub-celda (G2P quita lo que queda por encima del
  mar en la columna del borde; `P_EMIT` llena la fracción bajo el mar): sin efecto medible, se queda por simetría. (e) LA
  VÁLVULA DEL BORDE: el nivel lo lleva el agua que entra/sale por el borde (`valveSpeed` = ritmo de `LevelLoop` · área del
  parche / área mojada del borde `uDeep.w`), no partículas creadas dentro: el borde solo de meter reponía lo que el lazo quitaba
  (el transporte de Stokes de la ola, ⟨ηu⟩/h ≈ 0,036 m/s con a 0,2 m) — una bomba con corriente media que crecía la ola. PI
  `valveTauS` 5 / `valveTiS` 20 s (`APIC_VALVE_TAU/TI`; 20/80 llegaba tarde). Solo en la CARA del borde, lo que entra y la
  celda de fuera de la banda de Jacobsen (en toda la banda = corriente de 5,5 m en cada extremo: espuma 5 de 5).
  `CalmFoam` ahora ESTADÍSTICO en los dos casos marginales (37×1 m, mar de fondo 20 cm: H 0,4 m a 0,6 m de fondo, al borde de
  romper; 5 ejecuciones, `APIC_FOAM_REPEATS`): de serie 1/5 con espuma, mediana 0,06; conserve con válvula 0/5, mediana 0,02.
  Con `c` (log `build/crashlogs/c12_*`): `MassConserved` 3/3, `ColumnInflow` 4/4, `CalmFoam` 47/48. ABIERTO: rompiente con 12
  nodos de burbuja ANTES del vuelco; `MatchesSea` cresta 1,32 a (> 1,25) y 6 nodos dibujados; `GameLevel` "como el juego" −2,1
  cm a los 160 s con la válvula solo en la cara (probando: también en la celda de fuera de la banda). Diagnósticos nuevos:
  `APIC_FOAM_CASE/WHEN/LEVEL/RETURN`, `APIC_MATCH_DIAG`, `APIC_MASS_ONLY`. EN CURSO: masa ADAPTATIVA (`kDeepCount` 2,
  `kMaxMassDeep` 4 en lo hondo tranquilo por física — a > 3 celdas de la superficie, sin cizalla ni aireación; ligeras arriba).
- [x] **19-11 `splat` y `sdfSplat` en memoria compartida** (como el P2G del 18-11; `APIC_SPLAT_GLOBAL=1` A/B): bit a bit lo mismo
  (`ApicFluidP2GExact` cambia los tres a la vez: 0 distintas). Máquina libre, `ApicFluidCost` pase a pase: splat 0,169 → 0,064 ms,
  sdfSplat 0,145 → 0,137 (casi nada: muchas de sus 27 celdas se descartan por distancia; el cuello no eran los atomics); paso 37×1 m
  2,54 → 2,42 ms, 37×15 m 33,9 → 32,1.
- [ ] **18-11 PUNTO 3: COSTE DEL LÍQUIDO FINO, pase a pase** (`APIC_PASS_SCOPES=1` + `ApicFluidCost` imprime "por pase"). En
  37×1 m lo caro son los pases POR PARTÍCULA (~200 k): g2p 0,84 · p2g 0,58 · splat 0,56 · sdfSplat 0,14 ms; los de celda, nada.
  - HECHO: el splat del campo suave, UNA vez por paso (al final; el emisor y el remuestreo suman/restan lo suyo con
    `splatParticle`, enteros: el mismo campo) en vez de dos (paso + `buildField`): 3,59 → 3,26 ms (−9 %), 37×3,8 m 13,6 →
    12,2. `APIC_SPLAT_OLD=1` = A/B. ⚠️ Estos tests NO son deterministas de una pasada a otra (el emisor reparte huecos con
    atómicos): GameSolitary vuelca en 24,3 o 24,8 m también con el código viejo.
  - HECHO: ORDEN POR CELDA cada `Config::sortEvery` (30) pasos, `Renderer::GpuCellSort` + `cell_sort.comp` (genérico) y
    `P_FREE_REBUILD`. BARAJADAS (lo que deja el tiempo en el juego; `APIC_SHUFFLE=1`) el paso costaba +50 % (37×1 m 3,25 →
    4,87) y el doble en 37×3,8 m (12,2 → 25,8); ordenando, 3,29 / 12,30. Test `ApicFluidSortIntegrity` (no duplica ni
    pierde, y la pila de libres = exactamente los muertos).
  - HECHO: QUÉ QUITA EL REMUESTREO. Quitaba "la primera que llegaba" a su contador (= la de índice más bajo de la celda):
    dependía del ORDEN EN MEMORIA, y ordenando `MatchesSea` acababa con +10 % de partículas (sin orden +3,4 %). Ahora dos
    pases (elige / quita) por una clave: de serie la que MÁS se aparta del flujo de su celda (el ruido FLIP más destacado).
    Medido: deriva +1,87 % con y sin orden; `SeaTile` energía a 500 pasos 3,1-3,4 % (como antes; al azar 1,9 %, la más
    cercana al flujo 1,0 %). A/B `APIC_THIN_FLOW` = 0 azar · 1 cercana · 2 lejana (de serie).
  - HECHO: G2P en un recorrido (`g2pComponentFlip`): 0,84 → 0,44 ms.
  - HECHO: P2G EN MEMORIA COMPARTIDA por grupo (caja ≤ 1024 nodos; si no, global): 0,58 → 0,19 ms (37×1 m), 10,3 → 3,0
    (37×15 m). EXACTO bit a bit (`ApicFluidP2GExact`, tras 120 pasos con orden), gracias a `p2gNode` con `precise`: sin eso
    el compilador contraía en FMA distinto en cada camino y el `round` cambiaba. A/B `APIC_P2G_GLOBAL=1`.
  - TOTAL `ApicFluidCost` (GS 40): 37×1 m 3,64 → 2,51 ms (−31 %); 37×3,8 m 13,8 → 9,0; 37×15 m 52,9 → 33,9. Con el MGPCG
    del juego la presión baja aún ~0,3 ms (y mucho más en las anchas).
  - ARREGLADO (de antes): el remuestreo que AÑADE ponía la partícula en `(celda + hash31)·dx` con `hash31` en [−1, 1): la
    mitad caían FUERA de su celda. Ahora `·0,5 + 0,5`. (No era la causa del +10 %.)
  - Siguiente posible: el mismo truco de memoria compartida para `splat` (0,17) y `sdfSplat` (0,14); la presión es ya lo
    más caro (MGPCG ~1 ms en 37×1 m).
- [x] **18-11 GL: la lista de "defectos de driver"** — 19-11: la LISTA estaba bien (las 4 entradas de AMD+GL se siguen usando en
  `GpuFp64` y `FrameDrawnVsBaked`: el driver aún degrada la raíz en doble). Los FAIL eran de la COMPROBACIÓN: con un filtro (un test
  suelto) daba por "no usadas" las entradas de tests que no corrieron. Ahora solo revisa las de los tests que empezaron (`g_begun`).
- [ ] **17-11 Iteraciones de presión** (`APIC_PRESS_IT`, A/B): 40 → 20 = −0,62 ms/paso (−18 %) con la misma ola (MatchesSea
  13 %), la misma rompiente (GameSolitary, Rollo ±1 %), pero `SeaTile` arranca con +13 % de energía (menos incompresible); 10
  it +77 %.
  **18-11 MEDIDO EL RESIDUO** (`ApicFluid::Config::measureResidual` + `readPressureResidual`, pase `P_RESID` con reducción en
  memoria compartida; test GPU `ApicFluidPressureResidual`, en fracción de VOLUMEN por paso = divergencia que queda · dt):
  con 40 it la franja con la solitaria de 0,8 m deja de media 1e-5 mientras la ola ENTRA (t 1,6-4 s, el modo largo) y 1e-6
  en calma/rompiendo; el azulejo de partida 3,7e-6 (con 20 it, 3e-5: el +13 % de energía). Cada iteración ~0,034 ms; el
  residuo cae solo ×e cada ~18 it (= teoría de SOR con ω 1,7 para el modo vertical de un fondo de 5-11 celdas con la
  superficie libre encima).
  - LAZO CERRADO hecho (`Config::pressureTolPerS` + min/max, lectura asíncrona con anillo de fences, APAGADO por defecto):
    a igual precisión NO ahorra, reparte (1e-4/s: 35 it en calma, 66 cuando entra la ola; el azulejo llega tarde a los
    transitorios, residuo 4× el de 40 fijas). Útil como criterio de parada cuando haya un solver que converja deprisa.
  - ω (`APIC_SOR` en el test): 1,8 a 40 it baja el residuo 2-3,7×, pero a 20 it empeora el azulejo; ≥ 1,85 se rompe. A igual
    precisión que 1,7/40 → 1,75/36 = −0,14 ms (3 %): no se cambia (habría que revalidar todas las olas por eso).
  - **MULTIGRID HECHO (18-11)**: `Renderer/GpuGridMultigrid` + `grid_multigrid.comp`, GENÉRICO (esténcil de 7 puntos
    simétrico; el APIC solo exporta/importa el nivel 0: `P_MG_EXPORT`/`P_MG_IMPORT`, SSBO 19 = el 16.º, tope de GL).
    Niveles por GALERKIN con agregados 2×2×2 (la superficie con θ y los sólidos bajan solos), cola del V-ciclo en un grupo,
    y MGPCG (CG precondicionado con el V-ciclo, todo en la GPU). Test GPU `GridMultigrid` (Poisson con superficie a θ,
    gotas, periódica: ×5-8 por ciclo hasta el suelo de float, GL y VK). Lo medido por el camino:
    · V-ciclo solo con P constante a trozos: necesita sobrecorrección α, y la buena depende del agua (1,8: el azulejo bien,
      la franja REVIENTA bajo la superficie al romper; 1,4 al revés) → MGPCG (la α deja de mandar).
    · El coste no era la latencia de los niveles pequeños sino 64 vueltas en el más grueso (= barreras) y que cada hilo
      sumara las ~400 parciales: con 4 vueltas y un pase de reducción, una vuelta de MGPCG ~0,26 ms (era 0,65).
    · MGPCG 3 + GS 4 frente a GS 40 (`ApicFluidPressureResidual`): franja con ola entrando residuo medio 10×, peor 20×
      mejor; rompiendo ≈/2,5× mejor; azulejo medio mejor, "medio de los peores" 1,9× peor; −0,4 ms/paso (−9..12 %, medido
      con la CPU ocupada por los sanitizadores: repetir con la máquina libre). `APIC_MG=<vueltas>` (+ `APIC_PRESS_IT`)
      lo fuerza en todo el líquido; `Config::pressureMgCycles` (0 por defecto: aún sin activar).
    · VALIDADO y ACTIVADO en `LiquidPatch` (MGPCG 3 + GS 4): Still, GameSolitary (mismo vuelco, x 24,8 m t 7,1 s),
      MatchesSea, Rollo (20 m: vuelco +4,7 % frente a +6,4 %; 8,2 s de GPU frente a 10,9), SeaTile (misma energía) iguales.
      CalmFoam falla por UNA burbuja suelta en 2 de 3 pasadas CON LOS DOS solvers (el fallo intermitente de siempre).
      Máquina libre (`ApicFluidCost`, dos pasadas idénticas): presión 1,33 → 1,02 ms en 37×1 m (paso 3,64 → 3,35);
      37×3,8 m 3,89 → 2,58; 37×15 m 14,3 → 5,0 (paso 53 → 44 ms): ESCALA con el ancho. En el juego (autotest_burbujas,
      A/B con `APIC_MG=0 APIC_PRESS_IT=40`): dentro del ruido, sin NaN. Siguiente posible: `pressureTolPerS` para parar
      las vueltas cuando sobren.
- [x] **17-11 Arranque del mar abierto** (test nuevo `OpenSeaStartup`, GPU, bakes del juego, arranque en calma como en el
  spawn): el trozo se dobla DE UNA las veces que pide el mar de fondo (`HARUKA_SEA_DOUBLE_AT_ONCE=0` = de uno en uno): le cabe
  al llegar (+0 s frente a +12 s de mar; en el juego el agua al día a +41 s frente a +63). Un cuelgue de GPU en el juego (19:08,
  `ring gfx timeout`) no se reprodujo: 4 pasadas del test (520 s de mar) y el juego con validación, 0 VUID, 0 cuelgues.
  ABIERTO: (1) el estado tiene ×1,6 del mar de fondo que cabe (cada rehecho lo vuelve a poner encima; en el juego Hs 1,67
  frente a 0,78) — el test lo deja en rojo; (2) de una, la regla de crecer (16 olas de pico en malla 256) sigue doblando hasta
  6,7 km, por encima de `kSwellMaxL`.
  CERRADO 19-11: (2) la regla de crecer decide "manda el mar de fondo" por VARIANZA (su (Hs/4)² ≥ ½ de la del estado), no por
  pico: el modo más alto de la malla cae a ola más larga que λp (E(kx,ky) = E(k,θ)/k, y ruido: 155-232 m para λp 107) → de una el
  trozo se queda en 835 m (antes 6681), Hs junto a la cámara 1,01 m (llega 1,04; antes 0,90). (1) `initSwellModes` llenaba por
  casilla aunque en TOTAL ya sobrara (un modo de malla gruesa ocupa más espectro que una casilla; log por rehecho: tenía 1,11,
  cabe 1,02, tras llenar 1,41) → ahora lo puesto en total no pasa de lo que falta en total. De uno en uno estado/cabe 1,46 → 0,97;
  `OpenSeaStartup` 6/6 en los dos modos, `swell_forcing` 10/10. Cada rehecho loguea cabe/tenía/tiene.
- [x] **16-11 `ApicFluidSeaTile` reescrito**: con remuestreo pasa; sin él FALLA (la energía rebrota ~100× sin forzado: relieve de
  partículas apiñadas, no ola). Antes pasaba midiendo ese artefacto.
- [ ] **16-11 Calidad del agua "Reference"** (`HARUKA_WATER_QUALITY=4`): columnas finas en todo lo visible, ×30 de
  presupuesto, tope 3000 teselas. Falta la partida que mida cuánto gasta y cómo se ve.
  MEDIDO 19-11 (autotest de la costa de 1 m, `HARUKA_MAX_FPS=0`, seguidas con el mismo binario, jugador en el agua → parche del
  cuerpo): High (2) frame 19,3 ms · columnas 537 teselas, 5,65 ms/frame de 6 · GPU columnas 3,5 ms · líquido 3,7 ms. Reference (4)
  frame 24,7 ms (+5,4) · 672 teselas (tope 3000 lejos), 13,1 ms/frame de 120 (no llega a su presupuesto: detalle 11,7, lo que hay a
  la vista ya está en su celda más fina) · GPU columnas 8,8 ms (no hidrostático 5,7) · líquido 8,4 ms con el doble de celdas (118 k).
  Falta cómo se ve (capturas).
- [ ] **`ApicFluid`**:
  - Amortiguación de 3,3 % por periodo; el objetivo es menos de 1 %.
  - Periodo un 5,4 % largo frente a Airy.
  - `ApicFluidChannel` en rojo.

**Columnas: lo que queda**
- [ ] **Remuestrear mezcla masas de agua**: un lago y un valle que caen en la misma celda gruesa. Es una
  decisión de diseño: guardar el estado fino de lo oculto, o una cota por masa de agua.
  - Unir con las hijas dormidas ya no pierde agua (punto 10).
  - Queda lo que nace grueso en el arranque.
- [ ] **Coste en el juego (punto 8)**:
  - 16 teselas base con km de agua sobre tierra desde el arranque: lagos de montaña en celdas gruesas.
  - 50-70 "corriente/olas" en los niveles 12-15 junto a la cámara, que crecen con el tiempo.
- [ ] **Memoria**: 204 KB por tesela dormida. De eso, 123 KB son geometría, 63 de ellos de tuberías precalculadas.
- [ ] **Probar en el juego**:
  - Cavar (`groundEditsSince` → `editBed`).
  - El lazo de LOD por ms. Su presupuesto de 1 ms es una propuesta.
  - El reparto del solve no hidrostático con la máquina libre.
  - El paso con olas.
  - Si quedan teselas que no se duermen.
- [ ] Opcional: manchas oscuras tenues en el techo del agua vista desde dentro, fuera de la ventana de Snell.

**Para cerrar el agua**
- [x] **14-11 artefactos del agua** (zigzag, grietas, plano cerca, poca definición): `OpenSea::colOwn` por PUNTO
  (fondo + celda de cada muestra de la vista), cosido de T + faldones, el shader ya no multiplica el téxel por la
  zancada (dibujaba s× más grueso), mar abierto a 2 ms (N256). Frame 18,7 → ~21 ms. Abierto: cerca faltan ondas
  cortas con 3 m/s (la escalera).
- [x] **14-11 nodos lejanos con el agua VIEJA**: las vistas nuevas de `PlanetWater::view` se morían de hambre detrás de
  los refrescos (todo el presupuesto); ahora las que faltan van primero (reserva de lazo cerrado). En el juego a 200 m: 0.
- [x] **Quitar lo escrito (punto 7), 14-11**: borrados `OceanWave.h`, `ocean_wave.glsl`, la trepada, el rizo por píxel,
  la espuma escrita, la franja de rompiente del renderer y sus tests (CPU y GPU). Queda `World/Water/SeaState.h`
  (marea, reloj, `OceanState` = la cota). Sin vista de columnas el nodo no se dibuja; sin columnas, agua quieta.
- [x] **El FETCH sin consumidor (14-11)**: fuera del bake (`WaterFill`), de las texturas de lagos (R32F), de `Planet` y del
  parche interior.
- [ ] **Una sola agua (punto 16)**:
  - Quitar el flag `HARUKA_WATER_COLUMNS`.
  - Borrar `ShallowWater`, `PBFSolver`, `HybridWater`, `FluidRenderer` con `fluid_*`, `inland_water.glsl` y
    la ventana de lagos.
  - `WaterFill` se queda solo como estado inicial.
- [ ] **Red (DGS)**:
  - Las columnas son deterministas en la CPU, bit a bit en serie y en paralelo.
  - El HOS de la GPU no sale igual en cada cliente.
  - Hay que repensar qué valida el servidor: si corre él el grueso, o si valida por la envolvente.
  - [→ MARCADO — el agua y el sistema distribuido]

---

## 2026-11-27 — el líquido de serie; fuera la franja y las columnas

- **Tirones p98 ~170-200 ms en el juego** = `LiquidLevels::plan` (130-150 ms de CPU cada segundo): probaba uno a uno los pasos de
  "pedir el doble" (~3 800 disposiciones con ~350 peticiones). Ahora bisección sobre la secuencia de pasos + uniones sin reiniciar:
  0,45 ms, la MISMA disposición (60 presupuestos sobre las peticiones reales: 0 diferencias). Test CPU `liquid_levels_plan_cost`.
- **Picos facetados** = el dibujo: la normal de los niveles integrados salía de la bilineal (salta en cada borde de columna).
  `iso_mesh.vert` `colGrad`: normal continua.
- **El presupuesto del líquido se medía mal dos veces**: (1) `planCells` cobraba 2^L pasos por paso de la raíz y los integrados
  van a x1 (32 pasos reales en el 3D de 0,48 m, no 256) → usaba 1,6-2 ms de 7,5 y no ponía 3D; (2) `LiquidSea` planificaba con
  1/60 fijo y a 31 fps se pasaba (9,4-10,8 ms) sin recortar. Ahora con los pasos medidos (producto de `ratio`) y el frame real.
- **`ApicFluidCalmFoam`**: el caso marginal de 20 cm rompía de verdad (Weggel, playa 1:56 sin escalones desde las celdas
  cortadas) → 12 cm; el tubo antes del vuelco: aire con agua encima POR ENCIMA del reposo = vuelco (el labio).
- **El líquido `LiquidSea` de serie** (Andoni: "nueva por defecto y quitar la antigua"); **borrados** `LiquidPatch` (la franja),
  `WaterColumns`, `PlanetWater`, `GpuWaterColumns`, `GpuSparseSolver`, `water_columns*.comp`, `sparse_bicgstab.comp`,
  `lib/bicgstab.glsl`, `lib/node_surface_view.glsl`, el arranque acelerado del agua, la relajación del mar abierto hacia las
  columnas y sus tests. El mar abierto corre solo; fuera del líquido, cota = marea + mar abierto entero; el líquido lee la
  velocidad de fuera del mar abierto (antes, dentro de su zona, leía la suya). Probado y quitado: dejar de refinar columnas bajo
  el líquido (peor en A/B ×2: su lazo de ms gastaba fuera lo liberado). Juego en la rompiente: 23,2 → 18,6 ms, p95 38 → 20 ms.
  Copia de lo borrado (con los cambios sin commit): `build/backup_2711/`.


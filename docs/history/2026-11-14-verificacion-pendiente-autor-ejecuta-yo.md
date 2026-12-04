# 🔍 Verificación pendiente (el autor ejecuta; yo no)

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
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3008)._

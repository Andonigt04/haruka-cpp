# 21-09 — HIERBA DENSA EN GPU, que se aplasta (Andoni: «hierba bastante, realista, muy optimizado»)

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

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3831)._

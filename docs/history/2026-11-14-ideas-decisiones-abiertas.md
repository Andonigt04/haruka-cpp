# 💭 Ideas y decisiones abiertas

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
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3387)._

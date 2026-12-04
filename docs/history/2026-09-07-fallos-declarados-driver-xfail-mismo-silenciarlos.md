# Fallos declarados de driver (XFAIL), y por qué no es lo mismo que silenciarlos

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

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 148)._

# El traspaso por ms y un dueño por sitio (2026-11-05)

Andoni: "sin anillos hardcodeados solo por ms" y "no quiero dos capas".
- **Presupuesto de las columnas** (`HARUKA_WATER_BUDGET_MS`, por defecto sigue en 1): con 1 ms el lazo está clavado en su suelo (detalle 0,02, gasta 2,14 ms). Con 4 ms (detalle 0,24, ~4 ms) las
  celdas de 4,4 m llegan a 400 m, el traspaso se enciende solo (relax 0,36-0,67 con 14-15 m de fondo) y la ola en columnas pasa de 0,02 a 0,05-0,13 m hasta los 8 m de fondo, sin tocar la física.
  Con 12 ms, celdas finas hasta 600 m; el lazo aún subía a los 240 s (6,6-7,2 ms).
- **Un dueño por sitio** (`PlanetarySystem::setWaterOwner`, `uOwner*` en `terrain_node_water.frag`): dentro de la franja el agua de siempre no se dibuja y la cota que se nada es la de la franja,
  por lectura asíncrona. La franja lee su borde con `sampleWaterLevelOutsideOwner`. Tests `NodeWater` en verde en los dos backends. La velocidad que se nada dentro sigue saliendo de las columnas.
- **Sin rizo**: a 1,23 m de fondo (31,0899 / 126,0716, lecho real dentro de la franja) la velocidad de las columnas es 0,001-0,009 m/s, frente a 0,07-0,18 m/s a 8 m. La cota del borde aún se mueve
  (−0,07..+0,08 m): sale de las lupas sumadas, que no llevan velocidad. Sin comprobar: dónde muere la ola entre 8 y 1,2 m, y si la franja se ve bien (el suelo se transparenta mucho en las capturas; `water_surface.frag` recibe 1,5 m de fondo falso).

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 4165)._

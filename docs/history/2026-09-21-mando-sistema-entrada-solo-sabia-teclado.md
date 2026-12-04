# 21-09 — MANDO: el sistema de entrada solo sabía de teclado (Andoni: «¿no está planteado otro device?»)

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

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3878)._

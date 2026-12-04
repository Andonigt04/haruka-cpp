# 21-09 — PANEL DE DEPURACIÓN (Andoni: «anclado arriba derecha, transparente, fondo estático»)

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

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 4046)._

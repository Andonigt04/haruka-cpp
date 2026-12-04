# ⏳ Pendiente — nubes y luz (2026-10-18)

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
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 2033)._

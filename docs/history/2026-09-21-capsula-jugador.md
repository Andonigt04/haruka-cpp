# 21-09 — LA CÁPSULA DEL JUGADOR (Andoni: «quiero hacer un mini vídeo pero la cápsula no está bien dimensionada»)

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

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 4072)._

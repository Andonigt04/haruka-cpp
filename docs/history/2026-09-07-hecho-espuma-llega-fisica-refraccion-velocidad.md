# ✅ HECHO — la espuma llega a la FÍSICA, y refracción en la velocidad (2026-09-07)

- **`oceanFoam` no la consultaba nadie**: la rompiente sólo existía para la cámara. Cadena
  `sampleWaterFoam` → `IWorldProvider::waterFoamAt` (default 0, inerte para el DGS y los tests) →
  flotación. El agua blanca está aireada: **−25 % de empuje** (flota 1,24 m más bajo) y **arrastre
  ×3** (a 0,36 s dentro del agua va a ×1,46). Con espuma 0 el resultado es **bit a bit** el de antes.
- **`oceanWaveVelocity` aceptaba `upSlope` y no lo usaba nunca**: la altura refractaba al perder fondo
  y la velocidad no, así que en una playa el agua empujaba en la dirección del mar abierto. El llamante
  real sí la pasaba. No se veía porque **todo el test usaba las sobrecargas SIN pendiente**, donde
  `oceanRefract` devuelve `d0` exacto. Con pendiente: error 3,206e-04 m/s · la versión con el bug
  0,057 m/s = **179× peor**.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3488)._

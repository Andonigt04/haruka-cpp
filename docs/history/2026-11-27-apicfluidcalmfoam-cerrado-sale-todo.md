# 2026-11-27 — `ApicFluidCalmFoam` cerrado (sale del TODO)

La fila que había:

| `ApicFluidCalmFoam` tras las celdas cortadas (22-11) | "37×1 m, mar de fondo 20 cm" rompe en x 31-35 m (H/h ≈ 0,9, Weggel 0,91); "burbujas antes del vuelco" 8-9 = el tubo en x 41,0 m t 10,20 s (carrera con el detector, 10,2 vs 10,3 s) | Antes no rompía porque el agua veía la playa a ESCALONES de celda (celda con el centro bajo el lecho = sólido entero) y eso frenaba la ola. ¿Ola marginal más pequeña y el detector cuenta el tubo como vuelco? Dejado como está. ¿Los escalones que se ven en la playa del juego eran esto (agua) o el terreno? |

Cerrado (Andoni 27-11: "haz el uno"): el caso marginal "37×1 m, mar de fondo 20 cm" rompía de verdad (Weggel) desde las celdas cortadas → pasa a 12 cm (H 0,24; ~70 % de Weggel en el fondo de 0,61 m): 0 espuma en 5/5. El tubo antes del vuelco: `runRollo` da por vuelco el aire con agua encima POR ENCIMA del reposo en el campo dibujado (el labio), y prohíbe solo el aire atrapado por debajo del reposo. Rompiente 3/3.

# Archivo del TODO, agua hasta el 27-11 — la sección 1 tal cual (antes de quitar la franja y las columnas)

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 4212)._

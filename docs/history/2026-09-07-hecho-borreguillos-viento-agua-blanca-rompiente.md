# ✅ HECHO — BORREGUILLOS de viento + agua blanca de rompiente (2026-09-07)

El océano salía liso y oscuro hasta la costa. Ahora son dos términos separados **con su propio
oráculo**, y llegar ahí costó tres intentos fallidos que quedan aquí porque cada uno enseña algo:

1. ❌ **`1−jac` con umbral absoluto.** Calibra en mar abierto (1,47 % contra el 1,562 % de Monahan) y
   **blanquea la costa**: espuma media 0,283 a 8 m. `1−jac` es la DIVERGENCIA del mapa horizontal y
   lleva dentro el `1/tanh(k·d)` de la elipse orbital, que en el bajío ensancha la órbita sin que la
   ola se incline más. **La divergencia no es el escarpado.** ⚠️ Éste es el bug que se vio en pantalla.
2. ❌ **Normalizado por su σ.** Arregla la costa y **mata la dependencia del viento**.
3. ❌ **La pendiente `|∇η|` con umbral absoluto.** Bien en profundo, pero la cola de una gaussiana es
   exponencial: **×18,7 de cobertura con ×1,27 de viento**.
4. ✅ **La pendiente con el umbral DERIVADO de la cobertura empírica**: se conoce la cobertura que toca
   (Monahan) y la escala de la distribución (σ), así que sale de invertir la cola. Monahan **por
   construcción a cualquier viento**.

⚠️ Y hacía falta porque el mar de PM de este motor escala amplitud y λ **las dos con `U²`**, así que su
escarpado es invariante con el viento y ningún criterio de pendiente podía dar `U^3,41` por sí solo.

La blancura que crece hacia la costa la trae `shoreFoam`, que ahora mira el **índice de rompiente** y no
metros de profundidad. Sin eso el perfil salía INVERTIDO (33 % a 8 m y 0 % a 1,5 m): el límite de
rompiente aplasta la amplitud justo donde la ola revienta, así que la pendiente cae — y un criterio de
pendiente no ve espuma donde la ola YA se rompió.

```
cobertura:  400 m 1,364 % · 60 m 1,362 % · 20 m 1,465 % · 8 m 1,873 % · 3 m 100 %   (Monahan 1,562 %)
viento 11,44 -> 15,05 m/s (mar de PM entero): 1,364 % -> 4,750 %   (Monahan 3,982 %)
```

⚠️ **Mi contraprueba de viento no era un cambio de viento**: multiplicaba amplitudes dejando λ quietas,
o sea un mar más ESCARPADO. Ahora usa `oceanStateFromWind`, que ya existía.

⚠️ **NaN cazado por el test del `fade = 0`**: sin ola σ = 0 y `smoothstep(0,0,·)` divide por cero. Un
NaN en la espuma no se ve como espuma rara, se lleva el píxel. Suelo de 1e-6 en los dos gemelos.

⚠️ **La lección**: el banco tenía paridad, límites analíticos y contrapruebas, y aun así el criterio
medía la magnitud EQUIVOCADA. Ningún test podía cazar eso — hizo falta mirar la pantalla.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3500)._

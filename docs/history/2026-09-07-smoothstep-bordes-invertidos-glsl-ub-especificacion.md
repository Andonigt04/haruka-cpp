# 🟡 `smoothstep` CON BORDES INVERTIDOS EN GLSL ES UB POR ESPECIFICACIÓN (2026-09-07)

La espuma usa `smoothstep(0.55, 0.05, jac)` y `smoothstep(1.6, 0.7, ...)`: `edge0 > edge1`, que el
spec de GLSL declara **comportamiento indefinido**. Todas las implementaciones reales lo calculan
como `t = clamp((x−e0)/(e1−e0), 0, 1)` —lo mismo que `glm::smoothstep`— y el careo CPU↔GPU pasa hoy
en los dos backends, pero es una apuesta sobre el driver y no una garantía del lenguaje. Si algún día
un backend nuevo da espuma rara, mirar aquí primero.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3538)._

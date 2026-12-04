# Vulkan became the default backend

- **Date:** 2026-09-01
- **Component:** settings / RHI
- **Found by:** GPU fidelity measurements

## Problem
OpenGL cannot choose the adapter ("[RHI] GPU preferida por ajuste: 'NVIDIA' (IGNORADA: OpenGL no permite elegir adaptador)"): on a hybrid laptop the context lands on the integrated GPU unless the user exports PRIME variables.

## Cause
Not milliseconds (at eye height they are on par, Vulkan sometimes slightly worse): FIDELITY differs between cards.

## Fix
Vulkan by default since 2026-08-31 (its automatic selection picks the dedicated GPU). No hardcoded `preferredGpus` name. OpenGL stays supported (`HARUKA_BACKEND=opengl` or the settings panel) and the bench runs both.

## Measurements
Same probe, shader and data: drawn vertex placement AMD integrated 0.089 m · NVIDIA 0.011 m (27×); bake vs CPU reference AMD 0.020 m · NVIDIA 0.0001 m (200×).

## Where
`src/Haruka/Settings/GameSettings.h`

# 20-09 — build y bancos

- `HARUKA_BUILD_TESTS`: OFF con `CMAKE_BUILD_TYPE=Release` o `RELEASE=ON` (motor y juego): sin
  targets, sin CTest, sin binarios. La CI lo pide con -D. Release completo COMPILADO una vez.
- CMake dividido: motor 822 → 294 + `cmake/Haruka{Version,BuildFlags,Dependencies,Modules,Shaders,Tests}.cmake`;
  juego 325 → 181 + `cmake/Survival{Tests,Shaders,Assets}.cmake`. Verificado: mismos targets, mismos
  flags por fichero, mismos comandos de shaders.
- Tests por grupos con contador `[grupo i/N · test j/M]`, tabla por grupo y filtro por grupo o por
  nombre: CPU 14 grupos (198 tests), RHI 7 (57), juego 5 (12, UN binario `survival_tests` en vez de
  doce). Dos bugs que salieron al hacerlo: `BuildingGenerator::generate` ignoraba la semilla
  (`random_device`; ciudades distintas en cada arranque, cliente ≠ servidor) y `survival_ground_api`
  apuntaba a un script que nunca existió (escrito: el suelo se lee por `getTerrainHeightAt`).
- `HARUKA_NETWORK` del juego se declaraba DESPUÉS de traerse el motor: `cmake` a secas compilaba sin
  red y `network.h` no compilaba. Movida antes de FetchContent.

---
_Moved verbatim from `docs/HISTORIAL.md` (section starting at line 3816)._

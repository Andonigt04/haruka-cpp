#pragma once
/**
 * @file QualityBudget.h
 * @brief LA CALIDAD COMO PRESUPUESTO: los niveles de calidad (Bajo/Medio/Alto/Ultra) ESCALAN los ms que puede gastar cada
 *        sistema con lazo de ms, en vez de fijar parámetros.
 *
 * Andoni, 2026-11-15: "que tal si los setting de calidad cambian el maximo de presupuesto en vez de calidad como tal?".
 * Es la regla de LOD del motor ("en función de esfuerzo/ms"): cada lazo (`LoadController` y los suyos) saca el máximo
 * detalle que quepa en su presupuesto; el ajuste solo dice cuánto presupuesto. En una GPU potente se ve mejor sin tocar
 * nada; en una lenta baja solo. Medio = ×1 (los presupuestos de siempre: por defecto nada cambia).
 *
 * Quién lo usa: `waterQuality` → el agua (columnas `PlanetWater`, mar abierto `OpenSea`, franja 3D `LiquidPatch`);
 * `foliageQuality` → props (`PropSystem`) y cubierta de hierba (`GroundScatter`). Lo que es MEMORIA de vídeo (texturas del
 * terreno) sigue siendo un nivel. Las variables de entorno de cada sistema (`HARUKA_*_BUDGET_MS`) mandan sobre esto (medir).
 */
#include <algorithm>
#include <cstdlib>

#include "Haruka/Settings/SettingsManager.h"

namespace Haruka::Settings {

/// El factor de un nivel de calidad (0 Bajo … 3 Ultra).
inline double qualityBudgetScale(int level) {
    static constexpr double k[4] = { 0.5, 1.0, 1.5, 2.0 };
    return k[std::clamp(level, 0, 3)];
}
/// AGUA DE REFERENCIA (`WaterQuality::Reference`, 16-11, Andoni: "si fuese 50-150 ms aunque sea inviable como release seria
/// buena idea trabajar con esa base"): las columnas piden su celda MÁS FINA (`PlanetWater::kMinCellM`) en toda el agua que
/// llevan, no solo la que pide la ola (λ/8), con ×`kWaterReferenceColumns` de presupuesto (4 → 120 ms; medido 12-11 ~26 ns
/// por celda y frame: ~4,6 M celdas de 4 m, el horizonte desde la orilla). El mar abierto y la franja 3D, como Ultra: el
/// total queda en ~130-150 ms. NO es para jugar: es la verdad contra la que se mide cada optimización del agua.
inline constexpr double kWaterReferenceColumns = 30.0;
/// El nivel del agua: el del ajuste, o `HARUKA_WATER_QUALITY=<0..4>` (manda: para medir sin tocar el imgui.ini).
inline int waterQualityLevel() {
    static const int env = [] { const char* e = std::getenv("HARUKA_WATER_QUALITY"); return e ? std::clamp(std::atoi(e), 0, 4) : -1; }();
    return env >= 0 ? env : std::clamp((int)SettingsManager::get().graphics().waterQuality, 0, 4);
}
inline bool   waterIsReference()   { return waterQualityLevel() == (int)WaterQuality::Reference; }
/// Escala del presupuesto del agua (mar abierto, franja 3D): en Referencia, como Ultra.
inline double waterBudgetScale()   { return qualityBudgetScale(std::min(waterQualityLevel(), 3)); }
/// Escala del presupuesto de las COLUMNAS: en Referencia, `kWaterReferenceColumns`.
inline double waterColumnsBudgetScale() { return waterIsReference() ? kWaterReferenceColumns : waterBudgetScale(); }
inline double foliageBudgetScale() { return qualityBudgetScale((int)SettingsManager::get().graphics().foliageQuality); }

} // namespace Haruka::Settings

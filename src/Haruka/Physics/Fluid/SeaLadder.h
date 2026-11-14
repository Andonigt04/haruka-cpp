#pragma once
/**
 * @file SeaLadder.h
 * @brief LA ESCALERA DE LUPAS (Andoni 2026-10-30/31: "un sistema de niveles" en vez de un trozo fino grande): el mar
 *        grueso (`HosOcean`) y debajo una cadena de trozos finos (`FineSea`), cada uno PEGADO a la superficie del de
 *        encima, hasta los cm.
 *
 * Por qué una escalera: un nivel de celda dx solo lleva en su η olas con k_máx·Hs ≤ 2 (k_máx = π/dx: más allá la serie
 * del HOS diverge). Lo más largo que el trozo va en su MARCO (λ ≥ 2·L, `HosOcean::setRide`); lo que lleva en su η es lo
 * de λ < 2·L de su padre más lo suyo. Medido el 30-10: un trozo grande (L/16 del grueso) se traía TODO el pico del
 * grueso (k_máx·Hs 8). Así que cada lupa es PEQUEÑA (~32 celdas) y hacen falta varias para bajar de 1 m a 1 cm.
 *
 * EL TAMAÑO DE CADA NIVEL, DEL ESPECTRO DE SU PADRE (Andoni 31-10), lado L Y celdas N: la L más grande con
 *   k_máx·Hs_padre(λ < 2·L) ≤ `khTarget`
 * (la mitad del límite por defecto: el hueco es para lo que el viento levante en las escalas propias del nivel), entre
 * `bandCells` celdas del padre (para que la copia compartida no quede vacía), `minRatio` veces más fino que él y la mitad
 * de su lado (el marco, λ ≥ 2L, tiene que caber en el padre); y la N
 * más grande (de `nMax` a `nMin`, potencias de 2) que tenga una L así. Por qué N también (Andoni 31-10, "si"): con el
 * mar saturado (Phillips, |η̂|² ∝ k⁻⁴) k_máx·Hs(λ < 2L) NO depende de L (≈ √B·λ_c/dx, test `ladder_sizing`): un nivel
 * solo aguanta en su η olas de λ ≲ 2/√B celdas (~24 con B 0,007) y con el marco desde 2L, N ≲ 12. Con el mar en calma
 * sale lo más grande: con poco viento hacen falta menos niveles. Nada de proporciones fijas.
 *
 * QUIÉN LLEVA CADA ESCALA (UN DUEÑO, F3, ver `FineSea`): el padre lleva λ ≥ `bandCells` celdas suyas; el nivel, de ahí
 * hacia abajo hasta donde empieza su hijo. Su copia de lo del padre sigue al padre; las fuentes del nivel (aire y
 * rotura) en la banda de fuentes del padre, y si se pide la cascada desde lo corto, pasan al padre como tasas. La
 * pendiente del mar entero (`meanSquareSlope`) suma CADA ESCALA UNA VEZ, en su dueño; lo mismo hará el dibujo.
 *
 * El marco se encadena: un nivel siente la g_eff y el estiramiento de TODOS los de encima (`SurfaceFrame::g`).
 * Todo va en celdas y en relaciones: con la semejanza de Froude del grueso la escalera entera escala con él.
 * Sin nivel capilar aún (Andoni 31-10: después, cuando lo de gravedad esté validado): la escalera para en `minCellM`.
 *
 * ⚠️ El grueso es de quien llama (la escalera lo avanza en `step`). Los niveles no se mueven (`FineSea` captura `this`).
 */
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>
#include <glm/glm.hpp>
#include "Haruka/Physics/Fluid/FineSea.h"

namespace Haruka::Physics::Fluid {

class SeaLadder {
public:
    struct Params {
        /// Lo común a todos los niveles: `level.fine.n` = la N MÁXIMA (32; la de cada nivel la pone su tamaño), su orden, τ del re-anclaje y de la copia (`exchangeS`
        /// > 0: sin F3 un nivel amontona Hs sin salida), `bandCells`, `sourceCells`, `cascade`. El lado lo pone el
        /// tamaño por el espectro; el eje, el viento.
        FineSea::Params level;
        double khTarget = 1.0;    ///< k_máx·Hs del padre que puede traer un nivel nuevo (la validez es 2)
        int    nMin = 8;          ///< la N más pequeña de un nivel
        bool   saturation = true; ///< la disipación por saturación en los niveles (`HosOcean::setSaturationSink`)
        double khLimit = 2.0;     ///< k_máx·Hs medido de un nivel a partir del cual baja su N (ver `step`)
        double minRatio = 2.5;    ///< un nivel es al menos esto más fino (en celda) que su padre (con N 8 y la copia
                                  ///< desde 3 celdas del padre, el lado mínimo es 3 celdas: 8/3)
        double minCellM = 0.01;   ///< no se baja de esta celda (m; ~cm: lo capilar, después)
        int    maxLevels = 6;
        /// El nivel 0 da sus tasas al grueso (`FineSea::Params::sendRates`). No, con el grueso de la GPU (F4b).
        bool   coarseRates = true;
        /// El intercambio de cada nivel con su padre cada esto (s; sus τ son de 10-20 s). 0 = cada paso (lo de siempre).
        double exchangeEveryS = 0.0;
    };
    SeaLadder() = default;
    SeaLadder(const SeaLadder&) = delete;
    SeaLadder& operator=(const SeaLadder&) = delete;

    /// La escalera sobre `coarse` (de quien llama, que no debe moverse), sin niveles. El viento es el del grueso.
    void init(HosOcean& coarse, const Params& p);
    /// El LADO de un nivel de `n` celdas bajo `parent` por la regla de validez (ver la cabecera). `khOut`, si se da,
    /// recibe el k_máx·Hs del padre en λ < 2·L con ese lado (> khTarget = no hubo lado válido: se da el más pequeño;
    /// sin rejilla, lMax < lMin, también).
    static double sideFor(const HosOcean& parent, int n, double khTarget, double bandCells, double minRatio,
                          double* khOut = nullptr);
    /// LADO Y CELDAS de un nivel nuevo: la N más grande en [nMin, nMax] con lado válido; si ninguna, nMin en su lado
    /// más pequeño, marcado (`valid` false).
    /// `frameK` el corte del marco: π/L el de siempre; más alto si el padre está saturado (ver `frameFor`).
    struct Size { double length = 0.0; int n = 0; double kh = 0.0; bool valid = false; double frameK = 0.0; };
    /// EL MARCO SE QUEDA CON LA BANDA DEL PADRE (Andoni 31-10): el corte más bajo (≥ π/L, ≤ donde acaba lo del padre,
    /// `bandCells` celdas suyas) con el que lo del padre por encima cabe en la cota de un nivel (n, L):
    /// k_máx·Hs_padre(|k| > corte) ≤ khTarget. 0 si ni con toda la banda en el marco.
    static double frameFor(const HosOcean& parent, int n, double L, double khTarget, double bandCells);
    static Size sizeFor(const HosOcean& parent, int nMin, int nMax, double khTarget, double bandCells, double minRatio);
    /// El reparto entre hilos de los niveles (los de ahora y los que vengan; el grueso lo pone quien lo tiene).
    void setParallel(HosOcean::ParallelFor pf);
    /// EL VIENTO GIRA (o cambia): el del grueso y el de cada nivel (en sus ejes; los niveles no se giran: el mar
    /// corto responde como el largo, crece hacia allí y lo de antes sigue de fondo). `U` en los ejes del grueso.
    void setWind(const glm::dvec2& U);
    /// ¿Cabe otro nivel? (por `maxLevels` y por `minCellM`).
    bool canGrow() const;
    /// Añade un nivel bajo el más profundo, en su origen, con el viento a lo largo de su eje. `seed` ≠ 0: arranca con
    /// caos (`FineSea::seedChaos`, k_máx·Hs `seedKh`); 0: en calma. nullptr si no cabe.
    FineSea* addLevel(uint64_t seed = 0, double seedKh = 1.0);

    /// UN PASO de `dt` de todo: el grueso y cada nivel sobre el de encima (cada marco tomado antes de que su padre
    /// avance, ver `FineSea::advance`), luego el intercambio de cada nivel con su padre.
    void step(double dt);
    /// Lo mismo con el grueso avanzado POR QUIEN LLAMA (`advanceCoarse(coarse, dt)`, entre los marcos de antes y el
    /// avance de los niveles): en el juego el grueso va en la GPU y aquí hay su espejo (`HosOcean::carryLinear`).
    void step(double dt, const std::function<void(HosOcean&, double)>& advanceCoarse);

    int levels() const { return (int)m_levels.size(); }
    FineSea& level(int i) { return *m_levels[(size_t)i]; }
    const FineSea& level(int i) const { return *m_levels[(size_t)i]; }
    HosOcean& coarse() { return *m_coarse; }
    const HosOcean& coarse() const { return *m_coarse; }
    /// El mar sobre el que va el nivel i (el grueso para el 0).
    const HosOcean& parentOf(int i) const { return i == 0 ? *m_coarse : m_levels[(size_t)i - 1]->sea(); }
    /// Lo que es DE CADA UNO (i = −1 el grueso): |k| ∈ (kLo, kHi]; el más profundo, hasta el final.
    void ownedBand(int i, double& kLo, double& kHi) const;
    /// ⟨|∇η|²⟩ de lo que es suyo (i = −1 el grueso) y del mar entero (cada escala una vez).
    double ownedSlope(int i) const;
    double meanSquareSlope() const;
    /// k_máx·Hs de un nivel (la validez de HOS: ≤ 2).
    double validity(int i) const;
    /// Cuántas veces un nivel ha bajado su N por pasar `khLimit`.
    int coarsenings() const { return m_coarsened; }
    /// Cuántos niveles se han quitado por no valer ni en `nMin`, y hasta qué profundidad crece ya la escalera.
    int removals() const { return m_removed; }
    /// Cuántas veces un nivel ha pasado banda del padre a su marco para seguir valiendo, y cuánto se estira su marco:
    /// L·k_marco/π (1 = el de siempre, λ ≥ 2L; más = el marco lleva olas más cortas que 2L: aproximado).
    int framings() const { return m_framed; }
    double frameStretch(int i) const { return level(i).frameKMax() * level(i).sea().length() / 3.141592653589793; }
    int maxDepth() const { return m_maxDepth; }
    /// Quita los niveles por debajo de i (i = −1: todos) y lo que dejaron en su padre.
    void dropBelow(int i);

private:
    HosOcean* m_coarse = nullptr;
    Params m_p;
    std::vector<std::unique_ptr<FineSea>> m_levels;
    std::vector<HosOcean::SurfaceFrame> m_f0;
    std::vector<double> m_exAcc;   ///< el tiempo acumulado sin intercambio, por nivel
    HosOcean::ParallelFor m_par;
    int m_coarsened = 0, m_removed = 0, m_framed = 0, m_maxDepth = 1 << 30;
};

} // namespace Haruka::Physics::Fluid

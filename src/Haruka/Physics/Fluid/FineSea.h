#pragma once
/**
 * @file FineSea.h
 * @brief EL DOMINIO FINO DEL MAR ABIERTO (F2, Andoni 2026-10-30: diseño "dos lupas"): un trozo de HOS pequeño y de
 *        malla fina (`HosOcean`) que va PEGADO a un punto de la superficie de otro HOS más grueso.
 *
 * Por qué: el HOS desarrolla el potencial alrededor de z = 0 y diverge cuando k·η ≳ 2 (medido: el mar servido está en
 * k_máx·Hs = 1,02 con N 256; más malla en el mismo trozo no cabe). Las escalas cortas (las que ponen la pendiente del
 * mar y donde el viento mete la energía) van aquí, desarrolladas alrededor de la superficie GRUESA: su límite lo pone
 * solo la altura de las olas cortas.
 *
 * El trozo es MATERIAL (sigue al agua de la superficie gruesa: se mueve con su velocidad, se estira con su flujo) y en
 * su marco la gravedad es g + a_z de esa agua (`HosOcean::setRide`, test `hos_riding_modulation`: sale la modulación de
 * Longuet-Higgins y Stewart sin decirla). Del grueso solo entra lo "largo" frente al trozo (`frameKMax`); lo de escala
 * parecida a la del trozo es la banda que comparten (F3, aún no).
 *
 * RE-ANCLAJE: en un mar aleatorio un trozo material no vuelve a su forma (el estiramiento acumulado camina al azar: es
 * la mezcla). El trozo se re-ancla despacio a agua vecina: al estiramiento se le suma −ln(Lx/L0)/τ (τ ≫ periodo de las
 * olas largas, así la modulación de cada periodo queda entera), en la geometría y en el agua (coherente).
 *
 * F3, DE IDA Y VUELTA (`exchange`, Andoni 2026-10-30): UN DUEÑO POR ESCALA. Las dos copias de una escala que tienen
 * los dos mares son LAS MISMAS olas (no dos depósitos: conservar la suma doblaba la inercia y promediaba las fuentes, y
 * con la banda hasta 2·L vaciaba el pico del grueso en el trozo — medido y descartado).
 *  · λ ≥ `bandCells` celdas gruesas: las lleva el GRUESO. En el trozo, esos modos son una COPIA que sigue al grueso
 *    (energía por intervalo de |k| y dirección relajada a la suya con τ `exchangeS`, cada lado sus fases): es la
 *    salida que le faltaba al trozo (solo, amontonaba Hs hasta salirse de la validez de HOS).
 *  · De `bandCells` a `sourceCells` celdas gruesas (donde el grueso ya no da viento: no resuelve ni la forma de la ola
 *    ni lo que la frena) el grueso apaga SUS fuentes y recibe LAS DEL TROZO: lo que el aire mete y la rotura quita,
 *    medido término a término en el trozo (`HosOcean::sourceTendency`), como tasa por ola y por intervalo
 *    (promediada `rateAvgS`), sobre la copia (que tiene la amplitud del grueso).
 *  · Más corto: solo el trozo.
 * LA CASCADA DESDE LO CORTO: lo no lineal del trozo en la copia en que entra al menos una ola más corta que ella (la
 * diferencia entre la tendencia no lineal del estado entero y la del estado sin lo corto): el grueso no la puede
 * calcular (no tiene esas olas). Se mide siempre; con `cascade` pasa al grueso como tasa en toda la copia.
 * La dirección de cada ola sale de su par (η̂, φ̂): A = ½(η̂ + i·ω/g·φ̂) va hacia +k, B hacia −k.
 *
 * ⚠️ El trozo se llama a sí mismo desde `setRide` (captura `this`): no mover un FineSea tras `init`.
 * Sin viento relativo aún (el aire sopla con U, no con U − u de la superficie: ±5 % a 10 m/s). Sin cizalla (el trozo
 * no se tuerce: sus ejes van con el viento, donde está casi todo el estiramiento).
 */
#include <cstdint>
#include <glm/glm.hpp>
#include <vector>
#include "Haruka/Physics/Fluid/HosOcean.h"

namespace Haruka::Physics::Fluid {

class FineSea {
public:
    struct Params {
        HosOcean::Params fine;              ///< el trozo fino (n, lado L0, orden)
        double frameKMax = 0.0;             ///< los modos del grueso que dan el marco (0 = π/L0: λ ≥ 2·L0)
        double reanchorS = 60.0;            ///< τ del re-anclaje (s)
        glm::dvec2 axis{ 1.0, 0.0 };        ///< el eje x del trozo en el grueso (unitario; el del viento)
        double exchangeS = 0.0;             ///< τ con que la copia del trozo sigue al grueso (s; 0 = sin F3)
        double bandCells = 3.0;             ///< el grueso lleva λ ≥ estas celdas suyas (lo de menos lo come su
                                            ///< sumidero de la cola)
        double sourceCells = HosOcean::kWindPointsPerWave;   ///< hasta aquí (celdas gruesas) las fuentes son del trozo
        double rateAvgS = 10.0;             ///< promedio de las tasas medidas (s): el trozo tiene pocas olas por intervalo
        bool cascade = false;               ///< pasar al grueso también la CASCADA desde lo corto (ver `exchange`)
        /// Medir y dar al grueso las tasas de las fuentes (1 y 2 de `exchange`) y medir la cascada aunque no vaya
        /// (`lastExchange`). Lo de siempre: sí. En el juego, el nivel 0 bajo el espejo de la GPU no las da (aún no
        /// llegan a la GPU: F4b) y nadie lee la medida: es la mitad del coste de `exchange`.
        bool sendRates = true, measureCascade = true;
    };
    /// La copia (λ ≥ bandCells celdas gruesas) en cada lado (energía por área y densidad, m³/s²), y las fuentes que
    /// el trozo da al grueso (intervalos con tasa, su tasa media pesada por energía, 1/s).
    struct BandStats {
        double fine = 0.0, coarse = 0.0;
        int bins = 0;                              ///< intervalos de la copia con algo en los dos lados
        int sourceBins = 0;
        double meanRate = 0.0;
        /// Potencias (por área, m³/s³, promediadas) que entran en la copia del trozo: la de sus fuentes (en la banda de
        /// fuentes) y la de la CASCADA desde lo corto (en toda la copia: lo no lineal en que entra al menos una ola
        /// más corta que la copia, que el grueso no tiene), y la tasa media de la cascada (1/s).
        double sourcePower = 0.0, cascadePower = 0.0, cascadeRate = 0.0;
        std::vector<double> fineBins, coarseBins;  ///< la copia por intervalo (solo `band`)
    };
    void init(const Params& p, const glm::dvec2& startPos);
    HosOcean& sea() { return m_sea; }
    const HosOcean& sea() const { return m_sea; }
    const glm::dvec2& position() const { return m_pos; }
    void setPosition(const glm::dvec2& p) { m_pos = p; }
    double frameKMax() const { return m_kMax; }
    /// El eje x del trozo en los ejes de su padre (unitario).
    const glm::dvec2& axis() const { return m_p.axis; }
    /// EL MARCO SE QUEDA CON MÁS (Andoni 31-10: "banda del padre al marco"): bajo un padre saturado la copia de su banda
    /// en la cota del trozo ya lo saca de la validez de HOS. Con un corte más alto, esos modos van en el marco (lineal,
    /// afín: aproximado cuando λ no es ≫ L) y salen de la cota: se vacían ahora y en cada paso.
    void setFrameKMax(double k);
    /// El marco del grueso en el punto del trozo AHORA (llamar antes de avanzar el grueso).
    HosOcean::SurfaceFrame frame(const HosOcean& coarse) const { return coarse.frameAt(m_pos.x, m_pos.y, m_kMax); }
    /// UN PASO EXTERIOR de `dt`: `f0` el marco al empezar (`frame` antes de avanzar el grueso), y el grueso ya
    /// avanzado `dt`. El punto se mueve con la velocidad media; el marco del RK4 se interpola en el tiempo.
    void advance(double dt, const HosOcean::SurfaceFrame& f0, const HosOcean& coarseAfter);
    /// F3 durante `dt` (ver la cabecera), tras `advance`: la copia sigue al grueso y el grueso recibe las fuentes del
    /// trozo para su próximo paso. Sin `exchangeS`, nada.
    void exchange(HosOcean& coarse, double dt);
    /// La copia medida sin tocar nada.
    BandStats band(const HosOcean& coarse) const;
    const BandStats& lastExchange() const { return m_last; }
    /// La pendiente cuadrática media de este trozo, ⟨|∇η|²⟩ (para comparar con Cox y Munk).
    double meanSquareSlope() const;
    /// CAOS CON SEMILLA (Andoni 2026-10-30: "se puede crear caos y así reducir la cantidad de días"): en vez de la
    /// calma, todos los modos a los que el trozo da viento (|k| ≤ windKMax) con la MISMA amplitud y fase al azar
    /// —ninguna forma de espectro—, φs = 0, de k_máx·Hs `khMaxHs` (la regla de validez de HOS es ≤ 2; sembrar por
    /// pendiente, 0,1, dio k_máx·Hs ≈ 7 y NaN en el primer paso). Lo más corto no se siembra: ahí no entra el viento.
    /// Solo condición inicial: si desde aquí y desde la calma se llega a lo mismo, es la física.
    void seedChaos(uint64_t seed, double khMaxHs = 1.0);

private:
    HosOcean   m_sea;
    Params     m_p;
    glm::dvec2 m_pos{ 0.0 }, m_b{ 0.0, 1.0 };
    double     m_kMax = 0.0;
    // El marco del paso en curso (en los ejes del trozo), de su principio a su final.
    double m_t0 = 0.0, m_dt = 0.0;
    HosOcean::Ride m_r0, m_r1;
    HosOcean::Ride toRide(const HosOcean::SurfaceFrame& f) const;
    void clearFramed();   ///< vacía los modos de la cota que lleva el marco (0 < |k| ≤ m_kMax)
    BandStats m_last;
    // Intervalos de |k| (logarítmicos, `nr`) × dirección (8) en los ejes del grueso (ax, bx: los del mar en él).
    static constexpr int kCopyBins = 4, kSourceBins = 3, kDirBins = 8;
    struct Band { double kLo = 0.0, kHi = 0.0; int nr = 1; };
    Band copyBand(const HosOcean& coarse) const;     ///< del corte del marco a bandCells celdas gruesas
    Band sourceBand(const HosOcean& coarse) const;   ///< de sourceCells a bandCells celdas gruesas
    void binEnergy(const HosOcean& sea, const glm::dvec2& ax, const glm::dvec2& bx, const Band& b,
                   std::vector<double>& e) const;
    void scaleBins(HosOcean& sea, const glm::dvec2& ax, const glm::dvec2& bx, const Band& b,
                   const std::vector<double>& f) const;
    std::vector<double> m_srcNum, m_srcDen;   ///< promedios de dE/dt de las fuentes y de E, por intervalo
    std::vector<double> m_casNum, m_casDen;   ///< lo mismo para la cascada, por intervalo de la copia
};

} // namespace Haruka::Physics::Fluid

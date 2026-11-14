#pragma once
/**
 * @file ApicFluid.h
 * @brief UN LIQUIDO 3D EN LA GPU (APIC sobre rejilla MAC, `assets/shaders/apic_fluid.comp`).
 *
 * Andoni, 2026-10-19: "los rollos deberian de ser generados por fisicas normal no porque sean olas
 * ... asi son torvellinos etc ... que la fisica de liquidos sea una". Este solver no sabe qué es una
 * ola: rollos, remolinos y salpicaduras tienen que SALIR de gravedad + incompresibilidad + lecho +
 * lo que empuje el agua por el borde (aquí una pared móvil, la pala de un tanque de olas).
 *
 * El estado vive en la GPU y es la ÚNICA verdad: no hay gemelo en CPU. `readParticles` existe para
 * los tests y para quien necesite muestrear (física de cuerpos flotando), no para recalcular.
 *
 * Parche local: x a lo largo, y arriba, z de través (periódico). Coordenadas en metros, locales.
 */
#include <cstdint>
#include <vector>
#include <glm/glm.hpp>
#include "Haruka/Physics/Fluid/AirOnWater.h"

#include "Haruka/RHI/RHIResources.h"

namespace Haruka { namespace RHI { class Context; class Device; } }

namespace Haruka::Physics::Fluid {

class ApicFluid {
public:
    struct Config {
        int   nx = 64, ny = 32, nz = 4;   ///< celdas
        float dx = 0.05f;                 ///< lado de celda (m)
        float dt = 0.005f;                ///< paso (s)
        float gravity = 9.81f;
        int   perCell = 8;                ///< partículas por celda al sembrar: 8 (2×2×2) o 27 (3×3×3)
        /// Corrección de la DERIVA DE VOLUMEN (el agua se comprime despacio sin ella): como divergencia
        /// objetivo (fracción del exceso por paso, con `densityBand` de banda muerta), y/o por POSICIÓN
        /// (`densityPos`: desplazamiento = densityPos·dx²·∇exceso, sin dar velocidad). Ver `P_DIV`/`P_G2P`.
        float densityGain = 0.0f, densityBand = 0.03f, densityPos = 0.0f;   // medido: por posición apagaba la ola
        /// θ mínimo del fluido fantasma (fracción de celda hasta la superficie, de la cota de la columna).
        /// 1 = superficie de PRIMER ORDEN (la presión del aire en el centro de la celda de aire): estable
        /// aunque la ola rompa. < 1 es sub-celda, pero con olas que rompen la cota de la columna deja de
        /// ser la superficie y un mar de partida EXPLOTABA (×4–×10 en 2000 pasos con 0,1–0,5, medido).
        /// Hasta tener una superficie de verdad (campo de distancia), las olas pequeñas se resuelven con
        /// celdas más finas, no con esto.
        float surfaceThetaMin = 0.1f;
        /// De qué sale la SUPERFICIE (tipo de celda, θ, cota): del campo suave de densidad (umbral 0,5)
        /// o de la distancia de Zhu y Bridson (con bultos si hay pocas partículas: medido, 0,19 m de
        /// "Hs" en un mar en calma con la partícula más alta a 0,015 m).
        bool  surfaceFromDensity = true;
        /// Proporción de FLIP mezclada con APIC (0 = APIC puro, que difumina un poco cada paso). Medido en
        /// el banco (ola lineal, celdas de 20 cm): pérdida por periodo 7,8 % con 0 · 3,3 % con 0,9 · 2,2 %
        /// con 0,97; con celdas de 10 cm y 0,97, FLIP mete ruido (calma a 0,14 m/s) y pierde un 9 %.
        float flip = 0.9f;
        float sor = 1.7f;                 ///< ω del Gauss-Seidel rojo-negro
        int   pressureIters = 60;
        /// Pared móvil en x: x(t) = stroke/2·(1 + tanh((t − t0)/tau)). stroke 0 = pared quieta en 0.
        float wallStroke = 0.0f, wallT0 = 1.0f, wallTau = 0.3f;
        /// Cota del lecho por columna (nx·nz, índice k·nx + i), en m desde el fondo del parche.
        std::vector<float> bed;
        float fillLevel = 0.5f;           ///< se siembra líquido entre el lecho y esta cota
        /// Cota de llenado POR COLUMNA (nx·nz, k·nx + i); vacío = `fillLevel` en todas. Es el estado
        /// INICIAL del agua (un test lo usa para soltar una superficie no plana), no una fuerza.
        std::vector<float> fill;
        bool  periodicZ = false;          ///< través periódico (tanque de prueba) o con paredes
        bool  periodicX = false;          ///< también a lo largo: un AZULEJO de mar abierto que se repite
        /// Esponja de los bordes ABIERTOS (x siempre; z si no es periódico): el agua de fuera está en
        /// reposo y lo que llega se frena en vez de rebotar contra la pared del parche. 0 = sin esponja.
        float spongeWidth = 0.0f, spongeRate = 0.0f;
    };

    /// Un sólido que se mueve y empuja el agua (un cuerpo, el jugador): esfera en coordenadas locales.
    struct Sphere { glm::vec3 center; float radius; glm::vec3 velocity; };
    static constexpr int kMaxSpheres = 16;

    struct ParticleState { glm::vec3 x; glm::vec3 v; };

    ApicFluid() = default;
    ~ApicFluid() { shutdown(); }
    ApicFluid(const ApicFluid&) = delete;
    ApicFluid& operator=(const ApicFluid&) = delete;

    bool init(RHI::Device* dev, const Config& cfg);
    void shutdown();

    /// Lo que empuja el agua desde fuera, por frame (antes de `step`). `windAccel`: aceleración de
    /// la capa de superficie (m/s², x y z locales) = esfuerzo del viento / (ρ agua · dx).
    void setForcing(const glm::vec2& windAccel, const std::vector<Sphere>& spheres);
    /// EL VIENTO COMO PRESIÓN DEL AIRE sobre la superficie (lo que levanta olas): `windMS` en x y z
    /// locales; `sheltering` = s de Jeffreys (ver `AirOnWater::kShelter`); `phillips` = amplitud de las ráfagas en ρa·u*².
    void setWind(const glm::vec2& windMS, float sheltering = (float)AirOnWater::kShelter, float phillips = (float)AirOnWater::kPhillips);

    /// EL AGUA DE FUERA por el borde abierto: `source` (p. ej. el azulejo de mar, periódico en x y z)
    /// manda su velocidad en una franja de `width` m junto a los bordes no periódicos. Marco: un punto de aquí cae en la fuente en xz_f = R(θ)·xz/scale + offset,
    /// y_f = y/scale + yOffset; la velocidad vuelve girada y ×√scale (Froude). `nullptr` la quita.
    /// La fuente tiene que dar su paso ANTES que éste en cada frame.
    /// La franja usa el perfil de Jacobsen (0 dentro, 1 en el borde); el agua que falta entra por el
    /// borde hasta la cota de la fuente y la que sale se retira (BORDE ABIERTO).
    struct Inflow { float width = 0.0f, angle = 0.0f, scale = 1.0f, yOffset = 0.0f; glm::vec2 offset{ 0.0f }; };
    void setInflow(const ApicFluid* source, const Inflow& in);
    /// LA MISMA ENTRADA, pero desde un nivel PROMEDIADO EN LA VERTICAL (`WaterColumns`, el mar): una cota y una velocidad
    /// por columna de ESTE líquido. Nada de olas aquí: si la fuente trae una, entra; lo que haga después es de este solver.
    /// `width` = ancho de la franja (m). `width` ≤ 0 la quita.
    void setInflowColumns(float width);
    /// Cada frame, antes de `step` (nx·nz, índice k·nx + i). `eta`: cota de la superficie en m desde el fondo del parche
    /// (por debajo del lecho = seco). `vel`: (u, vertical EN LA SUPERFICIE, w).
    void updateInflowColumns(const std::vector<float>& eta, const std::vector<glm::vec3>& vel);
    RHI::BufferHandle faces() const { return m_faces; }

    /// ASIENTA el agua recién sembrada: `steps` pasos con amortiguación global fuerte, sin viento ni
    /// cuerpos, y el reloj vuelve a 0. Sin esto, el reparto con jitter de la siembra se reacomoda y ese
    /// movimiento sigue dando vueltas en un dominio sin pérdidas (un azulejo): ~2 cm de "Hs" en calma.
    /// Lo graba en frames propios (como `readParticles`).
    void settle(int steps = 200);

    /// Graba `steps` pasos en `ctx` (fuera de un render pass). Cada paso son ~10 + 2·iteraciones
    /// dispatches: quien llama reparte los pasos entre frames (`dispatchesPerStep`).
    void step(RHI::Context* ctx, int steps = 1);
    int  dispatchesPerStep() const { return 19 + 2 * m_cfg.pressureIters; }

    /// Campo de DENSIDAD en los nodos (≈ 1 dentro, 0 fuera) para dibujar la superficie: nodos
    /// `fieldDims()` (x más rápido, z periódico), separados `dx`. Fuera del paso: se llama al dibujar.
    void buildField(RHI::Context* ctx);
    RHI::BufferHandle field() const { return m_field; }
    glm::ivec3 fieldDims() const { return { m_cfg.nx + (m_cfg.periodicX ? 0 : 1), m_cfg.ny + 1, m_cfg.nz + (m_cfg.periodicZ ? 0 : 1) }; }
    /// Cota de la superficie por columna (nx·nz floats, índice k·nx + i, m desde el fondo del parche):
    /// lo que la física de cuerpos y los tests leen del agua.
    RHI::BufferHandle surface() const { return m_surface; }
    bool readSurface(std::vector<float>& eta);
    /// Para el BANCO DE VERIFICACIÓN: las caras de velocidad (u | v | w, tras la proyección) y los tipos
    /// de celda (0 aire · 1 líquido · 2 sólido). Con eso la CPU mide la divergencia que dejó la presión.
    bool readGrid(std::vector<float>& faces, std::vector<uint32_t>& cellTypes);

    /// Copia las partículas a la CPU (dos frames: copia + espera). Para tests y muestreo.
    bool readParticles(std::vector<ParticleState>& out);

    int particleCount() const { return m_numParticles; }
    double simTime() const { return m_time; }
    const Config& config() const { return m_cfg; }

private:
    void dispatchPass(RHI::Context* ctx, int pass, int color, uint32_t threads);

    RHI::Device* m_dev = nullptr;
    Config m_cfg;
    int m_numParticles = 0;
    int m_perCellSeeded = 8;
    double m_time = 0.0;
    RHI::PipelineHandle m_pipe{};
    void bindAll(RHI::Context* ctx);
    void uploadParams();

    // Un UBO por pase (0..18) + el segundo color de la presión + la segunda capa de la extrapolación.
    static constexpr int kPassUbos = 21;
    RHI::BufferHandle m_params{}, m_passUbo[kPassUbos]{}, m_particles{}, m_accum{}, m_faces{},
                      m_count{} /* [cuentas | tipo] */, m_pressure{} /* [presión | lado derecho | φ] */,
                      m_bed{}, m_state{}, m_nodeAcc{}, m_field{}, m_solids{}, m_surface{}, m_free{}, m_sdfAcc{};
    int m_seeded = 0;             ///< partículas vivas al sembrar (el resto del buffer son huecos libres)
    glm::vec2 m_wind{ 0.0f };
    glm::vec4 m_air{ 0.0f };
    float m_dampAll = 0.0f;
    const ApicFluid* m_inSrc = nullptr;
    RHI::BufferHandle m_inColVel{}, m_inColSurf{};   ///< la fuente de columnas (`setInflowColumns`)
    float m_inColWidth = 0.0f;
    Inflow m_in;
    int m_numSpheres = 0;
};

} // namespace Haruka::Physics::Fluid

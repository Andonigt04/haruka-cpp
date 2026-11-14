#pragma once
/**
 * @file World/Water/LiquidPatch.h
 * @brief EL LIQUIDO 3D EN EL MUNDO: un parche de `Physics::Fluid::ApicFluid` anclado al planeta bajo
 *        la cámara, con su superficie dibujada como agua (`Renderer::IsoSurface` + water_surface.frag).
 *
 * Andoni, 2026-10-19: el parche "debería ser por ms, no por distancia". Nada aquí es un radio:
 *   · el LADO DE CELDA sale de los PÍXELES (una celda ≈ `kCellPx` px a la altura del ojo sobre el agua);
 *   · el LARGO sale de la ola (media ola de pico, para que quepa el frente que rompe) y va a lo largo de la pendiente
 *     del fondo, hacia donde se acorta el agua (o con el viento, si no hay pendiente);
 *   · el ANCHO sale del PRESUPUESTO: se miden los ms de GPU del líquido (paso + superficie + dibujo) y el número de
 *     celdas se escala hasta gastar `kBudgetMs`. Es una FRANJA periódica de través.
 *
 * Qué lo mueve, y solo lo que se queda en el diseño final ("quitar lo que no se vaya a utilizar"):
 *   · la gravedad sobre el lecho DE VERDAD (el suelo que se pisa, `TerrainSampler::heightAt`);
 *   · el VIENTO del clima tirando de la superficie;
 *   · los CUERPOS de la física como esferas sólidas que lo empujan;
 *   · EL MAR POR EL BORDE (`ApicFluid::setInflowColumns`): la misma cota que se dibuja y se nada
 *     (`sampleWaterLevel`) y su velocidad entran por una franja abierta. Nada aquí sabe qué es una ola:
 *     si el mar trae una y este fluido la resuelve, lo que haga al romper es suyo.
 *
 * UN SOLO AGUA EN CADA SITIO (Andoni, 05-11: "no quiero dos capas"): donde está la franja, solo se dibuja y se nada ella
 * (`PlanetarySystem::setWaterOwner`). Su borde lee el agua de fuera, nunca la suya.
 *
 * ⚠️ APAGADO POR DEFECTO (`GraphicsSettings::liquid`, `Liquid=`, consola `liquido 0|1`). Andoni:
 * "no debería de haber dos renders" — y tampoco recortes. Este líquido será EL agua (mar, lagos, ríos)
 * cuando cubra todo; hasta entonces no se dibuja junto al agua de siempre.
 *
 * ⚠️ El fondo del parche es SÓLIDO aunque el mar sea hondo (`kMaxDepthM`): una ola mucho más larga que esa
 * profundidad la nota como si fuera un bajío. Donde el fondo real entra en el parche (la costa) no hay ese problema.
 *
 * ⚠️ Al RECOLOCARSE (la cámara se fue lejos del centro, o el controlador pidió otro tamaño) el parche
 * se re-siembra en reposo: el agua de dentro se pierde. Con histéresis y como mucho cada 2 s.
 */
#include <cmath>
#include <limits>
#include <memory>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/Physics/Fluid/ApicFluid.h"
#include "Haruka/Renderer/IsoSurface.h"

namespace Haruka { namespace Core { class Camera; } }
namespace Haruka { namespace RHI { class Context; } }
namespace Haruka::Physics { class PhysicsEngine; }
namespace Haruka::World::Planet { class PlanetarySystem; }

namespace Haruka::World::Water {

class LiquidPatch {
public:
    struct Frame {
        Core::Camera*            camera  = nullptr;
        Planet::PlanetarySystem* planets = nullptr;
        Physics::PhysicsEngine*  physics = nullptr;   ///< cuerpos = esferas sólidas (puede ser null)
        glm::vec3 wind{ 0.0f };                       ///< viento del clima (m/s, marco del planeta)
        float dt = 0.016f;
        int   viewH = 1080;
        float aspect = 16.0f / 9.0f;
    };

    static constexpr double kBudgetMs = 24.0;         ///< `HARUKA_LIQUID_BUDGET_MS` para medir otro
    static constexpr int    kMinWidthCells = 8;       ///< la franja no baja de aquí aunque no quepa en el presupuesto
    static constexpr double kMinLengthM = 12.0, kMaxLengthM = 60.0;
    static constexpr float  kCellPx = 6.0f;           ///< una celda ≈ 6 px a la altura del ojo
    static constexpr int    kMaxCells = 1500000;      ///< tope de memoria
    static constexpr int    kMinCells = 16 * 16 * 12;
    static constexpr int    kStartCells = 60000;      ///< de ahí, el lazo lo lleva al presupuesto
    static constexpr double kSettleS = 1.0;           ///< tras re-sembrar, s sin creerse el tiempo medido

    ~LiquidPatch() { shutdown(); }

    /// Compute, FUERA del render pass: coloca/re-siembra, empuja y avanza el líquido, y extrae la malla.
    void prepare(RHI::Context* ctx, const Frame& f);
    /// En el pase de escena (al final, transparente).
    void draw(RHI::Context* ctx, const Frame& f);
    void shutdown();
    /// Apagado por el ajuste: suelta la simulación (su memoria de GPU).
    void disable();

    bool active() const { return m_active; }

private:
    bool ensureGpu();
    bool rebuild(const Frame& f, float dx, int nCells);
    /// Lee el mar en las columnas del parche (`all`) o solo en la franja del borde, de una muestra cada
    /// `m_inStride` columnas e interpolando en medio.
    void sampleSea(const Frame& f, bool all);
    /// `HARUKA_LIQUID_PROBE=<carpeta>`: mide, sin parar el frame, si hay agua sobre un bolsillo de aire en el campo del
    /// propio líquido (registro y perfil PGM). Solo para ver el rizo: apagado no cuesta nada.
    void probeCurl(RHI::Context* ctx);
    /// Pasa a la física la cota de la franja (lectura de la GPU sin parar el frame) y declara su zona como suya.
    void publishOwner(RHI::Context* ctx, const Frame& f);

    std::unique_ptr<Physics::Fluid::ApicFluid> m_sim;
    Renderer::IsoSurface m_iso;
    bool m_gpuReady = false, m_active = false;
    RHI::PipelineHandle m_pipe{};
    RHI::BufferHandle m_drawUbo{};
    double m_msSmooth = 0.0;      ///< ms de GPU del parche ACTUAL (media), 0 = aún sin medida

    // El marco del parche (mundo, m): origen = esquina (0,0,0) de la rejilla; Y = vertical.
    glm::dvec3 m_origin{ 0.0 }, m_axisX{ 1, 0, 0 }, m_axisY{ 0, 1, 0 }, m_axisZ{ 0, 0, 1 };
    float  m_dx = 0.0f;
    int    m_cells = 0;
    double m_depthM = 0.0;        ///< agua simulada bajo el nivel de reposo (m)
    double m_lastBuild = -1e9, m_acc = 0.0, m_lastLog = -1e9, m_clock = 0.0;

    // EL MAR POR EL BORDE (columnas del parche, k·nx + i).
    int    m_nx = 0, m_ny = 0, m_nz = 0, m_inStride = 1, m_inBand = 0;
    double m_baseM = 0.0, m_inPrevClock = -1.0;   ///< cota del fondo del parche sobre el radio del planeta (m)
    std::vector<float> m_inEta, m_inEtaPrev, m_inRate;
    std::vector<glm::vec3> m_inVel;
    std::vector<glm::vec3> m_inNode;              ///< (cota, u, w) en los nodos de muestreo

    /// Lo que lee la física: sin puntero a este objeto, puede sobrevivirle dentro de `PlanetarySystem`.
    struct OwnerState {
        std::vector<float> eta;
        int nx = 0, nz = 0;
        double dx = 0.0, baseM = 0.0;
        glm::dvec3 origin{ 0.0 }, axisX{ 0.0 }, axisZ{ 0.0 };
    };
    std::shared_ptr<OwnerState> m_owner;
    Planet::PlanetarySystem* m_ownerPlanets = nullptr;
    RHI::BufferHandle m_surfBuf{};
    RHI::FenceHandle  m_surfFence{};
    size_t m_surfBytes = 0;

    RHI::BufferHandle m_probeBuf{};
    RHI::FenceHandle  m_probeFence{};
    size_t m_probeBytes = 0;
    glm::ivec3 m_probeDims{ 0 };
    double m_probeLast = -1e9, m_probeBest = 0.0;
    int    m_probeShot = 0;
};

} // namespace Haruka::World::Water

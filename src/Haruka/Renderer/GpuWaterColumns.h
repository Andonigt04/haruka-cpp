#pragma once
/**
 * @file GpuWaterColumns.h
 * @brief EL PASO DE LAS COLUMNAS DE AGUA EN LA GPU (fase 2 del coste del agua; M1: hidrostático, M2: advección
 *        y aire, M3: presión no hidrostática sin matriz).
 *        `assets/shaders/water_columns.comp` + `water_columns_nh.comp`, enchufado con `WaterColumns::setExternalStep`.
 *
 * La CPU (`WaterColumns`) sigue siendo la dueña: topología (teselas, tuberías de borde, unir/partir),
 * sueño, CFL, y la REFERENCIA (servidor, tests). Aquí solo se hacen los subpasos de un paso: se compacta
 * lo que se calcula (teselas con hueco de scratch), se sube, se despacha y se devuelve `h` y los caudales.
 * M1-M3: SÍNCRONO (`step`). M4: `launch` en el frame del juego + `collect` frames después, sin parar
 * el frame. Aún sube todo lo que se calcula en cada paso (subir solo lo que cambia: pendiente).
 */
#include <cstdint>
#include <vector>

#include "Haruka/Physics/Fluid/WaterColumns.h"
#include "Haruka/RHI/RHIResources.h"

namespace Haruka { namespace RHI { class Context; class Device; } }

namespace Haruka::Renderer {

class GpuWaterColumns {
public:
    using Columns = Physics::Fluid::WaterColumns;
    GpuWaterColumns() = default;
    GpuWaterColumns(const GpuWaterColumns&) = delete;
    GpuWaterColumns& operator=(const GpuWaterColumns&) = delete;
    ~GpuWaterColumns() { shutdown(); }

    bool init(RHI::Device* dev);
    void shutdown();
    bool ready() const { return m_dev && RHI::valid(m_pipe); }

    /// `substeps` subpasos de `h` segundos sobre la vista (ver `WaterColumns::ExternalStep`), SÍNCRONO:
    /// abre y cierra sus propios frames y espera (tests, herramientas). En el juego, `launch` + `collect`.
    bool step(Columns::ExternalStepView& v, double h, int substeps);
    /// M4, EN EL FRAME DEL JUEGO sin pararlo: compacta, sube y GRABA los subpasos y las copias de vuelta en
    /// el frame de `c` (fuera de un render pass), y pide una fence que salta detrás de ese frame. La vista
    /// tiene que seguir viva y sin cambios hasta `collect`.
    bool launch(RHI::Context* c, Columns::ExternalStepView& v, double h, int substeps);
    enum class Poll { Idle, Pending, Done, Failed };
    /// ¿Acabó lo lanzado? `wait` = false solo mira (frames después de `launch`); Done = la vista ya tiene
    /// lo mismo que deja `step`. Failed = no se pudo (la vista cambió, o la GPU no acabó en 10 s).
    Poll collect(RHI::Context* c, Columns::ExternalStepView& v, bool wait);
    bool pending() const { return RHI::valid(m_fence); }
    /// Lo que tardó el último paso síncrono (ms de pared: compactar, subir, despachar, esperar, devolver).
    double lastMs() const { return m_lastMs; }
    /// ms de CPU del último `launch` (compactar + subir + grabar) y del último `collect` que acabó (devolver).
    double launchMs() const { return m_launchMs; }
    /// Bytes que subió el último `launch` (solo los tramos que cambiaron).
    size_t lastUploadBytes() const { return m_upBytes; }
    double collectMs() const { return m_collectMs; }
    /// Vueltas del solve no hidrostático que se despachan por subpaso (las de después de converger no
    /// hacen nada). Sale de las que hicieron falta en el paso anterior (ver `step`).
    int nhBudget() const { return m_nhBudget; }
    /// Si algún subpaso del último paso se quedó sin converger dentro del presupuesto.
    bool nhShort() const { return m_nhShort; }
    /// Del último subpaso: incógnitas y |b|² del sistema no hidrostático (para carear con la CPU).
    int nhLastUnknowns() const { return m_nhLastN; }
    double nhLastB2() const { return m_nhLastB2; }

private:
    /// Un buffer de la GPU, su buffer de subida (Upload) y el ESPEJO de lo que la GPU ya tiene en él.
    struct Buf { RHI::BufferHandle h{}; size_t cap = 0; RHI::BufferHandle stage{}; size_t stageCap = 0; std::vector<uint8_t> mirror; };
    bool fit(Buf& b, size_t bytes, bool readback = false);
    bool upload(RHI::Context* c, Buf& b, const void* data, size_t bytes);
    bool uploadRanges(RHI::Context* c, Buf& b, const void* data, size_t bytes, const std::vector<RHI::BufferCopyRegion>& rs);
    std::vector<RHI::BufferCopyRegion> m_rStat, m_rMan, m_rWind, m_rGeo, m_rNh;   ///< tramos cambiados (ver `launch`)
    static constexpr size_t kChunk = 4096;     ///< tramo de comparación de `upload`
    std::vector<RHI::BufferCopyRegion> m_regions;
    size_t m_upBytes = 0;
    void pass(RHI::Context* c, RHI::BufferHandle ubo, uint32_t threads);
    void bindMain(RHI::Context* c);
    void bindNh(RHI::Context* c);

    RHI::Device*        m_dev = nullptr;
    RHI::PipelineHandle m_pipe{}, m_nhPipe{};
    RHI::BufferHandle   m_params{};
    static constexpr int kPasses = 11;
    RHI::BufferHandle   m_passUbo[kPasses]{};
    static constexpr int kNhSlots = 22;   // 12 pases propios + los del solve (`lib/bicgstab.glsl`) + Padé
    RHI::BufferHandle   m_nhUbo[kNhSlots]{};
    // Por binding (2..16, en orden) y los de lectura.
    Buf m_cH, m_cStat, m_cMan, m_cVec, m_cFA, m_cWind, m_sFlags, m_aScr, m_lQ, m_lGeo, m_bQ, m_bAB, m_bGeo, m_cbOff, m_cb;
    Buf m_nhCell, m_nhLink, m_nhVec, m_nhPart, m_nhScal;
    Buf m_rH, m_rLQ, m_rBQ, m_rNhCell, m_rNhScal;
    // Lo compactado (se reusa entre pasos).
    std::vector<double>    m_h, m_stat, m_lq, m_bq;   // m_stat: 4 por celda (lecho, área, 1/área, ráfagas)
    std::vector<float>     m_man, m_wind;             // 4 por celda (n, suelo, —, —) · 8 por celda (U, τ)
    std::vector<float>     m_lgeo, m_bgeo;            // 8 por interior (POR HUECO de scratch) · 12 por borde
    std::vector<int32_t>   m_flags, m_aSc, m_bab, m_off, m_list;
    std::vector<double>    m_nhc;                     // 6 por celda (ver water_columns_nh.comp)
    // Lo del lanzamiento anterior (ver `launch`: sin cambios, lo estático no se rehace ni se compara).
    uint64_t               m_lastEpoch = 0, m_lastCpuSteps = 0;
    std::vector<int>       m_lastScr, m_lastAwake;
    int                    m_lastScrSlots = -1, m_lastNb = -1;
    bool                   m_nhMirrorPending = false;   ///< el espejo del estado NH está aún en el buffer de vuelta
    bool                   m_lastAir = false;
    std::vector<int>       m_slotOwner, m_owner;   ///< la tesela de cada hueco de scratch (antes / ahora)
    std::vector<char>      m_moved;                ///< ¿cambió de dueño el hueco en este lanzamiento?
    bool                   m_prevNh = false;       ///< ¿el lanzamiento anterior llevaba el estado NH?
    size_t                 m_pendBytesNhLast = 0;  ///< lo que tiene el buffer de vuelta del estado NH
    int                    m_nhBudget = 16;
    bool                   m_nhShort = false;
    int                    m_nhLastN = 0;
    double                 m_nhLastB2 = 0.0;
    double              m_lastMs = 0.0, m_launchMs = 0.0, m_collectMs = 0.0;
    // Lo lanzado y aún sin recoger.
    RHI::FenceHandle    m_fence{};
    RHI::Context*       m_ctx = nullptr;   ///< el de `launch` (vive lo que el device): para soltar la fence
    bool                m_pendNh = false;
    size_t              m_pendBytesH = 0, m_pendBytesLQ = 0, m_pendBytesBQ = 0, m_pendBytesNh = 0;
    int                 m_pendAw = 0, m_pendNb = 0;
};

} // namespace Haruka::Renderer

#pragma once
/**
 * @file GpuCellSort.h
 * @brief Ordena en la GPU registros (partículas) por la CELDA de su posición, con los muertos al final:
 *        `assets/shaders/cell_sort.comp`. Dentro del frame, sin esperas.
 *
 * GENÉRICO: un registro son `stride` vec4 y su posición es el xyz del primero (vivo si .w ≥ 0,5). `sort` lee de `in` y
 * escribe en `out`; quien lo usa intercambia los dos buffers. Para qué: los pases por partícula van por caché; con las
 * partículas barajadas (lo que deja el tiempo) el paso del líquido de la franja costaba +50 % (`ApicFluidCost`,
 * `APIC_SHUFFLE`, 18-11).
 */
#include <cstdint>

#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHIResources.h"

namespace Haruka { namespace RHI { class Context; class Device; } }

namespace Haruka::Renderer {

class GpuCellSort {
public:
    struct Config {
        int nx = 1, ny = 1, nz = 1;
        float dx = 1.0f;
        bool periodic[3] = { false, false, false };
        int records = 0;   ///< registros (vivos y muertos)
        int stride = 1;    ///< vec4 por registro
    };
    GpuCellSort() = default;
    GpuCellSort(const GpuCellSort&) = delete;
    GpuCellSort& operator=(const GpuCellSort&) = delete;
    ~GpuCellSort() { shutdown(); }

    bool init(RHI::Device* dev, const Config& cfg);
    void shutdown();
    bool ready() const { return m_dev && RHI::valid(m_pipe); }
    /// `in` → `out` en orden de celda (los muertos al final). Deja ligado su pipeline: quien sigue vuelve a ligar el suyo.
    void sort(RHI::Context* ctx, RHI::BufferHandle in, RHI::BufferHandle out);
    static constexpr int kDispatches = 4;

private:
    struct ParamsUBO { int32_t op[4], dims[4]; float grid[4]; };
    RHI::Device*        m_dev = nullptr;
    RHI::OwnedPipeline m_pipe{};
    RHI::OwnedBuffer   m_bins{};
    RHI::OwnedBuffer   m_ubo[4]{};
    Config m_cfg;
    int m_bins_n = 0;
};

} // namespace Haruka::Renderer

#pragma once
/**
 * @file GpuGridMultigrid.h
 * @brief A·x = b en una REJILLA 3D con esténcil de 7 puntos simétrico, por MULTIGRID geométrico EN LA GPU, dentro del frame
 *        (sin esperas ni lecturas): `assets/shaders/grid_multigrid.comp`.
 *
 * GENÉRICO: quien lo usa escribe el NIVEL 0 en `buffer()` (en su propio shader: coeficientes, lado derecho y el arranque de x),
 * llama `setup` (los niveles gruesos, por Galerkin) y `vcycle` las veces que quiera, y lee x del nivel 0. Disposición del
 * nivel 0 (floats, desde el principio del buffer, n = nx·ny·nz, celda (i,j,k) = (k·ny + j)·nx + i):
 *   [x | b | d | wx | wy | wz], cada uno n floats. Fila i: d_i·x_i − Σ_j w_ij·x_j = b_i; d = 0 = celda fuera del sistema;
 *   w_x de la celda = acoplamiento con su vecina +x (la −x lo guarda la vecina). Dirichlet en d y b; Neumann = w 0.
 *
 * Lo usa la presión del líquido APIC (`Physics::Fluid::ApicFluid`, 18-11): el Gauss-Seidel solo dejaba sin quitar el modo
 * largo (residuo ×e cada ~18 iteraciones, medido en `ApicFluidPressureResidual`).
 */
#include <cstdint>
#include <vector>

#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHIResources.h"

namespace Haruka { namespace RHI { class Context; class Device; } }

namespace Haruka::Renderer {

class GpuGridMultigrid {
public:
    struct Config {
        int  nx = 1, ny = 1, nz = 1;
        bool periodic[3] = { false, false, false };
        int   maxCoarseDim = 8;      ///< se agrega hasta que el nivel más grueso no tenga más de esto en ningún eje
        int   coarseSweeps = 4;      ///< vueltas de Gauss-Seidel en el nivel más grueso (medido: 64 = +0,16 ms por ciclo, la misma precisión)
        /// Desde el primer nivel con como mucho estas celdas, el resto del V-ciclo va en UN dispatch de un grupo (la cola).
        int   tailCells = 4096;
        int   smoothPre = 2, smoothPost = 2;   ///< vueltas de rojo-negro por nivel al bajar y al subir (la cola usa `smoothPre`)
        /// Los BLOQUES DISPERSOS (no lanzar los grupos sin sistema; lista por nivel + dispatch indirecto): −1 = lo que diga
        /// `HARUKA_MG_SPARSE` (apagado de serie), 0/1 forzado (los tests comparan los dos en el mismo proceso).
        int   sparse = -1;
        float prolongAlpha = 1.8f;   ///< sobrecorrección de la prolongación (la P constante a trozos corrige de menos; medido `GridMultigrid`)
        float omega = 1.0f;          ///< ω del suavizado
    };
    GpuGridMultigrid() = default;
    GpuGridMultigrid(const GpuGridMultigrid&) = delete;
    GpuGridMultigrid& operator=(const GpuGridMultigrid&) = delete;
    ~GpuGridMultigrid() { shutdown(); }

    bool init(RHI::Device* dev, const Config& cfg);
    void shutdown();
    bool ready() const { return m_dev && RHI::valid(m_pipe); }

    RHI::BufferHandle buffer() const { return m_buf; }
    int levels() const { return (int)m_dims.size() / 4; }
    /// Los operadores gruesos (Galerkin) a partir del nivel 0 ya escrito. Una vez por sistema (si cambian los coeficientes).
    void setup(RHI::Context* ctx);
    /// Un V-ciclo (`Config::smoothPre`/`smoothPost` vueltas de rojo-negro por nivel).
    void vcycle(RHI::Context* ctx);
    /// GRADIENTE CONJUGADO precondicionado con el V-ciclo (`iters` vueltas desde x del nivel 0; deja la solución en x del
    /// nivel 0). Robusto donde el V-ciclo solo necesita afinar la sobrecorrección. Requiere `setup` antes.
    void pcg(RHI::Context* ctx, int iters);
    /// Vueltas de rojo-negro en un nivel (en el 0, para pulir tras los ciclos).
    void smooth(RHI::Context* ctx, int level, int sweeps);
    /// Para TESTS (síncronos, fuera de un frame): escribir el nivel 0 entero ([x|b|d|wx|wy|wz]) y leer su x.
    bool uploadLevel0(const std::vector<float>& level0);
    bool readX(std::vector<float>& x);
    /// Dispatches de `setup` + `cycles` V-ciclos (para repartir trabajo entre frames).
    int dispatchesPer(int cycles) const;
    int dispatchesPcg(int iters) const;
    int tailStart() const { return m_tail; }

private:
    static constexpr int kMaxLevels = 16;
    struct PassUBO { int32_t op[4], dimF[4], dimC[4], per[4]; float misc[4]; int32_t lv[kMaxLevels][4]; int32_t pcg[4]; };
    enum { kPcgInit1 = 0, kPcgInit2, kPcgDot, kPcgPFirst, kPcgP, kPcgQ, kPcgX, kPcgFinal, kPcgRedRz, kPcgRedPq, kPcgUbos };
    RHI::OwnedBuffer m_pcgUbo[kPcgUbos]{};
    RHI::OwnedBuffer m_maskClearUbo{}, m_mask0Ubo{}, m_compactUbo{};   ///< los bloques dispersos (máscara por grupo de 128 celdas y nivel)
    RHI::OwnedBuffer m_act{};   ///< sus listas por nivel + argumentos del dispatch indirecto (binding 3)
    void runLevel(RHI::Context* ctx, RHI::BufferHandle ubo, int level, uint32_t threads);   ///< con lista si hay bloques dispersos
    void bindAll(RHI::Context* ctx);
    bool sparseOn() const;
    int m_maskGroups = 0;
    enum { kSetup = 0, kSmooth0, kSmooth1, kRestrict, kProlong, kPerLevel };   // UBOs por nivel; el grueso, aparte
    void run(RHI::Context* ctx, RHI::BufferHandle ubo, uint32_t threads);
    void cycle(RHI::Context* ctx, int l);

    RHI::Device*        m_dev = nullptr;
    RHI::OwnedPipeline m_pipe{};
    RHI::OwnedBuffer   m_buf{};
    RHI::OwnedBuffer   m_tailUbo{};
    int                 m_tail = 0;   ///< nivel donde empieza la cola
    std::vector<RHI::OwnedBuffer> m_ubo;        ///< kPerLevel por nivel (el último nivel no usa los suyos)
    std::vector<int32_t> m_dims;                  ///< por nivel: nx, ny, nz, desplazamiento (de 4 en 4)
    Config m_cfg;
};

} // namespace Haruka::Renderer

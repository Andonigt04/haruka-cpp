#pragma once
/**
 * @file GpuSparseSolver.h
 * @brief A·x = b disperso EN LA GPU (BiCGSTAB con Jacobi, en double): `assets/shaders/sparse_bicgstab.comp`.
 *
 * GENÉRICO: A = diagonal + entradas CSR (fila i: `rowCol`/`rowV` en [rowOff[i], rowOff[i+1])). Lo usa el
 * agua de columnas para su presión no hidrostática (`WaterColumns::setNhSolver`), que en la CPU era ~85 %
 * del paso (medido en el juego, 2026-10-25): cada vuelta recorre todas las incógnitas y va por ancho de
 * banda, justo lo que la GPU hace bien. La CPU sigue siendo la referencia (servidor, tests); aquí la
 * solución es la misma dentro de la tolerancia, no bit a bit.
 *
 * `solve` es SÍNCRONO (sube, despacha, espera y lee): para medir y para los tests. Repartirlo entre
 * frames es cosa de quien lo use.
 */
#include <cstdint>

#include "Haruka/RHI/RHIResources.h"

namespace Haruka { namespace RHI { class Context; class Device; } }

namespace Haruka::Renderer {

class GpuSparseSolver {
public:
    GpuSparseSolver() = default;
    GpuSparseSolver(const GpuSparseSolver&) = delete;
    GpuSparseSolver& operator=(const GpuSparseSolver&) = delete;
    ~GpuSparseSolver() { shutdown(); }

    bool init(RHI::Device* dev);
    void shutdown();
    bool ready() const { return m_dev && RHI::valid(m_pipe); }

    /// Resuelve A·x = b partiendo de `x` (y dejando ahí la solución) hasta |r| ≤ `tol` o `maxIter` vueltas.
    /// Devuelve las vueltas dadas (y |r| en `residual`), o −1 si no pudo (sin GPU, buffers, etc.).
    int solve(int n, int nnz, const int* rowOff, const int* rowCol, const double* rowV, const double* diag,
              const double* rhs, double* x, double tol, double* residual, int maxIter = 60);

    /// Lo que tardó el último `solve` (ms de pared, de subir a leer).
    double lastMs() const { return m_lastMs; }

private:
    bool ensure(int n, int nnz);
    void pass(RHI::Context* c, int slot, uint32_t groups);

    RHI::Device*         m_dev = nullptr;
    RHI::PipelineHandle  m_pipe{};
    RHI::BufferHandle    m_params{};
    static constexpr int kSlots = 9;
    RHI::BufferHandle    m_passUbo[kSlots]{};
    RHI::BufferHandle    m_rowOff{}, m_rowCol{}, m_rowV{}, m_diag{}, m_vecs{}, m_part{}, m_scal{};
    RHI::BufferHandle    m_readX{}, m_readS{};
    int                  m_capN = 0, m_capNnz = 0;
    double               m_lastMs = 0.0;
    int                  m_lastIters = 4;   ///< las vueltas del último solve: la primera tanda (ver `solve`)
};

} // namespace Haruka::Renderer
